//----------------------------------------------------------------------------
/** @file VCS.cpp */
//----------------------------------------------------------------------------

#include "SgSystem.h"
#include "SgTimer.h"

#include "Hex.hpp"
#include "BitsetIterator.hpp"
#include "Misc.hpp"
#include "VCS.hpp"
#include "VCOr.hpp"
#include "VCPattern.hpp"

using namespace benzene;

//----------------------------------------------------------------------------

VCBuilderParam::VCBuilderParam()
    : and_over_edge(false),
      use_patterns(true),
      use_local_patterns(true),
      use_pattern_semis(false),
      use_free_local_patterns(false),
      use_non_edge_patterns(true),
      disabled_pattern(),
      incremental_builds(true),
      limit_fulls(true),
      limit_or(true)
{
}

//----------------------------------------------------------------------------

inline CarrierList::CarrierList()
{
}

inline CarrierList::CarrierList(bitset_t carrier)
    : m_list(1, carrier)
{
}

inline CarrierList::CarrierList(const std::vector<bitset_t>& carriers_list)
{
    m_list.reserve(carriers_list.size());
    for (std::size_t i = 0; i < carriers_list.size(); ++i)
        AddNew(carriers_list[i]);
}

inline void CarrierList::AddNew(const bitset_t& carrier)
{
    m_list.emplace_back(carrier);
}

inline void CarrierList::MoveToFront(std::size_t i) const
{
    if (i == 0)
        return;
    Elem c = m_list[i];
    for (std::size_t j = i; j > 0; --j)
        m_list[j] = m_list[j - 1];
    m_list[0] = c;
}

inline bool CarrierList::SupersetOfAny(const bitset_t& carrier) const
{
    for (std::size_t i = 0; i < m_list.size(); ++i)
        if (BitsetUtil::IsSubsetOf(m_list[i].carrier, carrier))
        {
            // Move to front
            MoveToFront(i);
            return true;
        }
    return false;
}

inline bool CarrierList::FrontIsSubsetOf(const bitset_t& carrier) const
{
    return !m_list.empty()
        && BitsetUtil::IsSubsetOf(m_list.front().carrier, carrier);
}

inline bool CarrierList::RemoveSupersetsOfCheckAnyRemoved(const CarrierList& filter)
{
    std::size_t j = 0;
    std::size_t i = 0;
    for (; i < m_list.size(); ++i)
    {
        if (!filter.SupersetOfAny(m_list[i].carrier))
            m_list[j++] = m_list[i];
    }
    m_list.resize(j);
    return j < i;
}

template <bool check_old>
inline bool CarrierList::RemoveSupersetsOf(bitset_t carrier)
{
    std::size_t j = 0;
    std::size_t i = 0;
    bool check_old_res = false;
    for (; i < m_list.size(); ++i)
    {
        if (!BitsetUtil::IsSubsetOf(carrier, m_list[i].carrier))
            m_list[j++] = m_list[i];
        else if (check_old)
        {
            if (m_list[i].old)
                check_old_res = true;
        }
    }
    m_list.resize(j);
    if (check_old)
        return check_old_res;
    else
        return j < i;
}

template <bool store_removed>
inline size_t CarrierList::RemoveAllContaining_(bitset_t set,
                                                std::vector<bitset_t>* removed)
{
    std::size_t j = 0;
    std::size_t i = 0;
    for (; i < m_list.size(); ++i)
    {
        if ((set & m_list[i].carrier).none())
            m_list[j++] = m_list[i];
        else if (store_removed)
            removed->push_back(m_list[i].carrier);
    }
    m_list.resize(j);
    return i - j;
}

inline size_t CarrierList::RemoveAllContaining(bitset_t set)
{
    return RemoveAllContaining_<false>(set, 0);
}

inline size_t CarrierList::RemoveAllContaining(bitset_t set,
                                               std::vector<bitset_t>& removed)
{
    return RemoveAllContaining_<true>(set, &removed);
}

inline bool CarrierList::RemoveSupersetsOfCheckOldRemoved(bitset_t carrier)
{
    return RemoveSupersetsOf<true>(carrier);
}

inline bool CarrierList::RemoveSupersetsOfCheckAnyRemoved(bitset_t carrier)
{
    return RemoveSupersetsOf<false>(carrier);
}

inline bool CarrierList::TryAddMinimal(const bitset_t& carrier)
{
    for (std::size_t i = 0; i < m_list.size(); ++i)
    {
        if (BitsetUtil::IsSubsetOf(m_list[i].carrier, carrier))
        {
            MoveToFront(i);
            return false;
        }
        if (BitsetUtil::IsSubsetOf(carrier, m_list[i].carrier))
        {
            // In an antichain, a strict superset rules out a later subset.
            std::size_t keep = i;
            for (++i; i < m_list.size(); ++i)
                if (!BitsetUtil::IsSubsetOf(carrier, m_list[i].carrier))
                    m_list[keep++] = m_list[i];
            m_list.resize(keep);
            break;
        }
    }
    AddNew(carrier);
    return true;
}

inline bool CarrierList::TrySetOld(const bitset_t& carrier) const
{
    for (std::size_t i = 0; i < m_list.size(); ++i)
        if (m_list[i].carrier == carrier)
        {
            m_list[i].old = true;
            return true;
        }
    return false;
}

bitset_t CarrierList::GetGreedyUnion() const
{
    bitset_t U;
    bitset_t I;
    I.set();
    for (Iterator i(*this); i; ++i)
    {
        if ((I & i.Carrier()) != I)
        {
            I &= i.Carrier();
            U |= i.Carrier();
        }
    }
    return U;
}

inline bitset_t CarrierList::GetOldIntersection() const
{
    bitset_t I;
    I.set();
    for (Iterator i(*this); i; ++i)
        if (i.Old())
            I &= i.Carrier();
    return I;
}

inline bitset_t CarrierList::GetAllIntersection() const
{
    bitset_t I;
    I.set();
    for (Iterator i(*this); i; ++i)
        I &= i.Carrier();
    return I;
}

inline bitset_t CarrierList::GetNewIntersection() const
{
    bitset_t I;
    I.set();
    for (Iterator i(*this); i; ++i)
        if (!i.Old())
            I &= i.Carrier();
    return I;
}

inline void CarrierList::MarkAllOld()
{
    for (std::size_t i = 0; i < m_list.size(); i++)
        m_list[i].old = true;
}

inline void CarrierList::MarkAllNew()
{
    for (std::size_t i = 0; i < m_list.size(); i++)
        m_list[i].old = false;
}

inline void CarrierList::Clear()
{
    m_list.clear();
}

//----------------------------------------------------------------------------

inline VCS::Ends::Ends(HexPoint x, HexPoint y)
    : x(x), y(y)
{
}

inline VCS::Full::Full(HexPoint x, HexPoint y, bitset_t carrier)
    : Ends(x, y), carrier(carrier)
{
}

inline VCS::Semi::Semi(HexPoint x, HexPoint y, bitset_t carrier, HexPoint key)
    : Full(x, y, carrier), key(key)
{
}

//----------------------------------------------------------------------------

inline VCS::AndList::AndList()
{
    m_processed_intersection.set();
}

inline void VCS::AndList::Reset()
{
    Clear();
    m_processed_intersection.set();
}

inline void VCS::AndList::Reset(const bitset_t& carrier)
{
    Reset();
    AddNew(carrier);
}

inline VCS::AndList::AndList(const std::vector<bitset_t>& carriers_list)
    : CarrierList(carriers_list)
{
    m_processed_intersection.set();
}

inline bool VCS::AndList::RemoveSupersetsOf(bitset_t carrier)
{
    if (RemoveSupersetsOfCheckOldRemoved(carrier))
    {
        CalcIntersection();
        return true;
    }
    return false;
}

inline void VCS::AndList::Add(bitset_t carrier)
{
    RemoveSupersetsOf(carrier);
    AddNew(carrier);
}

inline bool VCS::AndList::TryAdd(bitset_t carrier, bool limit)
{
    if (SupersetOfAny(carrier))
        return false;
    if (limit)
    {
        if (RemoveSupersetsOf(carrier))
        {
            AddNew(carrier);
            return true;
        }
        else if (!BitsetUtil::IsSubsetOf(GetAllIntersection(), carrier))
        {
            AddNew(carrier);
            return true;
        }
        return false;
    }
    Add(carrier);
    return true;
}

inline bitset_t VCS::AndList::GetIntersection() const
{
    return m_processed_intersection;
}

inline bool VCS::AndList::HasProcessed() const
{
    // Until the first carrier, the intersection has every bit set.
    return !m_processed_intersection.all();
}

inline bool VCS::AndList::TrySetProcessed(bitset_t carrier)
{
    if (TrySetOld(carrier))
    {
        m_processed_intersection &= carrier;
        return true;
    }
    else
        return false;
}

inline void VCS::AndList::MarkAllUnprocessed()
{
    MarkAllNew();
    m_processed_intersection.set();
}

inline void VCS::AndList::CalcIntersection()
{
    m_processed_intersection = GetOldIntersection();
}

//----------------------------------------------------------------------------

inline VCS::OrList::OrList()
    : m_queued(false)
{
    m_intersection.set();
}

inline void VCS::OrList::Reset(const bitset_t& carrier)
{
    Clear();
    AddNew(carrier);
    m_intersection = carrier;
    m_queued = false;
}

inline VCS::OrList::OrList(const CarrierList& carrier_list,
                           bitset_t intersection)
    : CarrierList(carrier_list),
      m_intersection(intersection),
      m_queued(false)
{
}

inline bitset_t VCS::OrList::GetIntersection() const
{
    return m_intersection;
}

inline bool VCS::OrList::TryAdd(bitset_t carrier)
{
    if (!TryAddMinimal(carrier))
        return false;
    m_intersection &= carrier;
    return true;
}

inline bool VCS::OrList::TryAdd(bitset_t carrier, const CarrierList& filter)
{
    if (filter.SupersetOfAny(carrier))
        return false;
    else
        return TryAdd(carrier);
}

inline bool VCS::OrList::RemoveSupersetsOf(bitset_t carrier)
{
    if (RemoveSupersetsOfCheckAnyRemoved(carrier))
    {
        CalcIntersection();
        return true;
    }
    else
        return false;
}

inline bool VCS::OrList::RemoveSupersetsOf(const CarrierList& filter)
{
    if (RemoveSupersetsOfCheckAnyRemoved(filter))
    {
        CalcIntersection();
        return true;
    }
    else
        return false;
}

inline bool VCS::OrList::TryQueue(bitset_t capturedSet)
{
    bool prev_queued = m_queued;
    m_queued = BitsetUtil::IsSubsetOf(m_intersection, capturedSet);
    return !prev_queued && m_queued;
}

void VCS::OrList::MarkAllProcessed()
{
    MarkAllOld();
    m_queued = false;
}

void VCS::OrList::MarkAllUnprocessed()
{
    MarkAllNew();
}

inline void VCS::OrList::CalcIntersection()
{
    m_intersection = GetAllIntersection();
}

inline void VCS::OrList::Reset()
{
    Clear();
    m_intersection.set();
    m_queued = false;
}

//---------------------------------------------------------------------------

inline void VCS::TestQueuesEmpty()
{
    BenzeneAssert(m_fulls_and_queue.IsEmpty());
    BenzeneAssert(m_semis_or_queue.IsEmpty());
}

VCS::VCS(HexColor color)
    : m_color(color),
      m_edge1(HexPointUtil::colorEdge1(color)),
      m_edge2(HexPointUtil::colorEdge2(color)),
      m_has_pattern_root(false),
      m_pattern_index_valid(false),
      m_pattern_index_width(0), m_pattern_index_height(0)
{
}

namespace {

// Rotated patterns refer to the original storage.
struct CapturedPatterns
{
    PatternSet sets[BLACK_AND_WHITE];
    HashedPatternSet index[BLACK_AND_WHITE];
    CapturedPatterns();
};

CapturedPatterns::CapturedPatterns()
{
    std::ifstream inFile;
    try {
        std::string file = MiscUtil::OpenFile("vc-captured-set.txt", inFile);
        LogConfig() << "VCS: reading captured set patterns from '"
        << file << "'.\n";
    }
    catch (BenzeneException& e) {
        throw BenzeneException() << "VCS: " << e.what();
    }
    std::vector<Pattern> patterns;
    Pattern::LoadPatternsFromStream(inFile, patterns);
    LogConfig() << "VCS:: parsed " << patterns.size() << " patterns.\n";
    for (std::size_t i = 0; i < patterns.size(); ++i)
    {
        sets[WHITE].push_back(patterns[i]);
        patterns[i].FlipColors();
        sets[BLACK].push_back(patterns[i]);
    }
    for (BWIterator c; c; ++c)
        index[*c].Hash(sets[*c]);
}

} // namespace

VCS::VCS(const VCS& other)
    : m_brd(other.m_brd),
      m_color(other.m_color),
      m_has_pattern_root(other.m_has_pattern_root),
      m_root_patterns(other.m_root_patterns),
      m_pattern_index_valid(false),
      m_pattern_index_width(0), m_pattern_index_height(0)
{
    BenzeneAssert(false /* TODO implement copy constructor */);
}

void VCS::SetPatternRoot(const StoneBoard& root)
{
    const VCPatternSet& patterns =
        VCPattern::GetPatterns(root.Width(), root.Height(), m_color);
    const VCPatternChecks& checks =
        VCPattern::GetChecks(root.Width(), root.Height(), m_color);
    Groups groups;
    GroupBuilder::Build(root, groups);
    const bitset_t opponent = root.GetColor(!m_color) & root.Const().GetCells();
    m_root_patterns.clear();
    for (std::size_t i = 0; i < patterns.size(); ++i)
        if (((patterns[i].NotOpponent() | patterns[i].MustHave())
             & opponent).none())
        {
            // Groups of actual friendly stones cannot split in descendants.
            const VCPatternCheck& check = checks[i];
            if (root.IsColor(check.first, m_color)
                && root.IsColor(check.second, m_color)
                && groups.CaptainOf(check.first) == groups.CaptainOf(check.second))
                continue;
            m_root_patterns.push_back(i);
        }
    m_has_pattern_root = true;
    m_pattern_index_valid = false;
}

/** Computes the 0-connections defined by adjacency.*/
void VCS::AddBaseVCs()
{
    const bitset_t empty = m_brd->GetEmpty();
    bitset_t unseen = empty;
    HexColorSet not_other = HexColorSetUtil::ColorOrEmpty(m_color);
    for (GroupIterator x(*m_groups, not_other); x; ++x)
    {
        // Keep the first orientation of each adjacency to preserve queue order.
        unseen.reset(x->Captain());
        const bitset_t& candidates = x->Color() == EMPTY ? unseen : empty;
        for (BitsetIterator y(x->Nbs() & candidates); y; ++y)
        {
            BenzeneAssert(*y == m_groups->CaptainOf(*y));
            m_statistics.base_attempts++;
            BenzeneAssert(x->Captain() != *y);
            if (TryAddFull(x->Captain(), *y, EMPTY_BITSET))
                m_statistics.base_successes++;
        }
    }
}

namespace {

const std::size_t NO_PATTERN = std::numeric_limits<std::size_t>::max();

bool PatternSemiCarrier(const VCPattern& pattern, const StoneBoard& board,
                        HexColor color, const bitset_t& missing,
                        bitset_t& carrier, HexPoint& key)
{
    if (missing.count() != 1)
        return false;
    key = static_cast<HexPoint>(missing._Find_first());
    if (!board.Const().IsCell(key) || !board.IsEmpty(key)
        || key == pattern.Endpoint(0) || key == pattern.Endpoint(1)
        || board.IsColor(pattern.Endpoint(0), !color)
        || board.IsColor(pattern.Endpoint(1), !color))
        return false;
    carrier = pattern.NotOpponent() - board.GetColor(color);
    carrier.reset(pattern.Endpoint(0));
    carrier.reset(pattern.Endpoint(1));
    carrier.set(key);
    return true;
}

} // namespace

void VCS::PreparePatternIndex()
{
    if (m_pattern_index_valid
        && m_pattern_index_width == m_brd->Width()
        && m_pattern_index_height == m_brd->Height()
        && m_pattern_index_param.use_local_patterns == m_param->use_local_patterns
        && m_pattern_index_param.use_pattern_semis == m_param->use_pattern_semis
        && m_pattern_index_param.use_free_local_patterns == m_param->use_free_local_patterns
        && m_pattern_index_param.use_non_edge_patterns == m_param->use_non_edge_patterns
        && m_pattern_index_param.disabled_pattern == m_param->disabled_pattern)
        return;

    const VCPatternSet& patterns =
        VCPattern::GetPatterns(m_brd->Width(), m_brd->Height(), m_color);
    const VCPatternChecks& checks =
        VCPattern::GetChecks(m_brd->Width(), m_brd->Height(), m_color);
    std::fill(m_pattern_blocked, m_pattern_blocked + BITSETSIZE, NO_PATTERN);
    m_pattern_entries.clear();
    m_pattern_pairs.clear();
    m_pattern_active.clear();
    for (auto& entries : m_pattern_anchors)
        entries.clear();
    m_pattern_own.reset();
    m_pattern_opponent.reset();
    std::map<std::pair<HexPoint, HexPoint>, std::size_t> pairs;
    const std::size_t count = m_has_pattern_root
        ? m_root_patterns.size() : patterns.size();
    m_pattern_entries.reserve(count);
    m_pattern_active.reserve((count + BITSETSIZE - 1) / BITSETSIZE);
    for (std::size_t index = 0; index < count; ++index)
    {
        const std::size_t i = m_has_pattern_root ? m_root_patterns[index] : index;
        const VCPatternCheck& check = checks[i];
        if ((check.local && !m_param->use_local_patterns)
            || patterns[i].Name() == m_param->disabled_pattern
            || (!m_param->use_non_edge_patterns
                && !HexPointUtil::isEdge(check.first)
                && !HexPointUtil::isEdge(check.second)))
            continue;

        const std::pair<HexPoint, HexPoint> ends =
            check.first < check.second ? std::make_pair(check.first, check.second)
                                       : std::make_pair(check.second, check.first);
        std::map<std::pair<HexPoint, HexPoint>, std::size_t>::iterator pair =
            pairs.find(ends);
        if (pair == pairs.end())
        {
            pair = pairs.insert(std::make_pair(ends, m_pattern_pairs.size())).first;
            m_pattern_pairs.push_back({ends.first, ends.second, NO_PATTERN});
        }
        const std::size_t entry = m_pattern_entries.size();
        if (m_param->use_pattern_semis && check.anchor != INVALID_POINT)
        {
            m_pattern_anchors[check.anchor].push_back(entry);
            if (check.second_anchor != INVALID_POINT)
                m_pattern_anchors[check.second_anchor].push_back(entry);
            else
            {
                if (m_brd->Const().IsCell(check.first))
                    m_pattern_anchors[check.first].push_back(entry);
                if (m_brd->Const().IsCell(check.second))
                    m_pattern_anchors[check.second].push_back(entry);
            }
        }
        const std::size_t bit = entry % BITSETSIZE;
        if (bit == 0)
            m_pattern_active.push_back(EMPTY_BITSET);
        m_pattern_active.back().set(bit);
        m_pattern_entries.push_back({i, pair->second, NO_PATTERN});
    }
    m_pattern_waiting_for_anchor.assign(m_pattern_active.size(), EMPTY_BITSET);
    m_pattern_index_width = m_brd->Width();
    m_pattern_index_height = m_brd->Height();
    m_pattern_index_param = *m_param;
    m_pattern_index_valid = true;
}

inline void VCS::BlockPattern(std::size_t index, std::size_t& head)
{
    m_pattern_active[index / BITSETSIZE].reset(index % BITSETSIZE);
    m_pattern_entries[index].next = head;
    head = index;
}

inline void VCS::ReactivatePatterns(std::size_t& head)
{
    while (head != NO_PATTERN)
    {
        m_pattern_active[head / BITSETSIZE].set(head % BITSETSIZE);
        head = m_pattern_entries[head].next;
    }
}

/** Adds vcs obtained by pre-computed patterns. */
void VCS::AddPatternVCs()
{
    const VCPatternSet& patterns =
        VCPattern::GetPatterns(m_brd->Width(), m_brd->Height(), m_color);
    if (patterns.empty())
        return;
    const VCPatternChecks& checks =
        VCPattern::GetChecks(m_brd->Width(), m_brd->Height(), m_color);
    const bitset_t friendly = m_brd->GetColor(m_color);
    const bitset_t own = friendly & m_brd->Const().GetCells();
    const bitset_t opponent = m_brd->GetColor(!m_color) & m_brd->Const().GetCells();
    PreparePatternIndex();

    // A failed cell test remains valid until that cell changes.
    // A redundant endpoint pair matters only if its group splits.
    const bitset_t changed =
        (own ^ m_pattern_own) | (opponent ^ m_pattern_opponent);
    for (BitsetIterator p(changed); p; ++p)
        ReactivatePatterns(m_pattern_blocked[*p]);
    if (m_param->use_pattern_semis)
        for (BitsetIterator p(own & changed); p; ++p)
            for (std::size_t index : m_pattern_anchors[*p])
            {
                const std::size_t block = index / BITSETSIZE;
                const std::size_t bit = index % BITSETSIZE;
                if (m_pattern_waiting_for_anchor[block].test(bit))
                {
                    m_pattern_waiting_for_anchor[block].reset(bit);
                    m_pattern_active[block].set(bit);
                }
            }
    m_pattern_own = own;
    m_pattern_opponent = opponent;
    for (PatternPair& pair : m_pattern_pairs)
        if (pair.blocked != NO_PATTERN
            && m_groups->CaptainOf(pair.first) != m_groups->CaptainOf(pair.second))
            ReactivatePatterns(pair.blocked);

    for (std::size_t block = 0; block < m_pattern_active.size(); ++block)
    {
        const bitset_t& active = m_pattern_active[block];
        for (std::size_t bit = active._Find_first(); bit < BITSETSIZE;
             bit = active._Find_next(bit))
        {
            const std::size_t index = block * BITSETSIZE + bit;
            const PatternEntry& entry = m_pattern_entries[index];
            const VCPatternCheck& check = checks[entry.pattern];
            if (check.anchor != INVALID_POINT && !own.test(check.anchor))
            {
                if (!m_param->use_pattern_semis || opponent.test(check.anchor))
                {
                    BlockPattern(index, m_pattern_blocked[check.anchor]);
                    continue;
                }
                // A missing premise needs a friendly interior anchor.
                const bool anchored = check.second_anchor != INVALID_POINT
                    ? own.test(check.second_anchor)
                    : own.test(check.first) || own.test(check.second);
                if (!anchored)
                {
                    m_pattern_active[block].reset(bit);
                    m_pattern_waiting_for_anchor[block].set(bit);
                    continue;
                }
            }
            if (check.local && !m_param->use_free_local_patterns)
            {
                if (!m_brd->IsColor(check.first, m_color))
                {
                    BlockPattern(index, m_pattern_blocked[check.first]);
                    continue;
                }
                if (!m_brd->IsColor(check.second, m_color))
                {
                    BlockPattern(index, m_pattern_blocked[check.second]);
                    continue;
                }
            }
            const HexPoint x = m_groups->CaptainOf(check.first);
            const HexPoint y = m_groups->CaptainOf(check.second);
            if (x == y)
            {
                BlockPattern(index, m_pattern_pairs[entry.pair].blocked);
                continue;
            }
            const VCPattern& pat = patterns[entry.pattern];
            const bitset_t blocked = (pat.NotOpponent() | pat.MustHave()) & opponent;
            if (blocked.any())
            {
                BlockPattern(index, m_pattern_blocked[blocked._Find_first()]);
                continue;
            }
            bitset_t missing = pat.MustHave();
            missing -= own;
            if (missing.any() && !m_param->use_pattern_semis)
            {
                BlockPattern(index, m_pattern_blocked[missing._Find_first()]);
                continue;
            }
            if (missing.none())
            {
                bitset_t carrier = pat.NotOpponent();
                carrier -= friendly;
                carrier.reset(pat.Endpoint(0));
                carrier.reset(pat.Endpoint(1));

                m_statistics.pattern_attempts++;
                if (TryAddFull(x, y, carrier))
                    m_statistics.pattern_successes++;
                else
                {
                    // Playing the key discharges the semi even if the
                    // full connection cannot be stored.
                    OrList* semis = m_semis[x][y];
                    if (semis)
                        semis->RemoveSupersetsOf(carrier);
                }
            }
            else
            {
                bitset_t carrier;
                HexPoint key;
                if (!PatternSemiCarrier(pat, *m_brd, m_color, missing, carrier, key))
                    continue;
                m_statistics.pattern_attempts++;
                if (TryAddSemi(x, y, carrier))
                    m_statistics.pattern_successes++;
            }
        }
    }
}

void VCS::ComputeCapturedSets(const PatternState& patterns)
{
    static const CapturedPatterns captured;
    for (BoardIterator p(m_brd->Const().EdgesAndInterior()); p; ++p)
    {
        m_capturedSet[*p] = EMPTY_BITSET;
        if (m_brd->GetColor(*p) == EMPTY)
        {
            PatternHits hits;
            patterns.MatchOnCell(captured.index[m_color],
                                 *p, PatternState::STOP_AT_FIRST_HIT, hits);
            for (std::size_t i = 0; i < hits.size(); ++i)
            {
                const std::vector<HexPoint>& moves = hits[0].Moves2();
                for (std::size_t j = 0; j < moves.size(); ++j)
                    m_capturedSet[*p].set(moves[j]);
            }
        }
    }
}

void VCS::Build(VCBuilderParam& param,
                const Groups& groups, const PatternState& patterns)
{
    TestQueuesEmpty();
    SgTimer timer;
    m_param = &param;
    m_groups = &groups;
    m_brd = &m_groups->Board();
    Reset();

    ComputeCapturedSets(patterns);
    AddBaseVCs();
    if (m_param->use_patterns)
        AddPatternVCs();
    DoSearch(false);

    LogFine() << "  " << timer.GetTime() << "s to build vcs.\n";
}

void VCS::Build(VCBuilderParam& param,
                const Groups& oldGroups, const Groups& newGroups,
                const PatternState& patterns,
                bitset_t added[BLACK_AND_WHITE], bool use_changelog,
                bool restore_adjacencies)
{
    TestQueuesEmpty();
    SgTimer timer;
    m_param = &param;
    m_groups = &newGroups;
    m_brd = &m_groups->Board();
    if (use_changelog)
    {
        backups.push_back(Backup());
        backups.back().Create(*this);
    }

    if (param.incremental_builds)
    {
        bitset_t capturedSet[BITSETSIZE];
        for (int i = 0; i < BITSETSIZE; i++)
            capturedSet[i] = m_capturedSet[i];
        m_statistics = Statistics();
        ComputeCapturedSets(patterns);
        Merge(oldGroups, capturedSet, added);
        if (restore_adjacencies)
            AddBaseVCs();
    }
    else
    {
        Reset();
        ComputeCapturedSets(patterns);
        AddBaseVCs();
    }

    if (m_param->use_patterns)
        AddPatternVCs();
    DoSearch(param.incremental_builds);

    LogFine() << "  " << timer.GetTime() << "s to build vcs.\n";
}

void VCS::Revert()
{
    backups.back().Restore(*this);
    backups.pop_back();
}

void VCS::Reset()
{
    m_fulls.Reset();
    m_semis.Reset();

    m_statistics = Statistics();
}

/** @page mergeshrink Incremental Update Algorithm

    The connection set is updated to the new state of the board in a
    single pass. In this pass connections touched by opponent stones
    are destroyed, connections touched by friendly stones are resized,
    and connections in groups that are merged into larger groups are
    merged into the proper connection lists. This entire process is
    called the "merge".

    Every list needs to be checked for shrinking. This entails
    removing any cells from a connection's carrier that are now
    occupied by friendly stones. Semi-connections that have their keys
    played must be upgraded to full connections. */
void VCS::Merge(const Groups& oldGroups, bitset_t* oldCapturedSet,
                bitset_t added[BLACK_AND_WHITE])
{
    // Kill connections containing stones the opponent just played.
    // NOTE: This *must* be done in the original state, not in the
    // state with the newly added stones. If we are adding stones of
    // both colors there could be two groups of our stones that are
    // going to be merged, but we need to kill connections touching
    // the opponent stones before we do so.
    RemoveAllContaining(oldGroups, added[!m_color]);
    // Opponent moves can destroy carriers but cannot merge friendly groups.
    if (added[m_color].none())
        return;

    bitset_t merged[BITSETSIZE];
    HexColorSet not_other = HexColorSetUtil::NotColor(!m_color);
    for (GroupIterator x(oldGroups, not_other); x; ++x)
    {
        HexPoint xc = x->Captain();
        merged[m_groups->CaptainOf(xc)].set(xc);
    }

    for (GroupIterator x(*m_groups, not_other); x; ++x)
    {
        HexPoint xc = x->Captain();
        MergeRemoveSelfEnds(merged[xc]);
        for (GroupIterator y(*m_groups, not_other); &*y != &*x; ++y)
        {
            HexPoint yc = y->Captain();
            MergeAndShrink(oldCapturedSet, added[m_color],
                           merged[xc], merged[yc], xc, yc);
        }
    }
}

/** Removes all connections whose intersection with given set is
    non-empty. */
inline void VCS::RemoveAllContaining(const Groups& oldGroups,
                                     bitset_t removed)
{
    if (removed.none())
        return;
    // Use old groupset and delete old groups that are
    // now the opponent's color.
    HexColorSet not_other = HexColorSetUtil::NotColor(!m_color);
    for (GroupIterator x(oldGroups, not_other); x; ++x)
    {
        HexPoint xc = x->Captain();
        bool killed = m_groups->GetGroup(xc).Color() == !m_color;
        const bitset_t peers = m_fulls[xc].Entries() | m_semis[xc].Entries();
        for (BitsetIterator y(peers); y && *y < xc; ++y)
        {
            const HexPoint yc = *y;
            if (killed || m_groups->GetGroup(yc).Color() == !m_color)
            {
                m_fulls.Delete(xc, yc);
                m_semis.Delete(xc, yc);
                continue;
            }
            AndList* fulls = m_fulls[xc][yc];
            if (fulls)
            {
                size_t count = fulls->RemoveAllContaining(removed);
                m_statistics.killed0 += count;
                if (fulls->IsEmpty())
                    m_fulls.Delete(xc, yc, fulls);
                else if (count > 0)
                    fulls->CalcIntersection();
            }
            OrList* semis = m_semis[xc][yc];
            if (semis)
            {
                size_t count = semis->RemoveAllContaining(removed);
                m_statistics.killed1 += count;
                if (semis->IsEmpty())
                    m_semis.Delete(xc, yc, semis);
                else if (count > 0)
                    semis->CalcIntersection();
            }
        }
    }
}

inline void VCS::MergeRemoveSelfEnds(bitset_t x_merged)
{
    for (BitsetIterator x(x_merged); x; ++x)
        for (BitsetIterator y(x_merged); *y < *x; ++y)
        {
            m_fulls.Delete(*x, *y);
            m_semis.Delete(*x, *y);
        }
}

inline bool VCS::Shrink(bitset_t added, HexPoint x, HexPoint y,
                        AndList* fulls)
{
    bool new_fulls = false;
    std::vector<bitset_t> to_shrink;
    fulls->RemoveAllContaining(added, to_shrink);
    if (to_shrink.empty())
        return false;
    fulls->CalcIntersection();
    for (std::vector<bitset_t>::iterator it = to_shrink.begin();
         it != to_shrink.end(); ++it)
    {
        bitset_t carrier = *it - added;
        if (fulls->TryAdd(carrier, m_param->limit_fulls))
        {
            m_statistics.shrunk0++;
            m_fulls_and_queue.Push(Full(x, y, carrier));
            new_fulls = true;
        }
    }
    return new_fulls;
}

inline bool VCS::Shrink(bitset_t added, OrList* semis, const AndList* filter)
{
    bool new_semis = false;
    std::vector<bitset_t> to_shrink;
    semis->RemoveAllContaining(added, to_shrink);
    if (to_shrink.empty())
        return false;
    semis->CalcIntersection();
    for (std::vector<bitset_t>::iterator it = to_shrink.begin();
        it != to_shrink.end(); ++it)
    {
        bitset_t carrier = *it - added;
        bool success;
        if (filter)
            success = semis->TryAdd(carrier, *filter);
        else
            success = semis->TryAdd(carrier);
        if (success)
        {
            m_statistics.shrunk1++;
            new_semis = true;
        }
    }
    return new_semis;
}

inline bool VCS::Shrink(bitset_t added, HexPoint x, HexPoint y,
                        AndList* fulls, const CarrierList& list)
{
    bool new_fulls = false;
    for (CarrierList::Iterator i(list); i; ++i)
    {
        bitset_t carrier = i.Carrier() - added;
        if (fulls->TryAdd(carrier, m_param->limit_fulls))
        {
            m_statistics.shrunk0++;
            m_fulls_and_queue.Push(Full(x, y, carrier));
            new_fulls = true;
        }
    }
    return new_fulls;
}

inline bool VCS::Shrink(bitset_t added, OrList* semis, const CarrierList& list,
                        const AndList* filter)
{
    bool new_semis = false;
    for (CarrierList::Iterator i(list); i; ++i)
    {
        bitset_t carrier = i.Carrier() - added;
        bool success;
        if (filter)
            success = semis->TryAdd(carrier, *filter);
        else
            success = semis->TryAdd(carrier);
        if (success)
        {
            m_statistics.shrunk1++;
            new_semis = true;
        }
    }
    return new_semis;
}

/** Merges and shrinks connections between the given endpoints. */
void VCS::MergeAndShrink(bitset_t* oldCapturedSet, bitset_t added,
                         bitset_t x_merged, bitset_t y_merged,
                         HexPoint x, HexPoint y)
{
    BenzeneAssert(x != y);
    BenzeneAssert((x_merged & y_merged).none());

    AndList* fulls = m_fulls[x][y];
    OrList* semis = m_semis[x][y];

    bool new_fulls = false;
    bool newCaptureSet =
        (oldCapturedSet[x] | oldCapturedSet[y]) !=
        (m_capturedSet[x] | m_capturedSet[y]);

    if (fulls)
        // First shrink fulls wihtout merge
        new_fulls |= Shrink(added, x, y, fulls);

    // Collect and shrink all fulls
    for (BitsetIterator xi(x_merged); xi; ++xi)
        for (BitsetIterator yi(y_merged); yi; ++yi)
        {
            // Merge and shrink fulls with merged ends
            if (*xi != x || *yi != y)
            {
                AndList* merged_fulls = m_fulls[*xi][*yi];
                if (!merged_fulls)
                    continue;
                if (!fulls)
                    fulls = m_fulls.Put(x, y);
                new_fulls |= Shrink(added, x, y, fulls, *merged_fulls);
                m_fulls.Delete(*xi, *yi, merged_fulls);
            }
        }

    if (fulls)
    {
        if (added.test(x) || added.test(y) || newCaptureSet)
        {
            for (CarrierList::Iterator i(*fulls); i; ++i)
                if (i.Old())
                    m_fulls_and_queue.Push(Full(x, y, i.Carrier()));
            fulls->MarkAllUnprocessed();
        }
    }

    // Shrink semis
    bool new_semis = false;
    if (semis)
    {
        if (new_fulls)
            // Filter out semis which are supersets of new fulls
            semis->RemoveSupersetsOf(*fulls);
        // Shrink semis without merge
        new_semis |= Shrink(added, semis, fulls);
    }

    // Collect and shrink semis
    for (BitsetIterator xi(x_merged); xi; ++xi)
        for (BitsetIterator yi(y_merged); yi; ++yi)
        {
            if (*xi == x && *yi == y)
                continue;
            OrList* merged_semis = m_semis[*xi][*yi];
            if (!merged_semis)
                continue;
            if (!semis)
                semis = m_semis.Put(x, y);
            new_semis |= Shrink(added, semis, *merged_semis, fulls);
            m_semis.Delete(*xi, *yi, merged_semis);
        }

    if (!semis)
        return;

    bool anyCaptureSetChanged =
        (oldCapturedSet[x] != m_capturedSet[x]) ||
        (oldCapturedSet[y] != m_capturedSet[y]);
    if (new_semis || anyCaptureSetChanged)
    {
        if (anyCaptureSetChanged)
            semis->MarkAllUnprocessed();
        if (semis->TryQueue(m_capturedSet[x] | m_capturedSet[y]))
            m_semis_or_queue.Push(Ends(x, y));
    }
}

void VCS::DoSearch(bool incremental)
{
    bitset_t processedPeers[BITSETSIZE];
    // Merges can retain processed carriers at the current group captains.
    if (incremental)
        for (GroupIterator x(*m_groups, HexColorSetUtil::ColorOrEmpty(m_color));
             x; ++x)
        {
            const HexPoint first = x->Captain();
            for (BitsetIterator y(m_fulls[first].Entries()); y; ++y)
                if (*y > first && m_fulls[first][*y]->HasProcessed())
                {
                    processedPeers[first].set(*y);
                    processedPeers[*y].set(first);
                }
        }
    while (true)
    {
        if (!m_fulls_and_queue.IsEmpty())
        {
            Full vc = m_fulls_and_queue.Pop();
            AndFull(vc.x, vc.y, vc.carrier, processedPeers);
        }
        else if (!m_semis_or_queue.IsEmpty())
        {
            Ends p = m_semis_or_queue.Pop();
            OrSemis(p.x, p.y);
        }
        else
            break;
    }
    TestQueuesEmpty();
    m_fulls_and_queue.Clear();
    m_semis_or_queue.Clear();
    TestQueuesEmpty();
}

// And rule stuff

namespace {

bool JoinAndCarriers(const bitset_t& left, const bitset_t& right,
                     const bitset_t& captured, bitset_t& combined)
{
    const bitset_t overlap = left & right;
    if (overlap.none())
        combined = left | right;
    else if (BitsetUtil::IsSubsetOf(overlap, captured))
        combined = left | right | captured;
    else
        return false;
    return true;
}

} // namespace

void VCS::AndFull(HexPoint x, HexPoint y, const bitset_t& carrier,
                  bitset_t* processedPeers)
{
    BenzeneAssert(x == m_groups->CaptainOf(x));
    BenzeneAssert(y == m_groups->CaptainOf(y));
    BenzeneAssert(x != y);
    BenzeneAssert(m_brd->GetColor(x) != !m_color);
    BenzeneAssert(m_brd->GetColor(y) != !m_color);

    if (!m_fulls[x][y]->TrySetProcessed(carrier))
        return;
    // Pair flags survive carrier replacement. Old() checks each partner.
    processedPeers[x].set(y);
    processedPeers[y].set(x);

    bitset_t xyCapturedSet = m_capturedSet[x] | m_capturedSet[y];
    AndFull(x, y, carrier, m_groups->GetGroup(y).Color(), xyCapturedSet,
            processedPeers[y]);
    AndFull(y, x, carrier, m_groups->GetGroup(x).Color(), xyCapturedSet,
            processedPeers[x]);
}

inline void VCS::AndFull(HexPoint x, HexPoint z, bitset_t carrier,
                         HexColor zcolor, const bitset_t& xzCapturedSet,
                         const bitset_t& processedPeers)
{
    if (!m_param->and_over_edge && HexPointUtil::isEdge(z))
        return;
    // An empty carrier dominates every AND result.
    bitset_t peers = processedPeers;
    peers -= carrier | m_groups->GetGroup(x).Nbs();
    peers.reset(x);
    if (zcolor == EMPTY)
        AndFullEmptyFull(x, z, carrier.set(z), xzCapturedSet, peers);
    else
        AndFullStoneFull(x, z, carrier, xzCapturedSet, peers);
}

inline void VCS::AndFullEmptyFull(HexPoint x, HexPoint z, const bitset_t& carrier,
                                  const bitset_t& xzCapturedSet,
                                  const bitset_t& processedPeers)
{
    for (BitsetIterator it(processedPeers); it; ++it)
    {
        HexPoint y = *it;
        BenzeneAssert(y == m_groups->CaptainOf(y));
        BenzeneAssert(x != y && z != y);
        BenzeneAssert(!carrier.test(y));
        AndFullEmptyFull(x, z, y, carrier, xzCapturedSet | m_capturedSet[y]);
    }
}

inline void VCS::AndFullEmptyFull(HexPoint x, HexPoint z, HexPoint y,
                         const bitset_t& carrier, const bitset_t& xyCapturedSet)
{
    AndList* fulls = m_fulls[x][y];
    // All extensions contain this carrier. A match at the front
    // leaves the list order unchanged.
    if (fulls && fulls->FrontIsSubsetOf(carrier))
        return;
    const AndList* partners = m_fulls[z][y];
    BenzeneAssert(partners);
    OrList* semis = m_semis[x][y];
    auto add = [&](const bitset_t& joined)
    {
        ++m_statistics.and_semi_attempts;
        if (fulls && fulls->SupersetOfAny(joined))
            return;
        if (!semis)
            semis = m_semis.Put(x, y, joined);
        else if (!semis->TryAdd(joined))
            return;
        if (semis->TryQueue(xyCapturedSet))
            m_semis_or_queue.Push(Ends(x, y));
        ++m_statistics.and_semi_successes;
    };
    if (m_groups->GetGroup(z).Nbs().test(y))
    {
        BenzeneAssert(partners->Count() == 1 && partners->GetIntersection().none());
        add(carrier);
        return;
    }
    if (!BitsetUtil::IsSubsetOf(partners->GetIntersection() & carrier,
                               xyCapturedSet))
        return;
    for (CarrierList::Iterator it(*partners); it; ++it)
    {
        if (!it.Old() || it.Carrier().test(x))
            continue;
        bitset_t joined;
        if (JoinAndCarriers(carrier, it.Carrier(), xyCapturedSet, joined))
            add(joined);
    }
}

inline void VCS::AndFullStoneFull(HexPoint x, HexPoint z, const bitset_t& carrier,
                                  const bitset_t& xzCapturedSet,
                                  const bitset_t& processedPeers)
{
    for (BitsetIterator it(processedPeers); it; ++it)
    {
        HexPoint y = *it;
        BenzeneAssert(y == m_groups->CaptainOf(y));
        BenzeneAssert(x != y && z != y);
        BenzeneAssert(!carrier.test(y));
        AndFullStoneFull(x, z, y, carrier, xzCapturedSet | m_capturedSet[y]);
    }
}

inline void VCS::AndFullStoneFull(HexPoint x, HexPoint z, HexPoint y,
                         const bitset_t& carrier, const bitset_t& xyCapturedSet)
{
    AndList* fulls = m_fulls[x][y];
    if (fulls && fulls->FrontIsSubsetOf(carrier))
        return;
    const AndList* partners = m_fulls[z][y];
    BenzeneAssert(partners);
    if (m_groups->GetGroup(z).Nbs().test(y))
    {
        BenzeneAssert(partners->Count() == 1 && partners->GetIntersection().none());
        TryAddFull(x, y, carrier);
        return;
    }
    if (!BitsetUtil::IsSubsetOf(partners->GetIntersection() & carrier,
                               xyCapturedSet))
        return;
    OrList* semis = m_semis[x][y];
    for (CarrierList::Iterator it(*partners); it; ++it)
    {
        if (!it.Old() || it.Carrier().test(x))
            continue;
        bitset_t joined;
        if (!JoinAndCarriers(carrier, it.Carrier(), xyCapturedSet, joined))
            continue;
        if (!fulls)
            fulls = m_fulls.Put(x, y, joined);
        else if (!fulls->TryAdd(joined, m_param->limit_fulls))
            continue;
        m_fulls_and_queue.Push(Full(x, y, joined));
        if (semis)
            semis->RemoveSupersetsOf(joined);
    }
}

void VCS::OrSemis(HexPoint x, HexPoint y)
{
    BenzeneAssert(x != y);
    OrList* xy_semis = m_semis[x][y];
    BenzeneAssert(xy_semis);
    AndList *xy_fulls = m_fulls[x][y];
    m_statistics.doOrs++;
    std::vector<bitset_t> new_fulls = m_param->limit_or ?
        VCOr(*xy_semis, xy_fulls ? xy_fulls->GetAllIntersection() : bitset_t().set(),
             m_capturedSet[x], m_capturedSet[y]) :
        VCOr(*xy_semis, xy_fulls ? *xy_fulls : CarrierList(),
             m_capturedSet[x], m_capturedSet[y]);
    xy_semis->MarkAllProcessed();
    if (new_fulls.empty())
        return;
    m_statistics.goodOrs++;
    m_statistics.or_attempts += new_fulls.size();
    m_statistics.or_successes += new_fulls.size();
    if (!xy_fulls)
        xy_fulls = m_fulls.Put(x, y);
    for (std::vector<bitset_t>::iterator it = new_fulls.begin();
            it != new_fulls.end(); ++it)
        if (xy_fulls->TryAdd(*it, m_param->limit_fulls))
            m_fulls_and_queue.Push(Full(x, y, *it));
}

vector<bitset_t> benzene::VCOr(const CarrierList& semis, bitset_t cands,
                               const bitset_t& xCapturedSet,
                               const bitset_t& yCapturedSet)
{
    vector<bitset_t> res;
    bitset_t capturedSet;
    if (cands.none())
        return res;
    const bool captures = (xCapturedSet | yCapturedSet).any();
    if (!captures && semis.Count() == 2)
    {
        CarrierList::Iterator first(semis), second(semis);
        ++second;
        const bitset_t& left = first.Carrier();
        const bitset_t& right = second.Carrier();
        if (left.any() && right.any())
        {
            if ((!first.Old() || !second.Old()) && (left & right).none()
                && !BitsetUtil::IsSubsetOf(cands, left | right))
                res.push_back(left | right);
            return res;
        }
    }
    // A semi containing every candidate cannot narrow the intersection
    // even as the candidate set shrinks.
    const bitset_t commonNew = semis.GetNewIntersection();
    if (!captures)
        cands -= commonNew;
    while (cands.any())
    {
        if (captures)
        {
            bitset_t common;
            common.set();
            for (CarrierList::Iterator i(semis); i; ++i)
                if (!BitsetUtil::IsSubsetOf(cands, i.Carrier()))
                    common &= i.Carrier();
            cands -= commonNew;
            if (cands.none())
                break;
            if (!BitsetUtil::IsSubsetOf(common, capturedSet))
                capturedSet |= xCapturedSet;
            if (!BitsetUtil::IsSubsetOf(common, capturedSet))
                capturedSet |= yCapturedSet;
            if (!BitsetUtil::IsSubsetOf(common, capturedSet))
                break;
            cands -= capturedSet;
            if (cands.none())
                break;
        }

        const std::size_t a = cands._Find_first();
        bitset_t I, U = capturedSet;
        I.set();
        // Only a smaller intersection changes the greedy union.
        for (CarrierList::Iterator i(semis); i; ++i)
        {
            const bitset_t& carrier = i.Carrier();
            if (carrier.test(a) || BitsetUtil::IsSubsetOf(I, carrier))
                continue;
            I &= carrier;
            U |= carrier;
            if (BitsetUtil::IsSubsetOf(I, capturedSet))
                break;
        }
        if (BitsetUtil::IsSubsetOf(I, capturedSet))
        {
            res.push_back(U);
            cands &= U;
        }
        else
        {
            cands.reset(a);
            // For b in I, every semi contains a or b.
            if (!captures)
                cands -= I;
        }
    }
    return res;
}

inline bool VCS::TryAddFull(HexPoint x, HexPoint y, bitset_t carrier)
{
    BenzeneAssert(x != y);
    AndList* fulls = m_fulls[x][y];
    if (!fulls)
        fulls = m_fulls.Put(x, y, carrier);
    else if (!fulls->TryAdd(carrier, m_param->limit_fulls))
        return false;
    m_fulls_and_queue.Push(Full(x, y, carrier));
    OrList* semis = m_semis[x][y];
    if (semis)
        semis->RemoveSupersetsOf(carrier);
    return true;
}

inline bool VCS::TryAddSemi(HexPoint x, HexPoint y, const bitset_t& carrier)
{
    BenzeneAssert(x != y);
    AndList* fulls = m_fulls[x][y];
    if (fulls && fulls->SupersetOfAny(carrier))
        return false;
    OrList* semis = m_semis[x][y];
    if (!semis)
        semis = m_semis.Put(x, y, carrier);
    else if (!semis->TryAdd(carrier))
        return false;
    if (semis->TryQueue(m_capturedSet[x] | m_capturedSet[y]))
        m_semis_or_queue.Push(Ends(x, y));
    return true;
}

inline void VCS::Backup::Create(VCS& vcs)
{
    vcs.TestQueuesEmpty();
    fulls.Create(vcs.m_fulls);
    semis.Create(vcs.m_semis);
}

inline void VCS::Backup::Restore(VCS& vcs)
{
    vcs.TestQueuesEmpty();
    fulls.Restore(vcs.m_fulls);
    semis.Restore(vcs.m_semis);
}

bitset_t VCS::GetSmallestSemisUnion() const
{
    return SemiGreedyUnion(m_edge1, m_edge2);
}

bool VCS::SmallestFullCarrier(bitset_t& carrier) const
{
    AndList* fulls = m_fulls[m_edge1][m_edge2];
    if (!fulls)
        return false;
    if (fulls->IsEmpty())
        return false;
    size_t best = std::numeric_limits<size_t>::max();
    for (CarrierList::Iterator i(*fulls); i; ++i)
    {
        size_t count = i.Carrier().count();
        if (count < best)
        {
            best = count;
            carrier = i.Carrier();
        }
    }
    return true;
}

int VCS::FullAdjacent(HexPoint x, HexPoint y) const
{
    AndList* fulls = m_fulls[x][y];
    if (!fulls)
        return -1;
    if (fulls->IsEmpty())
        return -1;
    CarrierList::Iterator i(*fulls);
    return i.Carrier().any() ? 1 : 0;
}

bool VCS::SmallestSemiCarrier(bitset_t& carrier) const
{
    OrList* semis = m_semis[m_edge1][m_edge2];
    if (!semis)
        return false;
    if (semis->IsEmpty())
        return false;
    size_t best = std::numeric_limits<size_t>::max();
    for (CarrierList::Iterator i(*semis); i; ++i)
    {
        size_t count = i.Carrier().count();
        if (count < best)
        {
            best = count;
            carrier = i.Carrier();
        }
    }
    return true;
}

HexPoint VCS::SemiKey(bitset_t carrier, HexPoint x, HexPoint y) const
{
    bitset_t pairCapturedSet = m_capturedSet[x] | m_capturedSet[y];
    for (BitsetIterator k(carrier); k; ++k)
    {
        bitset_t capturedSet = pairCapturedSet | m_capturedSet[*k];
        if (!BitsetUtil::IsSubsetOf(capturedSet, carrier))
            capturedSet.reset();
        AndList* fulls1 = m_fulls[x][*k];
        if (!fulls1)
            continue;
        AndList* fulls2 = m_fulls[y][*k];
        if (!fulls2)
            continue;
        for (CarrierList::Iterator i(*fulls1); i; ++i)
        {
            if (!BitsetUtil::IsSubsetOf(i.Carrier(), carrier))
                continue;
            for (CarrierList::Iterator j(*fulls2); j; ++j)
            {
                if (!BitsetUtil::IsSubsetOf(j.Carrier(), carrier))
                    continue;
                if (BitsetUtil::IsSubsetOf(i.Carrier() & j.Carrier(),
                                           capturedSet))
                    return *k;
            }
        }
    }
    // A pattern's missing premise gives its key without explicit AND parents.
    if (m_param->use_patterns)
    {
        const VCPatternSet& patterns =
            VCPattern::GetPatterns(m_brd->Width(), m_brd->Height(), m_color);
        const bitset_t own = m_brd->GetColor(m_color) & m_brd->Const().GetCells();
        const bitset_t opponent =
            m_brd->GetColor(!m_color) & m_brd->Const().GetCells();
        const std::size_t count = m_has_pattern_root
            ? m_root_patterns.size() : patterns.size();
        for (std::size_t index = 0; index < count; ++index)
        {
            const VCPattern& pat = patterns[m_has_pattern_root
                ? m_root_patterns[index] : index];
            if (pat.Name() == m_param->disabled_pattern
                || (!m_param->use_non_edge_patterns
                    && !HexPointUtil::isEdge(pat.Endpoint(0))
                    && !HexPointUtil::isEdge(pat.Endpoint(1)))
                || (pat.NotOpponent() & opponent).any())
                continue;
            const HexPoint a = m_groups->CaptainOf(pat.Endpoint(0));
            const HexPoint b = m_groups->CaptainOf(pat.Endpoint(1));
            if (!((a == x && b == y) || (a == y && b == x)))
                continue;
            bitset_t patternCarrier;
            HexPoint key;
            if (PatternSemiCarrier(pat, *m_brd, m_color, pat.MustHave() - own,
                                   patternCarrier, key)
                && BitsetUtil::IsSubsetOf(patternCarrier, carrier))
                return key;
        }
    }
    BenzeneAssert(false /* always should find a key */);
    return INVALID_POINT;
}

HexPoint VCS::SmallestSemiKey() const
{
    bitset_t carrier;
    return SmallestSemiCarrier(carrier)
        ? SemiKey(carrier, m_edge1, m_edge2) : INVALID_POINT;
}

bool VCS::FullExists(HexPoint x, HexPoint y) const
{
    AndList* fulls = m_fulls[x][y];
    if (!fulls)
        return false;
    return !fulls->IsEmpty();
}

bool VCS::FullExists() const
{
    return FullExists(m_edge1, m_edge2);
}

bool VCS::SemiExists() const
{
    OrList* semis = m_semis[m_edge1][m_edge2];
    if (!semis)
        return false;
    return !semis->IsEmpty();
}

bool VCS::SemiExists(HexPoint x, HexPoint y) const
{
    OrList* semis = m_semis[x][y];
    if (!semis)
        return false;
    return !semis->IsEmpty();
}

static CarrierList empty_carrier_list;

const CarrierList& VCS::GetFullCarriers(HexPoint x, HexPoint y) const
{
    AndList* fulls = m_fulls[x][y];
    if (!fulls)
        return empty_carrier_list;
    return *fulls;
}

const CarrierList& VCS::GetSemiCarriers(HexPoint x, HexPoint y) const
{
    OrList* semis = m_semis[x][y];
    if (!semis)
        return empty_carrier_list;
    return *semis;
}

const CarrierList& VCS::GetFullCarriers() const
{
    return GetFullCarriers(m_edge1, m_edge2);
}

const CarrierList& VCS::GetSemiCarriers() const
{
    OrList* semis = m_semis[m_edge1][m_edge2];
    if (!semis)
        return empty_carrier_list;
    return *semis;
}

bitset_t VCS::GetFullNbs(HexPoint x) const
{
    return m_fulls[x].Entries();
}

bitset_t VCS::GetSemiNbs(HexPoint x) const
{
    return m_semis[x].Entries();
}

bitset_t VCS::FullIntersection(HexPoint x, HexPoint y) const
{
    AndList* fulls = m_fulls[x][y];
    // Closure processes all surviving fulls before this query.
    BenzeneAssert(!fulls
                  || fulls->GetIntersection() == fulls->GetAllIntersection());
    return fulls ? fulls->GetIntersection() : bitset_t().set();
}

bitset_t VCS::FullGreedyUnion(HexPoint x, HexPoint y) const
{
    AndList* fulls = m_fulls[x][y];
    return fulls ? fulls->GetGreedyUnion() : EMPTY_BITSET;
}

bitset_t VCS::SemiIntersection(HexPoint x, HexPoint y) const
{
    OrList* semis = m_semis[x][y];
    return semis ? semis->GetIntersection() : bitset_t().set();
}

bitset_t VCS::SemiIntersection() const
{
    return SemiIntersection(m_edge1, m_edge2);
}

bitset_t VCS::SemiGreedyUnion(HexPoint x, HexPoint y) const
{
    OrList* semis = m_semis[x][y];
    return semis ? semis->GetGreedyUnion() : EMPTY_BITSET;
}
