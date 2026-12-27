//----------------------------------------------------------------------------
/** @file DfpnSolver.cpp */
//----------------------------------------------------------------------------

#include "SgSystem.h"
#include "SgWrite.h"

#include "BitsetIterator.hpp"
#include "BoardUtil.hpp"
#include "DfpnSolver.hpp"
#include "EdgeCuts.hpp"
#include "EndgameUtil.hpp"
#include "HexColor.hpp"
#include "HexPoint.hpp"
#include "HexSgUtil.hpp"
#include "PatternState.hpp"
#include "ProofUtil.hpp"
#include "Resistance.hpp"
#include "VCPattern.hpp"

#include <cstring>
#include <boost/filesystem/path.hpp>
#include <boost/scoped_array.hpp>

using namespace benzene;
using namespace std;
using namespace boost::gregorian;
using namespace boost::posix_time;

using std::ceil;

//----------------------------------------------------------------------------

/** Current version of the dfpn database.
    Update this if DfpnData changes to prevent old out-of-date
    databases from being loaded. */
const std::string DfpnDB::DFPN_DB_VERSION(
    "BENZENE_DFPN_DB_VER_0004_" + std::to_string(MAX_WIDTH)
    + (MAX_WIDTH == MAX_HEIGHT ? "" : "x" + std::to_string(MAX_HEIGHT)));

//----------------------------------------------------------------------------

#ifndef NDEBUG
void DfpnBounds::CheckConsistency() const
{
    // Check range
    BenzeneAssert(phi <= INFTY);
    BenzeneAssert(delta <= INFTY);
    // one is 0 iff the other is infinity
    BenzeneAssert(0 != phi || INFTY == delta);
    BenzeneAssert(INFTY != phi || 0 == delta);
    BenzeneAssert(0 != delta || INFTY == phi);
    BenzeneAssert(INFTY != delta || 0 == phi);
}
#else
void DfpnBounds::CheckConsistency() const
{
}
#endif

//----------------------------------------------------------------------------

void VirtualBoundsTT::Store(int id, size_t depth, SgHashCode hash,
                            const DfpnBounds& bounds)
{
    if (depth >= data.size())
        data.resize(depth + 1);
    else
    {
        std::vector<Entry>& level = data[depth];
        for (size_t i = 0; i < level.size(); ++i)
            if (level[i].hash == hash)
            {
                level[i].workers.set(id);
                level[i].bounds = bounds;
                return;
            }
    }
    Entry entry;
    entry.hash = hash;
    entry.workers.set(id);
    entry.bounds = bounds;
    data[depth].push_back(entry);
}

void VirtualBoundsTT::Lookup(size_t depth, SgHashCode hash,
                             DfpnBounds& bounds)
{
    if (depth >= data.size())
        return;
    const std::vector<Entry>& level = data[depth];
    for (size_t i = 0; i < level.size(); ++i)
        if (level[i].hash == hash)
        {
            bounds = level[i].bounds;
            return;
        }
}

void VirtualBoundsTT::Remove(int id, size_t depth, SgHashCode hash,
                             const DfpnBounds& bounds, bool solved,
                             DfpnThreadFlag* path_solved)
{
    std::vector<Entry>& level = data[depth];
    for (size_t i = 0; i < level.size(); ++i)
        if (level[i].hash == hash)
        {
            level[i].workers.reset(id);
            if (level[i].workers.none())
            {
                level[i] = level.back();
                level.pop_back();
            }
            else
            {
                level[i].bounds = bounds;
                if (solved)
                {
                    for (int tid = 0; tid < DFPN_MAX_THREADS; tid++)
                        if (level[i].workers[tid])
                            path_solved[tid].value.store(true);
                }
            }
            return;
        }
}

//----------------------------------------------------------------------------

DfpnChildren::DfpnChildren()
{
}

void DfpnChildren::SetChildren(const std::vector<HexPoint>& children)
{
    m_children = children;
}

void DfpnChildren::PlayMove(std::size_t index, HexState& state) const
{
    state.PlayMove(m_children[index]);
}

void DfpnChildren::UndoMove(std::size_t index, HexState& state) const
{
    state.UndoMove(m_children[index]);
}

std::size_t DfpnChildren::MoveIndex(HexPoint x) const
{
    for (std::size_t i = 0; i < m_children.size(); ++i)
        if (m_children[i] == x)
            return i;
    // Useful for instance for the index of the reverser, as it
    // may not be defined:
    return 0;
}

template <class T>
const DfpnBounds DfpnChildren::GetBounds(
			   size_t i,
			   const std::vector<T>& childrenBounds) const
{
    return childrenBounds[i].GetBounds(FirstMove(i));
}

//----------------------------------------------------------------------------

/** @page dfpnguifx Dfpn Progress Indication
    @ingroup dfpn

    It is difficult to present the user with meaningful progress
    indication in dfpn. The current method simply displays the current
    (phi, delta) bounds of each child of the root. This is output
    whenever a child's bound changes. This is reasonably useful,
    except in the case where only a single child remains and the
    search is stuck several ply deep.
*/

DfpnSolver::GuiFx::GuiFx(const DfpnSolver& solver)
    : m_solver(solver),
      m_pvDoShift(false),
      m_timeOfLastWrite(0.0),
      m_delay(1.0)
{
}

void DfpnSolver::GuiFx::ClearChildren()
{
    boost::lock_guard<boost::mutex> lock(m_mutex);
    m_data.clear();
}

void DfpnSolver::GuiFx::SetChildren(const DfpnChildren& children,
                                    const std::vector<DfpnData>& data)
{
    boost::lock_guard<boost::mutex> lock(m_mutex);
    m_children = children;
    m_data = data;
}

void DfpnSolver::GuiFx::SetChildrenOnce(const DfpnChildren& children,
                                        const std::vector<DfpnData>& data)
{
    boost::lock_guard<boost::mutex> lock(m_mutex);
    if (m_data.empty())
    {
        m_children = children;
        m_data = data;
    }
}

void DfpnSolver::GuiFx::SetFirstPlayer(HexColor color)
{
    m_firstColor = color;
}

void DfpnSolver::GuiFx::SetPV()
{
    SetPV(std::vector<std::pair<HexPoint, DfpnBounds> >());
}

void DfpnSolver::GuiFx::SetPV(HexPoint move, DfpnBounds bounds)
{
    SetPV(std::vector<std::pair<HexPoint, DfpnBounds> >(1, std::make_pair(move, bounds)));
}

void DfpnSolver::GuiFx::SetPV(const std::vector<std::pair<HexPoint, DfpnBounds> >& pv)
{
    boost::lock_guard<boost::mutex> lock(m_mutex);
    if (m_pvDoShift)
    {
        m_pvToWrite = m_pvCur;
        m_pvDoShift = false;
    }
    m_pvCur = pv;
    std::size_t i = 0;
    for (; i < std::min(m_pvToWrite.size(), pv.size()); ++i)
        if (m_pvToWrite[i].first != pv[i].first)
            break;
    m_pvToWrite.resize(i);
}

void DfpnSolver::GuiFx::UpdateBounds(HexPoint move, const DfpnBounds& bounds)
{
    boost::lock_guard<boost::mutex> lock(m_mutex);
    if (m_data.empty())
        return;
    for (std::size_t i = 0; i < m_children.Size(); ++i)
        if (m_children.FirstMove(i) == move)
        {
            m_data[i].m_bounds = bounds;
            break;
        }
}

/** Always writes output. */
void DfpnSolver::GuiFx::WriteForced()
{
    DoWrite();
}

/** Writes output only if last write was more than m_delay seconds
    ago or if the move is different. */
void DfpnSolver::GuiFx::Write()
{
    double currentTime = SgTime::Get();
    if (currentTime < m_timeOfLastWrite + m_delay)
        return;
    m_timeOfLastWrite = currentTime;
    DoWrite();
}

/** Writes progress indication. */
void DfpnSolver::GuiFx::DoWrite()
{
    boost::lock_guard<boost::mutex> lock(m_mutex);
    if (m_data.empty())
        return;
    std::ostringstream os;
    os << "gogui-gfx:\n";
    os << "dfpn\n";
    os << "VAR";
    std::vector<int> pv_idx(BITSETSIZE, -1);
    std::vector<HexPoint> to_print;
    int numLosses = 0;
    for (std::size_t i = 0; i < m_children.Size(); ++i)
    {
        HexPoint move = m_children.FirstMove(i);
        pv_idx[move] = 0;
        to_print.push_back(move);
        if (m_data[i].m_bounds.IsWinning())
            numLosses++;
    }
    HexColor color = m_firstColor;
    size_t pv_size = std::min(m_pvToWrite.size() + 1, m_pvCur.size());
    for (std::size_t i = 0; i < pv_size; ++i)
    {
        os << ' ' << (color == BLACK ? 'B' : 'W')
           << ' ' << m_pvCur[i].first;
        HexPoint move = m_pvCur[i].first;
        if (pv_idx[move] < 0 && m_solver.GuiFxDeepBounds())
            to_print.push_back(move);
        pv_idx[move] = (int)(i + 1);
        color = !color;
    }
    os << '\n';
    m_pvDoShift = true;
    os << "LABEL";
    for (size_t i = 0; i < to_print.size(); ++i)
    {
        os << ' ' << to_print[i];
        size_t idx = pv_idx[to_print[i]];
        DfpnBounds bounds;
        if (idx > 0 && m_solver.GuiFxDeepBounds())
        {
            bounds = m_pvCur[idx - 1].second;
            if ((idx & 1) == 0)
                std::swap(bounds.phi, bounds.delta);
        }
        else
            bounds = m_data[i].m_bounds;
        if (0 == bounds.phi)
        {
            os << " L";
            if (idx)
                os << idx;
        }
        else if (0 == bounds.delta)
        {
            os << " W";
            if (idx)
                os << idx;
        }
        else
        {
            os << ' ' << bounds.delta << '@';
            if (idx)
                os << idx;
            os << '@' << bounds.phi;
        }
    }
    os << '\n';
    os << "TEXT ";
    os << numLosses << '/' << m_children.Size() << " proven losses, var:";
    for (std::size_t i = 0; i < m_pvCur.size(); ++i)
        os << ' ' << m_pvCur[i].first;
    os << "\n\n";
    std::cout << os.str();
    std::cout.flush();
}

//----------------------------------------------------------------------------

const DfpnBounds& DfpnData::GetBounds(HexPoint lastMove) const
{
    if (IsReversible(lastMove))
        return m_reversibleBounds;
    return m_bounds;
}

int DfpnData::PackedSize() const
{
    return sizeof(m_bounds)
        + sizeof(m_bestMove)
        + sizeof(m_fillin[BLACK])
        + sizeof(m_fillin[WHITE])
        + sizeof(m_proof)
        + sizeof(m_hasProof)
        + sizeof(m_reversible)
        + (m_reversible ? 
	   sizeof(m_reverser)
	   + sizeof(m_reversibleBounds)
	   : 0)
        + sizeof(m_work)
        + sizeof(m_evaluationScore)
        + sizeof(short) * (m_children.Size() + 1);
}

namespace {

// Variable-length records can leave fields unaligned.
template<class T>
void WriteField(byte*& out, const T& value)
{
    std::memcpy(out, &value, sizeof(value));
    out += sizeof(value);
}

template<class T>
void ReadField(const byte*& in, T& value)
{
    std::memcpy(&value, in, sizeof(value));
    in += sizeof(value);
}

} // namespace

void DfpnData::Pack(byte* data) const
{
    byte* out = data;
    WriteField(out, m_bounds);
    WriteField(out, m_bestMove);
    WriteField(out, m_fillin[BLACK]);
    WriteField(out, m_fillin[WHITE]);
    WriteField(out, m_proof);
    WriteField(out, m_reversible);
    if (m_reversible)
    {
        WriteField(out, m_reverser);
        WriteField(out, m_reversibleBounds);
    }
    WriteField(out, m_work);
    WriteField(out, m_evaluationScore);
    for (HexPoint move : m_children.m_children)
        WriteField(out, static_cast<short>(move));
    WriteField(out, static_cast<short>(INVALID_POINT));
    WriteField(out, m_hasProof);
    if (out - data != PackedSize())
        throw BenzeneException("Bad size!");
}

void DfpnData::Unpack(const byte* data)
{
    ReadField(data, m_bounds);
    ReadField(data, m_bestMove);
    ReadField(data, m_fillin[BLACK]);
    ReadField(data, m_fillin[WHITE]);
    ReadField(data, m_proof);
    ReadField(data, m_reversible);
    if (m_reversible)
    {
        ReadField(data, m_reverser);
        ReadField(data, m_reversibleBounds);
    }
    else
    {
        m_reverser = INVALID_POINT;
        m_reversibleBounds = DfpnBounds();
    }
    ReadField(data, m_work);
    ReadField(data, m_evaluationScore);
    std::vector<HexPoint> moves;
    while (true)
    {
        short move;
        ReadField(data, move);
        if (move == INVALID_POINT)
            break;
        moves.push_back(static_cast<HexPoint>(move));
    }
    m_children.SetChildren(moves);
    ReadField(data, m_hasProof);
    Validate();
}

void DfpnData::Rotate(const ConstBoard& brd)
{
    std::vector<HexPoint>& moves = m_children.m_children;
    for (std::size_t i = 0; i < moves.size(); ++i)
        moves[i] = BoardUtil::Rotate(brd, moves[i]);
    m_bestMove = BoardUtil::Rotate(brd, m_bestMove);
    for (BWIterator c; c; ++c)
        m_fillin[*c] = BoardUtil::Rotate(brd, m_fillin[*c]);
    m_proof = BoardUtil::Rotate(brd, m_proof);
    m_reversible = BoardUtil::Rotate(brd, m_reversible);
    m_reverser = BoardUtil::Rotate(brd, m_reverser);
}

bool DfpnData::ReplaceBy(const DfpnData& data) const
{
    if (m_bounds.IsSolved())
        return false;
    if (data.m_bounds.IsSolved())
        return true;
    return m_work < data.m_work;
}

//----------------------------------------------------------------------------

DfpnSolver::DfpnSolver()
    : m_positions(0),
      m_useGuiFx(false),
      m_guiFxDeepBounds(false),
      m_timelimit(0.0),
      m_wideningBase(1),
      m_wideningFactor(0.25f),
      m_epsilon(0.0f),
      m_threads(1),
      m_threadWork(1000),
      m_strategyProbe(0),
      m_useProofSets(false),
      m_cachePatternSemis(true),
      m_incrementalVcs(false),
      m_proofReuseCapacity(0),
      m_proofReuseNext(0),
      m_proofReuseWidth(0),
      m_proofReuseHeight(0),
      m_db_bak_filename("db.dump"),
      m_db_bak_start(date(2012,2,11),hours(3)),
      m_db_bak_period(hours(-48)),
      m_tt_bak_filename("tt.dump"),
      m_tt_bak_start(date(2012,2,11),hours(3)),
      m_tt_bak_period(hours(-48)),
      m_guiFx(*this),
      m_allEvaluation(-2.5, 2.0, 45),
      m_allSolvedEvaluation(-2.5, 2.0, 45),
      m_winningEvaluation(-2.5, 2.0, 45),
      m_losingEvaluation(-2.5, 2.0, 45)
{
}

DfpnSolver::~DfpnSolver()
{
}

bool DfpnSolver::UseProofSets() const
{
    return m_useProofSets;
}

LocalDecomposition::Result DfpnSolver::ProveDecomposition(
    const HexState& state, DfpnStates& positions, HexColor winner,
    const std::vector<LocalDecomposition::Contract>& contracts,
    size_t nodeBudgetPerContract, const std::string& excludedPattern,
    bool useLocalPatterns)
{
    LocalDecomposition::Result result = LocalDecomposition::Solve(
        state.Position(), winner, state.ToPlay(), contracts, nodeBudgetPerContract,
        excludedPattern, useLocalPatterns);
    if (!result.proved)
        return result;
    StoreVerifiedProof(state, positions, winner, result.support, result.nodes,
                       result.firstMove);
    return result;
}

void DfpnSolver::StoreVerifiedProof(
    const HexState& state, DfpnStates& positions, HexColor winner,
    const bitset_t& support, size_t work, HexPoint firstMove)
{
    m_positions = &positions;
    PrepareProofReuse(state.Position());
    DfpnData data;
    data.Validate();
    if (winner == state.ToPlay())
        DfpnBounds::SetToWinning(data.m_bounds);
    else
        DfpnBounds::SetToLosing(data.m_bounds);
    data.m_reversibleBounds = data.m_bounds;
    data.m_bestMove = firstMove;
    data.m_reversible = INVALID_POINT;
    data.m_reverser = INVALID_POINT;
    data.m_evaluationScore = 0.0;
    data.m_work = work;
    data.m_proof = support;
    data.m_hasProof = true;
    // Distinct proofs of the same state can cover different attacks.
    StoreProofReuse(state, data);
    TTWrite(state, data);
}

LocalDecomposition::Result DfpnSolver::ProveWiredDecomposition(
    const HexState& state, HexBoard& board, DfpnStates& positions,
    HexColor winner, const std::vector<LocalWiring::Contract>& contracts,
    double secondsPerContract)
{
    struct RestoreOptions
    {
        DfpnSolver& solver;
        double seconds;
        bool proofSets;
        ~RestoreOptions()
        {
            solver.SetTimelimit(seconds);
            solver.SetUseProofSets(proofSets);
        }
    } restore = {*this, Timelimit(), UseProofSets()};
    SetTimelimit(secondsPerContract);
    SetUseProofSets(true);
    std::vector<LocalDecomposition::Contract> goals;
    std::vector<LocalConnection::Result> certificates;
    for (const LocalWiring::Contract& contract : contracts)
    {
        StoneBoard wired(state.Position().Width(), state.Position().Height());
        size_t privateNodes;
        if (!LocalWiring::Realize(state.Position(), winner, contract, wired,
                                 privateNodes))
            return LocalDecomposition::Result();
        HexBoard localBoard(board);
        localBoard.GetPosition().SetPosition(wired);
        const HexColor color = contract.WiredColor(winner);
        const HexState localState(wired, !color);
        PointSequence pv;
        if (StartSearch(localState, localBoard, positions, pv) != color)
            return LocalDecomposition::Result();
        DfpnData data;
        if (!DBRead(localState, data) || !data.m_bounds.IsLosing())
            return LocalDecomposition::Result();
        LocalConnection::Result certificate;
        certificate.status = LocalConnection::PROVED;
        certificate.toPlay = !winner;
        certificate.nodes = data.m_work + privateNodes;
        const bitset_t wiredSupport = data.m_hasProof
            ? data.m_proof : wired.GetEmpty() | wired.GetColor(color);
        certificate.support = state.Position().GetColor(winner)
            | contract.privateCells | LocalWiring::TransportSupport(
                state.Position(), winner, contract, wiredSupport);
        goals.push_back({contract.carrier | contract.privateCells,
                         contract.sources, contract.targets});
        certificates.push_back(certificate);
    }
    LocalDecomposition::Result result = LocalDecomposition::ComposeCertified(
        state.Position(), winner, state.ToPlay(), goals, certificates);
    if (result.proved)
        StoreVerifiedProof(state, positions, winner, result.support, result.nodes,
                           result.firstMove);
    return result;
}

void DfpnSolver::SetUseProofSets(bool enable)
{
    m_useProofSets = enable;
}

static DfpnData WinningParent(const HexState& state, HexPoint move,
                              const DfpnData& child, bool proofSets)
{
    BenzeneAssert(child.m_bounds.IsLosing());
    DfpnData data;
    data.Validate();
    DfpnBounds::SetToWinning(data.m_bounds);
    data.m_reversibleBounds = data.m_bounds;
    data.m_bestMove = move;
    if (proofSets)
    {
        data.m_proof = state.Position().GetColor(state.ToPlay())
            | (child.m_hasProof ? child.m_proof : state.Position().GetEmpty());
        data.m_proof.set(move);
        data.m_hasProof = true;
    }
    return data;
}

bool DfpnSolver::PromoteSolvedChild(const HexState& state,
                                  DfpnStates& positions, HexPoint move)
{
    if (!state.Position().Const().IsCell(move)
        || !state.Position().IsEmpty(move))
        return false;
    m_positions = &positions;
    PrepareProofReuse(state.Position());
    HexState child(state);
    child.PlayMove(move);
    DfpnData certified;
    if (!DBRead(child, certified) || !certified.IsValid()
        || !certified.m_bounds.IsLosing())
        return false;
    DfpnData previous;
    if ((m_positions->GetDB(state, previous) && previous.m_bounds.IsLosing())
        || (TTRead(state, previous) && previous.m_bounds.IsLosing()))
        return false;

    DfpnData data = WinningParent(state, move, certified, true);
    data.m_work = certified.m_work;
    StoreProofReuse(state, data);
    TTWrite(state, data);
    return data.m_bounds.IsWinning();
}

bool DfpnSolver::DeferPair(const HexState& state, DfpnStates& positions,
                           HexPoint attack, HexPoint reply)
{
    const HexColor winner = !state.ToPlay();
    for (const auto& pair : EdgeCut::DeferredPairs(state.Position(), winner, 6))
    {
        if (pair.attack != attack || pair.reply != reply) continue;
        HexState donor(state);
        donor.PlayMove(attack);
        donor.PlayMove(reply);
        m_positions = &positions;
        PrepareProofReuse(state.Position());
        DfpnData data;
        if (!DBRead(donor, data) || !data.IsValid() || !data.m_bounds.IsLosing())
            return false;
        // Only a certified support can justify conceding a contact.
        if (pair.lost.any()
            && (!data.m_hasProof || (data.m_proof & pair.lost).any()))
            return false;
        // Answer the first intrusion with its mate. Otherwise follow the donor.
        bitset_t support = state.Position().GetColor(winner)
            | (data.m_hasProof ? data.m_proof : state.Position().GetEmpty());
        support.set(attack);
        support.set(reply);
        StoreVerifiedProof(state, positions, winner, support, data.m_work, INVALID_POINT);
        return true;
    }
    return false;
}

size_t DfpnSolver::ProofReuseCapacity() const
{
    return m_proofReuseCapacity;
}

void DfpnSolver::SetProofReuseCapacity(size_t capacity)
{
    if (capacity == m_proofReuseCapacity)
        return;
    m_proofReuseCapacity = capacity;
    ClearProofReuse();
}

void DfpnSolver::PrintStatistics(HexColor winner,
                                 const PointSequence& pv) const
{
    size_t numMIDcalls = 0;
    size_t numVCbuilds = 0;
    size_t numVCreuses = 0;
    size_t numTerminal = 0;
    size_t totalWastedWork = 0;
    size_t proofPruned = 0;
    size_t proofChecks = 0;
    size_t proofHits = 0;
    for (int i = 0; i < m_threads; ++i)
    {
        numMIDcalls += m_threadStatistics[i].midCalls.load(
            std::memory_order_relaxed);
        numVCbuilds += m_threadStatistics[i].vcBuilds;
        numVCreuses += m_threadStatistics[i].vcReuses;
        numTerminal += m_threadStatistics[i].terminal;
        totalWastedWork += m_threadStatistics[i].wastedWork;
        proofPruned += m_threadStatistics[i].proofPruned;
        proofChecks += m_threadStatistics[i].proofChecks;
        proofHits += m_threadStatistics[i].proofHits;
    }
    std::ostringstream os;
    os << '\n'
       << SgWriteLabel("MID calls") << numMIDcalls << '\n'
       << SgWriteLabel("VC builds") << numVCbuilds << '\n'
       << SgWriteLabel("VC reused") << numVCreuses << '\n'
       << SgWriteLabel("Terminal") << numTerminal << '\n'
       << SgWriteLabel("Proof pruned") << proofPruned << '\n'
       << SgWriteLabel("Proof checks") << proofChecks << '\n'
       << SgWriteLabel("Proof hits") << proofHits << '\n'
       << SgWriteLabel("Work") << numMIDcalls + numTerminal << '\n'
       << SgWriteLabel("Wasted Work") << totalWastedWork
       << " (" << (double(totalWastedWork) * 100.0
                   / double(numMIDcalls + numTerminal)) << "%)\n"
       << SgWriteLabel("Elapsed Time") << m_timer.GetTime() << '\n'
       << SgWriteLabel("MIDs/sec") 
       << double(numMIDcalls) / m_timer.GetTime() << '\n'
       << SgWriteLabel("VCs/sec")
       << double(numVCbuilds) / m_timer.GetTime() << '\n';
    os << '\n' << SgWriteLabel("Consider Size");
    m_considerSetSize.Write(os);
    os << '\n' << SgWriteLabel("Move Index");
    m_moveOrderingIndex.Write(os);
    os << '\n' << SgWriteLabel("Move Percent");
    m_moveOrderingPercent.Write(os);
    os << '\n' << SgWriteLabel("Delta Increase");
    m_deltaIncrease.Write(os);
    os << '\n'
       << SgWriteLabel("Winner") << winner << '\n'
       << SgWriteLabel("PV") << HexPointUtil::ToString(pv) << '\n';
    if (m_positions->Database())
        os << '\n' << m_positions->Database()->GetStatistics().Write() << '\n';
    if (m_positions->HashTable())
        os << '\n' << *m_positions->HashTable() << '\n';
    LogInfo() << os.str();
}

std::string DfpnSolver::EvaluationInfo() const
{
    std::ostringstream os;
    os << "All:\n";
    m_allEvaluation.Write(os);
    os << "All Solved:\n";
    m_allSolvedEvaluation.Write(os);
    os << "Winning:\n";
    m_winningEvaluation.Write(os);
    os << "Losing:\n";
    m_losingEvaluation.Write(os);
    return os.str();
}

HexColor DfpnSolver::StartSearch(const HexState& state, HexBoard& board,
                                 DfpnStates& positions, PointSequence& pv)
{
    return StartSearch(state, board, positions, pv, 
                       DfpnBounds(DfpnBounds::MAX_WORK, DfpnBounds::MAX_WORK));
}

class RunDfpnThread
{
    DfpnSolver& solver;
    int id;
    const DfpnBounds& maxBounds;
    const HexState& state;
    HexBoard* board;
public:
    RunDfpnThread(DfpnSolver& solver, int id, const DfpnBounds& maxBounds,
                  const HexState& state, HexBoard* board)
        : solver(solver), id(id), maxBounds(maxBounds), state(state), board(board)
    { }

    void operator()()
    {
        solver.RunThread(id, maxBounds, state, board);
    }
};

HexColor DfpnSolver::StartSearch(const HexState& state, HexBoard& board,
                                 DfpnStates& positions, PointSequence& pv,
                                 const DfpnBounds& maxBounds)
{
    m_aborted.store(false);
    m_positions = &positions;
    PrepareProofReuse(state.Position());
    for (int i = 0; i < m_threads; ++i)
    {
        m_threadStatistics[i].terminal = 0;
        m_threadStatistics[i].midCalls.store(0, std::memory_order_relaxed);
        m_threadStatistics[i].vcBuilds = 0;
        m_threadStatistics[i].vcReuses = 0;
        m_threadStatistics[i].wastedWork = 0;
        m_threadStatistics[i].proofPruned = 0;
        m_threadStatistics[i].proofChecks = 0;
        m_threadStatistics[i].proofHits = 0;
        m_thread_path_solved[i].value.store(false);
    }
    m_moveOrderingPercent.Clear();
    m_moveOrderingIndex.Clear();
    m_considerSetSize.Clear();
    m_deltaIncrease.Clear();
    m_losingEvaluation.Clear();
    m_winningEvaluation.Clear();
    m_allEvaluation.Clear();
    m_allSolvedEvaluation.Clear();
    m_checkTimerAbortCalls = 0;
    
    // Skip search if already solved
    DfpnData data;
    if (DBRead(state, data) && data.m_bounds.IsSolved())
    {
        StoreProofReuse(state, data);
        LogInfo() << "Already solved!\n";
        HexColor w = data.m_bounds.IsWinning()
            ? state.ToPlay() : !state.ToPlay();
        SolverDBUtil::GetVariation(state, *m_positions, pv);
        LogInfo() << w << " wins!\n";
        LogInfo() << "PV: " << HexPointUtil::ToString(pv) << '\n';
        return w;
    }
    
    m_timer.Start();
    if (m_useGuiFx)
    {
        m_guiFx.ClearChildren();
        m_guiFx.SetFirstPlayer(state.ToPlay());
    }
    // A cached support can settle a new intrusion before worker setup.
    bitset_t critical = state.Position().GetEmpty();
    if (LookupProofReuse(state, data, critical, m_threadStatistics[0]))
    {
        data.m_work = 1;
        NotifyListeners(DfpnHistory(), data);
        DBWrite(state, data);
    }
    else
    {
        // Populate the shared pattern cache before workers start.
        if (board.VCBuilderParameters().use_patterns)
            for (BWIterator color; color; ++color)
                VCPattern::GetPatterns(board.Width(), board.Height(), *color);
        boost::scoped_array<boost::thread> threads(new boost::thread[m_threads]);
        std::vector<HexBoard*> workBoards(m_threads);
        for (int i = 0; i < m_threads; ++i)
            workBoards[i] = new HexBoard(board);
        TryDoBackups(true); // only adjust start time for next backup
        for (int i = 0; i < m_threads; i++)
        {
            RunDfpnThread run(*this, i, maxBounds, state, workBoards[i]);
            threads[i] = boost::thread(run);
        }
        for (int i = 0; i < m_threads; i++)
            threads[i].join();
    }
    m_timer.Stop();

    if (m_useGuiFx)
    {
        m_guiFx.SetPV();
        m_guiFx.WriteForced();
    }

    SolverDBUtil::GetVariation(state, *m_positions, pv);
    HexColor winner = EMPTY;
    if (DBRead(state, data) && data.m_bounds.IsSolved())
    {
        StoreProofReuse(state, data);
        winner = data.m_bounds.IsWinning()
            ? state.ToPlay() : !state.ToPlay();
    }
    PrintStatistics(winner, pv);

    if (m_aborted.load())
        LogInfo() << "Search aborted.\n";
    return winner;
}

bool DfpnSolver::CheckAbort(bool forceTimer)
{
    boost::lock_guard<boost::mutex> lock(m_abort_mutex);
    if (!m_aborted.load())
    {
        if (SgUserAbort()) 
        {
            m_aborted.store(true);
            LogInfo() << "DfpnSolver::CheckAbort(): Abort flag!\n";
            m_nothingToSearch_cond.notify_all();
        }
        else if (m_timelimit > 0)
        {
            if (forceTimer || m_checkTimerAbortCalls == 0)
            {
                double elapsed = m_timer.GetTime();
                if (elapsed > m_timelimit)
                {
                    m_aborted.store(true);
                    LogInfo() << "DfpnSolver::CheckAbort(): Timelimit!\n";
                    m_nothingToSearch_cond.notify_all();
                }
                else
                {
                    size_t numMIDcalls = 0;
                    for (int i = 0; i < m_threads; ++i)
                        numMIDcalls += m_threadStatistics[i].midCalls.load(
                            std::memory_order_relaxed);
                    if (numMIDcalls < 100)
                        m_checkTimerAbortCalls = 10;
                    else
                    {
                        size_t midsPerSec = static_cast<size_t>
                            (double(numMIDcalls) / elapsed);
                        m_checkTimerAbortCalls = midsPerSec / 2;
                    }
                }
            }
            else
                --m_checkTimerAbortCalls;
        }
    }
    return m_aborted.load();
}

void DfpnSolver::StoreVBounds(int id, size_t depth, TopMidData* d)
{
    BenzeneAssert(d);
    m_vtt.Store(id, depth, d->hash, d->vBounds);
    d = d->parent;
    if (!d)
        return;
    size_t maxChildIndex =
      ComputeMaxChildIndex(d->data.m_children,d->virtualBounds);
    UpdateBounds(d->vBounds, d->data.m_children,
		 d->virtualBounds, maxChildIndex);
    StoreVBounds(id, depth - 1, d);
}

size_t DfpnSolver::TopMid(const DfpnBounds& maxBounds,
                          DfpnData& data, DfpnBounds& vBounds,
                          TopMidData* parent, bool& midCalled)
{
    BenzeneAssert(!midCalled);
    size_t depth = m_history->Depth();
    if (data.IsValid())
    {
        ApplyMoveOrder(data);
        ApplyStrategy(data);
    }
    if (!maxBounds.GreaterThan(vBounds))
        return 0;

    size_t work = 0;
    TopMidData d(data, vBounds, m_state->Hash(), parent);

    bool claimedWin = data.ClaimedWin();
    bool isReversible = data.IsReversible(m_history->LastMove());
    DfpnBounds& bounds =
      (isReversible ? data.m_reversibleBounds : data.m_bounds);

    if (data.m_work < m_threadWork &&
        (depth != 0 || (data.m_work == 0)))
    {
        if (vBounds.phi <= vBounds.delta || claimedWin)
            DfpnBounds::SetToWinning(vBounds);
        else
            DfpnBounds::SetToLosing(vBounds);
        m_thread_path_solved[*m_thread_id].value.store(false);
        StoreVBounds(*m_thread_id, depth, &d);
        m_topmid_mutex.unlock();
	{
            std::vector<std::pair<HexPoint, DfpnBounds> > pv;
            for (TopMidData* d = parent; d; d = d->parent)
                pv.push_back(std::make_pair
			     (d->data.m_children.FirstMove(d->bestIndex),
			      d->childrenData[d->bestIndex]
			      .GetBounds(m_history->LastMove())));
            reverse(pv.begin(), pv.end());
            if (m_useGuiFx)
            {
                m_guiFx.SetPV(pv);
                m_guiFx.Write();
            }
            for (size_t i = 0; i < pv.size(); ++i)
            {
                if (i)
                    LogDfpnThread() << ' ';
                LogDfpnThread() << pv[i].first;
            }
            LogDfpnThread() << '\n';
        }
	if (parent)
	    work = MID(maxBounds, depth == 0 ? 1 : m_threadWork,
		       data, parent->data);
	else
	    work = MID(maxBounds, depth == 0 ? 1 : m_threadWork,
		       data);
        midCalled = true;
        m_topmid_mutex.lock();
        vBounds = bounds;
        DBWrite(*m_state, data);
        m_vtt.Remove(*m_thread_id, depth, d.hash, bounds,
                     bounds.IsSolved(), m_thread_path_solved);
        return work;
    }
    BenzeneAssert(data.IsValid());

    d.bestIndex = data.m_children.MoveIndex(data.m_bestMove);
    d.reverserIndex = data.m_children.MoveIndex(data.m_reverser);
    bool reverserChosen=false; 

    d.childrenData.resize(data.m_children.Size());
    d.virtualBounds.resize(data.m_children.Size());

    bool first = true;
    while (true)
    {
        if (first || midCalled)
        {
            LookupChildrenDB(d.childrenData, data.m_children);
            PruneByProofSets(data, d.childrenData);
            LookupChildren(depth + 1, d.virtualBounds,
                        d.childrenData, data.m_children);
            first = false;
        }

        if (m_useGuiFx && depth == 0)
            m_guiFx.SetChildrenOnce(data.m_children, d.childrenData);

        size_t maxChildIndex = ComputeMaxChildIndex(data.m_children,
						    d.childrenData);
	if (claimedWin)
	    if (!UpdateClaimedWinBounds(bounds, d.reverserIndex,
					data.m_children, d.childrenData))
	    {
	        LogWarning() << "Bad claim: "
			     << data.m_children.FirstMove(d.reverserIndex)
			     << " does not win after "
			     << m_history->LastMove()
			     << '\n';
		claimedWin = false;
		isReversible = false;
		data.ClaimWin(false);
	    }
	if (!claimedWin)
	{
	    if (isReversible)
	        UpdateReversibleBounds(bounds, d.reverserIndex,
				       data.m_children, d.childrenData,
				       maxChildIndex);
	    else
	        UpdateBounds(bounds, data.m_children,
			     d.childrenData, maxChildIndex);
	}
	if (data.m_bounds.IsSolved())
	    data.m_reversibleBounds = data.m_bounds;
	if (data.m_reversibleBounds.IsWinning())
	    data.m_bounds = data.m_reversibleBounds;
        UpdateSolvedProof(data, d.childrenData);

        size_t virtualMaxChildIndex = ComputeMaxChildIndex(data.m_children,
							   d.virtualBounds);
        if (claimedWin)
        {
            // Real and virtual bounds must use the same claimed child.
            if (!UpdateClaimedWinBounds(vBounds, d.reverserIndex,
                                       data.m_children, d.virtualBounds))
                // Ideally, this should never happen unless the real bounds
                // have this problem too.
                // In this case, we are escaping as the vBounds are too large,
                // so later we may assume that all went well.
                DfpnBounds::SetToLosing(vBounds);
        }
        else if (isReversible)
            reverserChosen = UpdateReversibleBounds(
                vBounds, d.reverserIndex, data.m_children, d.virtualBounds,
                virtualMaxChildIndex);
        else
            UpdateBounds(vBounds, data.m_children,
                         d.virtualBounds, virtualMaxChildIndex);

	if (midCalled || !maxBounds.GreaterThan(vBounds))
	    break;

        if (CheckAbort(false))
            break;

        if (m_useGuiFx && depth == 1)
            m_guiFx.UpdateBounds(m_history->LastMove(), bounds);

	DfpnBounds childMaxBounds;
	if (claimedWin)
	    SelectChildClaimedWin(d.bestIndex, childMaxBounds,
				  d.reverserIndex, maxBounds);
	else if (isReversible)
	    SelectChildReversible(d.bestIndex, childMaxBounds,
		        d.reverserIndex, reverserChosen, vBounds,
		        data.m_children, d.virtualBounds,
		        maxBounds, virtualMaxChildIndex);
	else
	    SelectChild(d.bestIndex, childMaxBounds, vBounds,
			data.m_children, d.virtualBounds,
			maxBounds, virtualMaxChildIndex);
	data.m_bestMove = data.m_children.FirstMove(d.bestIndex);
	
	data.m_children.PlayMove(d.bestIndex, *m_state);
        m_history->Push(data.m_bestMove, d.hash);
        work += TopMid(childMaxBounds, d.childrenData[d.bestIndex],
                       d.virtualBounds[d.bestIndex], &d, midCalled);
        m_history->Pop();
        data.m_children.UndoMove(d.bestIndex, *m_state);

        UpdateStatsOnWin(data.m_children, d.childrenData,
			 d.bestIndex, data.m_work + work);
    }

    UpdateSolvedBestMove(bounds, data, d.childrenData);

    data.m_work += work;
    if (bounds.IsSolved())
        NotifyListeners(*m_history, data);
    DBWrite(*m_state, data);
    if (midCalled)
        m_vtt.Remove(*m_thread_id, depth, d.hash, vBounds,
                     bounds.IsSolved(), m_thread_path_solved);
    if (m_useGuiFx && depth == 1)
        m_guiFx.UpdateBounds(m_history->LastMove(), bounds);
    return work;
}

void DfpnSolver::RunThread(int id, const DfpnBounds& maxBounds,
                           const HexState& state, HexBoard* board)
{
    m_state.reset(new HexState(state));
    m_workBoard.reset(board);
    if (m_workBoard->VCBuilderParameters().use_patterns)
        for (BWIterator c; c; ++c)
            m_workBoard->Cons(*c).SetPatternRoot(state.Position());
    PreparePatternProofIndex(state.Position());
    m_proofBoard.reset();
    m_history.reset(new DfpnHistory());
    m_thread_id.reset(new int(id));

    DfpnData data;
    DfpnBounds vBounds;

    bool wasWaiting = false;
    while (true)
    {
        TryDoBackups();

        boost::unique_lock<boost::mutex> lock(m_topmid_mutex);
	
        DBRead(*m_state, data);
        vBounds = data.m_bounds;
        m_vtt.Lookup(0, m_state->Hash(), vBounds);
        bool midCalled = false;
        TopMid(maxBounds, data, vBounds, nullptr, midCalled);
	if (m_aborted.load() || !maxBounds.GreaterThan(data.m_bounds))
	    break;
        if (!midCalled)
        {
            if (!wasWaiting)
                LogDfpnThread() << "waiting\n";
            wasWaiting = true;
            if (m_useGuiFx)
                m_guiFx.Write();
            // Search counters stop advancing when all workers wait.
            m_nothingToSearch_cond.timed_wait(lock, milliseconds(1000));
            if (CheckAbort(true))
                break;
        }
        else
        {
            m_nothingToSearch_cond.notify_all();
            wasWaiting = false;
        }
    }

    m_nothingToSearch_cond.notify_all();
}

// parentData can be DfpnData(), in which case no fillin optimisation
// (making it incrementally) is performed but all works anyway.
size_t DfpnSolver::CreateData(DfpnData& data, const DfpnData& parentData)
{
    bitset_t critical = m_state->Position().GetEmpty();
    if (!data.m_bounds.IsSolved()
        && LookupProofReuse(*m_state, data, critical, m_threadStatistics[*m_thread_id]))
        return 1;
    if (data.IsValid())
    {
        ApplyMoveOrder(data);
        ApplyStrategy(data);
        return 0;
    }

    if (LookupPatternProof(data, critical))
        return 1;

    if (critical.count() == 1
        && m_state->Position().GetEmpty().count() > 1)
    {
        // Every other move leaves an opponent strategy intact.
        DfpnData forced;
        forced.Validate();
        const HexPoint move = static_cast<HexPoint>(critical._Find_first());
        forced.m_children.SetChildren(std::vector<HexPoint>(1, move));
        forced.m_bestMove = move;
        data = forced;
        return 1;
    }

    HexColor colorToMove = m_state->ToPlay();
    
    StoneBoard position(m_state->Position());
    position.AddColor(BLACK, parentData.m_fillin[BLACK]);
    position.AddColor(WHITE, parentData.m_fillin[WHITE]);
    bool reusedVcs = false;
    data.m_reverser = m_workBoard->SetPositionAndComputeAll(
        position, colorToMove, m_history->LastMove(), parentData.IsValid(),
        m_incrementalVcs, &reusedVcs);
    ++m_threadStatistics[*m_thread_id].vcBuilds;
    m_threadStatistics[*m_thread_id].vcReuses += reusedVcs;
    const StoneBoard& brd = m_workBoard->GetPosition();

    data.Validate();

    // The loss test also computes the moves for expansion.
    bitset_t candidate, childrenBitset;
    const bool won = EndgameUtil::IsWonGame(*m_workBoard, colorToMove, candidate);
    if (won || EndgameUtil::IsLostGame(*m_workBoard, colorToMove, candidate,
                                       childrenBitset))
    {
        ++m_threadStatistics[*m_thread_id].terminal;
        if (won)
	    DfpnBounds::SetToWinning(data.m_bounds);
        else
	    DfpnBounds::SetToLosing(data.m_bounds);

        if (m_useGuiFx && m_history->Depth() == 1)
        {
            m_guiFx.UpdateBounds(m_history->LastMove(), data.m_bounds);
            m_guiFx.Write();
        }
	data.m_bestMove = INVALID_POINT;
	data.m_reversible = INVALID_POINT;
        data.m_work = 0;
	data.m_evaluationScore = 0.0;
        if (m_useProofSets)
        {
            const HexColor winner = won ? colorToMove : !colorToMove;
            data.m_proof = TerminalProof(winner, candidate);
            data.m_hasProof = true;
        }
        return 1;
    } 

    for (BWIterator c; c; ++c)
        data.m_fillin[*c] =
	  parentData.m_fillin[*c] |
	  m_workBoard->GetInferiorCells().Fillin(*c);

    if (critical != m_state->Position().GetEmpty())
    {
        // Every winning move, including any representative chosen by ICE,
        // must intersect each compatible opponent strategy.
        childrenBitset &= critical;
        if (childrenBitset.none())
        {
            DfpnBounds::SetToLosing(data.m_bounds);
            data.m_reversibleBounds = data.m_bounds;
            data.m_reversible = INVALID_POINT;
            data.m_reverser = INVALID_POINT;
            data.m_bestMove = INVALID_POINT;
            data.m_work = 0;
            data.m_evaluationScore = 0.0;
            data.m_proof = m_state->Position().GetEmpty()
                | m_state->Position().GetColor(!colorToMove);
            data.m_hasProof = true;
            ++m_threadStatistics[*m_thread_id].terminal;
            return 1;
        }
    }

    if (m_useProofSets)
    {
        bitset_t semi;
        if (m_workBoard->Cons(!colorToMove).SmallestSemiCarrier(semi))
            data.m_proof = semi | brd.GetColor(!colorToMove)
                | m_state->Position().GetColor(!colorToMove);
    }

    if (m_threads == 1)
        m_considerSetSize.Add(float(childrenBitset.count()));

    if (childrenBitset.count() == 1)
    {
        data.m_bestMove = static_cast<HexPoint>(childrenBitset._Find_first());
        data.m_children.SetChildren(std::vector<HexPoint>(1, data.m_bestMove));
        data.m_evaluationScore = 0.0;
        ApplyStrategy(data);
        return 1;
    }

    Resistance resist;
    resist.Evaluate(*m_workBoard);
    data.m_evaluationScore = (colorToMove == BLACK)
        ? resist.Score() : -resist.Score();
    if (m_threads == 1)
        m_allEvaluation.Add(data.m_evaluationScore);
    
    std::vector<std::pair<HexEval, HexPoint> > mvsc;
    for (BitsetIterator it(childrenBitset); it; ++it)
    {
        HexEval score = resist.Score(*it);
	mvsc.push_back(std::make_pair(-score, *it));
    }
    stable_sort(mvsc.begin(), mvsc.end());
    std::vector<HexPoint> sortedChildren;
    for (size_t i = 0; i < mvsc.size(); ++i)
        sortedChildren.push_back(mvsc[i].second);
    data.m_bestMove = sortedChildren[0];
    data.m_children.SetChildren(sortedChildren);
    ApplyMoveOrder(data);

    // If the reverser is not in the consider set, then in practice
    // it is better not to keep it, as it usually means that there
    // is an winning move that is easier to prove.
    if (data.m_reverser && childrenBitset.test(data.m_reverser))
        data.m_reversible = m_history->LastMove();
    else
        data.m_reversible = INVALID_POINT;

    ApplyStrategy(data);
    return 1;
}

void DfpnSolver::PreparePatternProofIndex(const StoneBoard& root)
{
    const VCBuilderParam& parameters = m_workBoard->VCBuilderParameters();
    if (!parameters.use_patterns || !parameters.use_local_patterns)
    {
        m_patternProofIndex.reset();
        return;
    }
    m_patternProofIndex.reset(new PatternProofIndex());
    for (BWIterator color; color; ++color)
    {
        const VCPatternSet& patterns = VCPattern::GetPatterns(
            root.Width(), root.Height(), *color);
        const bitset_t opponent = root.GetColor(!*color);
        for (std::size_t i = 0; i < patterns.size(); ++i)
            if (patterns[i].IsLocal()
                && ((patterns[i].MustHave() | patterns[i].NotOpponent()) & opponent).none()
                && !opponent.test(patterns[i].Endpoint(0))
                && !opponent.test(patterns[i].Endpoint(1)))
                m_patternProofIndex->colors[*color].push_back(i);
    }
}

bool DfpnSolver::LookupPatternProof(DfpnData& data, bitset_t& critical)
{
    const VCBuilderParam& parameters = m_workBoard->VCBuilderParameters();
    if (!parameters.use_patterns || !parameters.use_local_patterns)
        return false;
    const StoneBoard& actual = m_state->Position();
    for (BWIterator color; color; ++color)
    {
        const VCPatternSet& patterns = VCPattern::GetPatterns(
            actual.Width(), actual.Height(), *color);
        const VCPatternChecks& checks = VCPattern::GetChecks(
            actual.Width(), actual.Height(), *color);
        const bitset_t own = actual.GetColor(*color);
        const bitset_t opponent = actual.GetColor(!*color);
        for (std::size_t i : m_patternProofIndex->colors[*color])
        {
            const VCPatternCheck& check = checks[i];
            if (!check.local || !own.test(check.first) || !own.test(check.second)
                || (!parameters.use_non_edge_patterns
                    && !HexPointUtil::isEdge(check.first)
                    && !HexPointUtil::isEdge(check.second))
                || (check.anchor != INVALID_POINT && !own.test(check.anchor)
                    && (!parameters.use_pattern_semis
                        || (check.second_anchor != INVALID_POINT
                            && !own.test(check.second_anchor)))))
                continue;
            const VCPattern& pattern = patterns[i];
            if (pattern.Name() == parameters.disabled_pattern
                || (pattern.NotOpponent() & opponent).any())
                continue;
            const bitset_t missing = pattern.MustHave() - own;
            HexPoint opening = INVALID_POINT;
            bitset_t support;
            if (missing.none())
            {
                if (!ProofUtil::PatternConnectionProof(actual, *color, pattern, support))
                    continue;
            }
            else
            {
                if (!parameters.use_pattern_semis || missing.count() != 1
                    || (missing - actual.GetEmpty()).any())
                    continue;
                opening = static_cast<HexPoint>(missing._Find_first());
                StoneBoard completed(actual);
                completed.AddColor(*color, missing);
                if (!ProofUtil::PatternConnectionProof(completed, *color, pattern, support))
                    continue;
                if (*color != m_state->ToPlay())
                {
                    const bitset_t previous = critical;
                    critical &= support;
                    if (critical != previous && m_useProofSets
                        && m_proofReuseCapacity && m_cachePatternSemis)
                    {
                        // Covers attacks omitted during expansion.
                        DfpnData openingProof;
                        openingProof.Validate();
                        DfpnBounds::SetToWinning(openingProof.m_bounds);
                        openingProof.m_hasProof = true;
                        openingProof.m_proof = support;
                        openingProof.m_bestMove = opening;
                        StoreProofReuse(HexState(actual, *color), openingProof);
                    }
                    continue;
                }
            }
            DfpnData solved;
            solved.Validate();
            if (*color == m_state->ToPlay())
                DfpnBounds::SetToWinning(solved.m_bounds);
            else
                DfpnBounds::SetToLosing(solved.m_bounds);
            solved.m_reversibleBounds = solved.m_bounds;
            solved.m_bestMove = opening;
            solved.m_proof = support;
            solved.m_hasProof = m_useProofSets;
            data = solved;
            ++m_threadStatistics[*m_thread_id].terminal;
            return true;
        }
    }
    if (critical.none() && actual.GetEmpty().any())
    {
        // Every legal move leaves at least one certified opening intact.
        DfpnData solved;
        solved.Validate();
        DfpnBounds::SetToLosing(solved.m_bounds);
        solved.m_reversibleBounds = solved.m_bounds;
        solved.m_proof = actual.GetEmpty() | actual.GetColor(!m_state->ToPlay());
        solved.m_hasProof = m_useProofSets;
        data = solved;
        ++m_threadStatistics[*m_thread_id].terminal;
        return true;
    }
    return false;
}

bitset_t DfpnSolver::TerminalProof(HexColor winner, bitset_t candidate)
{
    const StoneBoard& actual = m_state->Position();
    const bitset_t maximum = actual.GetEmpty() | actual.GetColor(winner);
    if (m_workBoard->GetGroups().GetWinner() != winner
        && !m_workBoard->Cons(winner).FullExists()
        && !(winner == m_state->ToPlay()
             && m_workBoard->Cons(winner).SemiExists()))
        return maximum;
    candidate |= actual.GetColor(winner);
    if ((candidate & actual.GetColor(!winner)).any())
        return maximum;
    const bitset_t outside = actual.GetEmpty() - candidate;
    if (outside.none())
        return maximum;

    // Inferred winner stones need a proof on the restricted board.
    if ((m_workBoard->GetPosition().GetColor(winner)
         - actual.GetColor(winner)).none())
        return candidate;

    return ProveConnectionSupport(winner, m_state->ToPlay(), candidate)
        ? candidate : maximum;
}

bool DfpnSolver::ProveConnectionSupport(
    HexColor winner, HexColor toPlay, const bitset_t& candidate)
{
    const StoneBoard& actual = m_state->Position();
    if ((candidate & actual.GetColor(!winner)).any())
        return false;
    const bitset_t outside = actual.GetEmpty() - candidate;

    if (!m_proofBoard.get())
        m_proofBoard.reset(new HexBoard(actual.Width(), actual.Height(),
            m_workBoard->ICE(), m_workBoard->VCBuilderParameters()));
    HexBoard& brd = *m_proofBoard;
    brd.GetPosition().SetPosition(actual);
    brd.GetPosition().AddColor(!winner, outside);
    brd.ComputeAll(toPlay);
    ++m_threadStatistics[*m_thread_id].proofChecks;

    // An empty consider set alone cannot certify a connection on this board.
    return brd.GetGroups().GetWinner() == winner
        || brd.Cons(winner).FullExists()
        || (winner == toPlay && brd.Cons(winner).SemiExists());
}

void DfpnSolver::ClearProofReuse()
{
    boost::lock_guard<boost::mutex> lock(m_proofReuseMutex);
    m_proofReuse.clear();
    m_proofReuse.reserve(m_proofReuseCapacity);
    m_proofReuseNext = 0;
    m_proofReuseWidth = 0;
    m_proofReuseHeight = 0;
}

void DfpnSolver::PrepareProofReuse(const StoneBoard& board)
{
    boost::lock_guard<boost::mutex> lock(m_proofReuseMutex);
    if (m_proofReuseWidth == board.Width()
        && m_proofReuseHeight == board.Height())
        return;
    m_proofReuse.clear();
    m_proofReuse.reserve(m_proofReuseCapacity);
    m_proofReuseNext = 0;
    m_proofReuseWidth = board.Width();
    m_proofReuseHeight = board.Height();
}

DfpnSolver::ProofReuseEntry::Match DfpnSolver::ProofReuseEntry::Applies(
    const StoneBoard& board, HexPoint& opening) const
{
    opening = INVALID_POINT;
    const bitset_t missing = required - board.GetColor(winner);
    const bitset_t blocked = support & board.GetColor(!winner);
    if (missing.any())
    {
        if (needsMove || blocked.any() || missing.count() != 1)
            return NONE;
        opening = static_cast<HexPoint>(missing._Find_first());
        return FIRST;
    }
    // A second-player strategy allows one hostile opening.
    if (blocked.any())
        return !needsMove && blocked.count() == 1 ? FIRST : NONE;
    return needsMove ? FIRST : SECOND;
}

bool DfpnSolver::LookupProofReuse(const HexState& state, DfpnData& data,
                                 bitset_t& critical, DfpnThreadStatistics& stats)
{
    if (!m_useProofSets || m_proofReuseCapacity == 0)
        return false;
    const StoneBoard& actual = state.Position();
    boost::lock_guard<boost::mutex> lock(m_proofReuseMutex);
    bitset_t alternatives;
    for (const ProofReuseEntry& entry : m_proofReuse)
    {
        HexPoint opening;
        const ProofReuseEntry::Match match = entry.Applies(actual, opening);
        if (match == ProofReuseEntry::NONE)
            continue;
        const bitset_t* support = &entry.support;
        if (match == ProofReuseEntry::FIRST && state.ToPlay() != entry.winner)
        {
            // If no attack hits every strategy, their union wins moving second.
            critical &= entry.support;
            alternatives |= entry.support;
            if (critical.any())
                continue;
            support = &alternatives;
        }

        DfpnData solved;
        solved.Validate();
        if (entry.winner == state.ToPlay())
            DfpnBounds::SetToWinning(solved.m_bounds);
        else
            DfpnBounds::SetToLosing(solved.m_bounds);
        solved.m_reversibleBounds = solved.m_bounds;
        solved.m_reversible = INVALID_POINT;
        solved.m_reverser = INVALID_POINT;
        solved.m_bestMove = INVALID_POINT;
        if (entry.winner == state.ToPlay())
        {
            solved.m_bestMove = opening;
            if (match == ProofReuseEntry::SECOND)
            {
                const bitset_t openings = entry.support & actual.GetEmpty();
                if (openings.any())
                    solved.m_bestMove = static_cast<HexPoint>(openings._Find_first());
            }
        }
        solved.m_evaluationScore = 0.0;
        solved.m_proof = (*support & actual.GetEmpty()) | actual.GetColor(entry.winner);
        solved.m_hasProof = true;
        data = solved;
        ++stats.proofHits;
        ++stats.terminal;
        return true;
    }
    return false;
}

void DfpnSolver::StoreProofReuse(const HexState& state, const DfpnData& data)
{
    if (!m_useProofSets || m_proofReuseCapacity == 0
        || !data.m_bounds.IsSolved() || !data.m_hasProof)
        return;
    ProofReuseEntry candidate;
    candidate.winner = data.m_bounds.IsWinning()
        ? state.ToPlay() : !state.ToPlay();
    const bitset_t carrier = data.m_proof & state.Position().GetEmpty();
    candidate.required = ProofUtil::ConnectionAnchors(
        state.Position(), candidate.winner, carrier);
    candidate.support = carrier | candidate.required;
    candidate.needsMove = state.ToPlay() == candidate.winner;
    if (candidate.needsMove && data.m_bestMove != INVALID_POINT
        && carrier.test(data.m_bestMove))
    {
        // An owned opening frees a move for a missing anchor.
        candidate.required.set(data.m_bestMove);
        candidate.needsMove = false;
    }

    boost::lock_guard<boost::mutex> lock(m_proofReuseMutex);
    for (const ProofReuseEntry& entry : m_proofReuse)
        if (entry.winner == candidate.winner
            && (!entry.needsMove || candidate.needsMove)
            && (entry.required - candidate.required).none()
            && (entry.support - candidate.support).none())
            return;
    if (m_proofReuse.size() < m_proofReuseCapacity)
        m_proofReuse.push_back(candidate);
    else
    {
        m_proofReuse[m_proofReuseNext] = candidate;
        m_proofReuseNext = (m_proofReuseNext + 1) % m_proofReuseCapacity;
    }
}

void DfpnSolver::PruneByProofSets(DfpnData& data,
                                 std::vector<DfpnData>& childrenData)
{
    if (!m_useProofSets)
        return;
    for (std::size_t i = 0; i < childrenData.size(); ++i)
    {
        if (!childrenData[i].m_bounds.IsWinning()
            || !childrenData[i].m_hasProof)
            continue;
        const bitset_t proof = childrenData[i].m_proof;
        for (std::size_t j = 0; j < childrenData.size(); ++j)
        {
            HexPoint move = data.m_children.FirstMove(j);
            if (childrenData[j].m_bounds.IsSolved() || proof.test(move))
                continue;

            DfpnData solved;
            solved.Validate();
            DfpnBounds::SetToWinning(solved.m_bounds);
            solved.m_reversibleBounds = solved.m_bounds;
            solved.m_reversible = INVALID_POINT;
            solved.m_reverser = INVALID_POINT;
            // Keep the opening paired with the support that proves it.
            solved.m_bestMove = childrenData[i].m_bestMove;
            solved.m_evaluationScore = 0.0;
            solved.m_proof = proof;
            solved.m_hasProof = true;
            data.m_children.PlayMove(j, *m_state);
            TTWrite(*m_state, solved);
            data.m_children.UndoMove(j, *m_state);
            childrenData[j] = solved;
            ++m_threadStatistics[*m_thread_id].proofPruned;
        }
    }
}

void DfpnSolver::UpdateSolvedProof(
    DfpnData& data, const std::vector<DfpnData>& childrenData)
{
    if (!m_useProofSets || !data.m_bounds.IsSolved() || data.m_hasProof)
        return;
    const StoneBoard& actual = m_state->Position();
    HexColor winner = data.m_bounds.IsWinning()
        ? m_state->ToPlay() : !m_state->ToPlay();
    const bitset_t semiCandidate = data.m_proof;
    data.m_proof = actual.GetEmpty() | actual.GetColor(winner);
    data.m_hasProof = true;
    if (data.m_bounds.IsWinning())
    {
        data.m_bestMove = INVALID_POINT;
        std::size_t selected = childrenData.size();
        for (std::size_t i = 0; i < childrenData.size(); ++i)
            if (childrenData[i].m_bounds.IsLosing()
                && childrenData[i].m_hasProof
                && (selected == childrenData.size()
                    || childrenData[i].m_work < childrenData[selected].m_work))
                selected = i;
        if (selected != childrenData.size())
        {
            data.m_bestMove = data.m_children.FirstMove(selected);
            data.m_proof = childrenData[selected].m_proof;
            data.m_proof.set(data.m_bestMove);
            data.m_proof |= actual.GetColor(winner);
        }
        else
        {
            std::size_t minWork = DfpnBounds::INFTY;
            for (std::size_t i = 0; i < childrenData.size(); ++i)
                if (data.m_children.GetBounds(i, childrenData).IsLosing()
                    && childrenData[i].m_work < minWork)
                {
                    minWork = childrenData[i].m_work;
                    data.m_bestMove = data.m_children.FirstMove(i);
                }
        }
        return;
    }

    // Each legal attack must miss some child support, including attacks
    // pruned by ICE, symmetry or mustplay. Otherwise keep the full board.
    std::vector<bitset_t> supports;
    supports.reserve(childrenData.size());
    for (std::size_t i = 0; i < childrenData.size(); ++i)
        if (childrenData[i].m_bounds.IsWinning()
            && childrenData[i].m_hasProof)
            supports.push_back(childrenData[i].m_proof);
    if (m_proofReuseCapacity)
    {
        // Cached openings can cover attacks omitted by the critical-move filter.
        boost::lock_guard<boost::mutex> lock(m_proofReuseMutex);
        HexPoint opening;
        for (const ProofReuseEntry& entry : m_proofReuse)
            if (entry.winner == winner
                && entry.Applies(actual, opening) != ProofReuseEntry::NONE)
                supports.push_back(entry.support & actual.GetEmpty());
    }
    bitset_t combined;
    bitset_t remaining = ProofUtil::SelectProofCover(
        actual.GetEmpty(), supports, combined);
    combined |= actual.GetColor(winner);
    if (remaining.any() && semiCandidate.any()
        && (remaining & semiCandidate).none()
        && ProveConnectionSupport(winner, winner, semiCandidate))
    {
        // Recheck the candidate only if it covers every remaining attack.
        remaining &= semiCandidate;
        combined |= semiCandidate;
    }
    if (remaining.none())
        data.m_proof = combined;
}

void DfpnSolver::ApplyMoveOrder(DfpnData& data)
{
    if (data.m_bounds.IsSolved())
        return;
    std::map<SgHashCode, PointSequence>::const_iterator found =
        m_moveOrder.find(m_state->Hash());
    if (found == m_moveOrder.end() || data.m_children.Size() == 0)
        return;
    std::vector<HexPoint> ordered;
    bitset_t added;
    for (PointSequence::const_iterator it = found->second.begin();
         it != found->second.end(); ++it)
        if (data.m_children.Exists(*it) && !added.test(*it))
        {
            ordered.push_back(*it);
            added.set(*it);
        }
    for (std::size_t i = 0; i < data.m_children.Size(); ++i)
    {
        HexPoint move = data.m_children.FirstMove(i);
        if (!added.test(move))
            ordered.push_back(move);
    }
    bool changed = ordered.size() != data.m_children.Size();
    for (std::size_t i = 0; !changed && i < ordered.size(); ++i)
        changed = ordered[i] != data.m_children.FirstMove(i);
    if (changed)
    {
        data.m_children.SetChildren(ordered);
        data.m_bestMove = ordered[0];
    }
}

void DfpnSolver::ApplyStrategy(DfpnData& data)
{
    if (data.m_bounds.IsSolved() || m_strategies.empty())
        return;
    const auto found = m_strategies.find(m_state->Hash());
    if (found == m_strategies.end())
        return;

    HexPoint choice = INVALID_POINT;
    DfpnBoundType effort = DfpnBounds::INFTY;
    for (HexPoint move : found->second)
    {
        if (!data.m_children.Exists(move))
            continue;
        HexState child(*m_state);
        child.PlayMove(move);
        DfpnData childData;
        TTRead(child, childData);
        const DfpnBounds bounds = childData.GetBounds(move);
        if (!bounds.IsWinning() && bounds.delta < effort)
        {
            choice = move;
            effort = bounds.delta;
        }
    }
    if (choice == INVALID_POINT)
    {
        if (data.ClaimedWin())
            data.ClaimWin(false);
        return;
    }
    if (!data.ClaimedWin() || data.m_reverser != choice)
    {
        data.ClaimWin(true);
        data.m_reverser = choice;
        data.m_reversibleBounds = DfpnBounds();
    }
}

void DfpnSolver::UpdateStatsOnWin(const DfpnChildren& children,
				  const std::vector<DfpnData>& childrenData,
                                  size_t bestIndex, size_t work)
{
    if (!children.GetBounds(bestIndex,childrenData).IsLosing())
        return;
    if (m_threads == 1)
    {
        m_moveOrderingIndex.Add(float(bestIndex));
        m_moveOrderingPercent.Add(float(bestIndex)
                                  / (float)childrenData.size());
    }
    // A transposed child can have more work than its parent.
    if (work > childrenData[bestIndex].m_work)
        m_threadStatistics[*m_thread_id].wastedWork +=
            work - childrenData[bestIndex].m_work;
}

void DfpnSolver::UpdateSolvedBestMove(const DfpnBounds& bounds,
				      DfpnData& data,
                                      const std::vector<DfpnData>& childrenData)
{
    if (!bounds.IsSolved())
        return;
    // Find the most delaying move for losing states, and the smallest
    // winning move for winning states.
    if (m_threads == 1)
        m_allSolvedEvaluation.Add(data.m_evaluationScore);
    if (bounds.IsLosing())
    {
        if (m_threads == 1)
            m_losingEvaluation.Add(data.m_evaluationScore);
        std::size_t maxWork = 0;
        for (std::size_t i = 0; i < data.m_children.Size(); ++i)
        {
            if (childrenData[i].m_work > maxWork)
            {
                maxWork = childrenData[i].m_work;
                data.m_bestMove = data.m_children.FirstMove(i);
            }
        }
    }
    else
    {
        if (m_threads == 1)
            m_winningEvaluation.Add(data.m_evaluationScore);
        // Switching to a cheaper sibling could invalidate the selected support.
        if (data.m_hasProof && data.m_bestMove != INVALID_POINT)
            return;
        std::size_t minWork = DfpnBounds::INFTY;
        for (std::size_t i = 0; i < data.m_children.Size(); ++i)
        {
	    if (data.m_children.GetBounds(i,childrenData).IsLosing()
                && childrenData[i].m_work < minWork)
            {
                minWork = childrenData[i].m_work;
                data.m_bestMove = data.m_children.FirstMove(i);
            }
        }
    }
}

size_t DfpnSolver::ProbeStrategy(DfpnData& data, size_t budget)
{
    const SgHashCode parent = m_state->Hash();
    const auto found = m_strategies.find(parent);
    if (found == m_strategies.end() || found->second.size() != 1)
        return 0;
    const HexPoint move = found->second.front();
    if (!m_state->Position().Const().IsCell(move)
        || !m_state->Position().IsEmpty(move))
        return 0;

    // A skipped expansion cannot pass the grandparent's fill to this child.
    m_state->PlayMove(move);
    m_history->Push(move, parent);
    size_t work = 0;
    DfpnData child;
    TTRead(*m_state, child);
    if (!child.IsValid())
    {
        const DfpnBounds limit(DfpnBounds::MAX_WORK, DfpnBounds::MAX_WORK);
        work = MID(limit, budget, child);
    }
    m_history->Pop();
    m_state->UndoMove(move);

    // Only an unconditional child loss proves the parent.
    if (child.m_bounds.IsLosing())
    {
        data = WinningParent(*m_state, move, child, m_useProofSets);
        ++work;
        ++m_threadStatistics[*m_thread_id].midCalls;
    }
    return work;
}

size_t DfpnSolver::MID(const DfpnBounds& maxBounds,
                       const size_t workBound, DfpnData& data)
{
  return MID(maxBounds, workBound, data, DfpnData());
}

size_t DfpnSolver::MID(const DfpnBounds& maxBounds,
                       const size_t workBound, DfpnData& data,
		       const DfpnData& parentData)
{
    maxBounds.CheckConsistency();
    BenzeneAssert(maxBounds.phi > 1);
    BenzeneAssert(maxBounds.delta > 1);
    
    int depth = m_history->Depth();
    size_t work = 0;
    if (m_strategyProbe && !data.IsValid() && workBound > 1
        && !m_strategies.empty())
        work = ProbeStrategy(data, std::min(workBound - 1, m_strategyProbe));
    if (!data.m_bounds.IsSolved())
        work += CreateData(data, parentData);
    data.m_work += work;

    bool claimedWin = data.ClaimedWin();
    bool isReversible = data.IsReversible(m_history->LastMove());
    if (!isReversible && !data.m_reversibleBounds.IsLosing())
        // This needs more experimenting, maybe to remove ?
        // The idea is that if we come from another parent move, then
        // we better investigate children that will be useful for both
        // parents and thus forget that one move was reversible.
        data.m_reversible = INVALID_POINT;
    
    DfpnBounds& bounds =
      (isReversible ? data.m_reversibleBounds : data.m_bounds);
    
    if (!maxBounds.GreaterThan(bounds))
    {
        if (work)
        {
            if (bounds.IsSolved())
                NotifyListeners(*m_history, data);
            TTWrite(*m_state, data);
        }
        return work;
    }

    m_threadStatistics[*m_thread_id].midCalls.fetch_add(
        1, std::memory_order_relaxed);

    std::vector<DfpnData> childrenData(data.m_children.Size());
    LookupChildrenTT(childrenData, data.m_children);
    PruneByProofSets(data, childrenData);

    size_t bestIndex = data.m_children.MoveIndex(data.m_bestMove);
    size_t reverserIndex = data.m_children.MoveIndex(data.m_reverser);
    bool reverserChosen=false;
    
    SgHashCode currentHash = m_state->Hash();
    do
    {
        // Index used for progressive widening
        size_t maxChildIndex = ComputeMaxChildIndex(data.m_children,
						    childrenData);
      
        if (m_useGuiFx && depth == 0)
            m_guiFx.SetChildren(data.m_children, childrenData);

	if (claimedWin)
	    if (!UpdateClaimedWinBounds(bounds, reverserIndex,
					data.m_children, childrenData))
	    {
	        LogWarning() << "Bad claim: "
			     << data.m_children.FirstMove(reverserIndex)
			     << " does not win after "
			     << m_history->LastMove()
			     << '\n';
		claimedWin = false;
		isReversible = false;
		data.ClaimWin(false);
	    }
	if (!claimedWin)
	{
	    if (isReversible)
	        reverserChosen =
		  UpdateReversibleBounds(bounds, reverserIndex,
					 data.m_children, childrenData,
					 maxChildIndex);
	    else
	        UpdateBounds(bounds, data.m_children,
			     childrenData, maxChildIndex);
	}
	if (data.m_bounds.IsSolved())
	    data.m_reversibleBounds = data.m_bounds;
	if (data.m_reversibleBounds.IsWinning())
	    data.m_bounds = data.m_reversibleBounds;
        UpdateSolvedProof(data, childrenData);
	
        if (bounds.IsSolved())
            NotifyListeners(*m_history, data);
        TTWrite(*m_state, data);

        if (m_useGuiFx && depth == 1)
        {
            m_guiFx.UpdateBounds(m_history->LastMove(), bounds);
            m_guiFx.Write();
        }
	
        if (!maxBounds.GreaterThan(bounds))
	    break;
        if (work >= workBound)
            break;
	
        // Select most proving child
        DfpnBounds childMaxBounds;
	if (claimedWin)
	    SelectChildClaimedWin(bestIndex, childMaxBounds,
				  reverserIndex, maxBounds);
	else if (isReversible)	
	    SelectChildReversible(bestIndex, childMaxBounds,
			reverserIndex, reverserChosen, bounds,
		        data.m_children, childrenData,
		        maxBounds, maxChildIndex);
	else
	    SelectChild(bestIndex, childMaxBounds, bounds,
			data.m_children, childrenData,
			maxBounds, maxChildIndex);
	data.m_bestMove = data.m_children.FirstMove(bestIndex);
	
	if (m_useGuiFx && depth == 0)
	    m_guiFx.SetPV(data.m_bestMove, childrenData[bestIndex]
			            .GetBounds(INVALID_POINT));
        data.m_children.PlayMove(bestIndex, *m_state);
        m_history->Push(data.m_bestMove, currentHash);
	size_t childWork = MID(childMaxBounds, workBound - work,
                               childrenData[bestIndex], data);
        work += childWork;
        data.m_work += childWork;
        m_history->Pop();
        data.m_children.UndoMove(bestIndex, *m_state);
        PruneByProofSets(data, childrenData);

        if (m_useGuiFx && depth == 0)
            m_guiFx.SetPV();

        UpdateStatsOnWin(data.m_children, childrenData,
			 bestIndex, data.m_work + work);
	
    } while (!m_thread_path_solved[*m_thread_id].value.load()
             && !CheckAbort(false));

    if (m_useGuiFx && depth == 0)
        m_guiFx.WriteForced();

    return work;
}

template <class T>
size_t DfpnSolver::ComputeMaxChildIndex(const DfpnChildren& children,
					const std::vector<T>&
                                        childrenBounds) const
{
    BenzeneAssert(!childrenBounds.empty());

    int numNonLosingChildren = 0;
    for (size_t i = 0; i < childrenBounds.size(); ++i)
        if (!children.GetBounds(i,childrenBounds).IsWinning())
	    ++numNonLosingChildren;
    if (numNonLosingChildren < 2)
        return childrenBounds.size();

    // this needs experimenting!
    int childrenToLookAt = WideningBase() 
        + int(ceil(float(numNonLosingChildren) * WideningFactor()));
    // Must examine at least two children when have two or more live,
    // since otherwise delta2 will be set to infinity in SelectChild.
    BenzeneAssert(childrenToLookAt >= 1);

    int numNonLosingSeen = 0;
    for (size_t i = 0; i < childrenBounds.size(); ++i)
    {
        if (!children.GetBounds(i,childrenBounds).IsWinning())
            if (++numNonLosingSeen == childrenToLookAt)
                return i + 1;
    }
    return childrenBounds.size();
}

void DfpnSolver::NotifyListeners(const DfpnHistory& history,
                                 const DfpnData& data)
{
    boost::lock_guard<boost::mutex> lock(m_listeners_mutex);
    for (std::size_t i = 0; i < m_listener.size(); ++i)
        m_listener[i]->StateSolved(history, data);
}

inline DfpnBoundType DfpnSolver::GetDeltaBound(DfpnBoundType delta) const
{
    return std::max(delta + 1, DfpnBoundType(delta * (1.0 + m_epsilon)));
}

template <class T>
void DfpnSolver::SelectChild(size_t& bestIndex, DfpnBounds& childMaxBounds,
                             const DfpnBounds& currentBounds,
			     const DfpnChildren& children,
                             const std::vector<T>& childrenBounds,
                             const DfpnBounds& maxBounds,
                             size_t maxChildIndex,
			     DfpnBoundType limitOnDelta)
{	
    DfpnBoundType delta2 = DfpnBounds::INFTY;
    DfpnBoundType delta1 = DfpnBounds::INFTY;

    BenzeneAssert(1 <= maxChildIndex && maxChildIndex <= childrenBounds.size());
    size_t cand = bestIndex;
    for (size_t i = 0; i < maxChildIndex; ++i)
    {
        const DfpnBounds child = children.GetBounds(i,childrenBounds);

        // Store the child with smallest delta and record 2nd smallest delta
        if (child.delta < delta1)
        {
            delta2 = delta1;
            delta1 = child.delta;
            cand = i;
        }
        else if (child.delta < delta2)
            delta2 = child.delta;

        // Winning move found
        if (child.IsLosing())
            break;
    }
    BenzeneAssert(delta1 < DfpnBounds::INFTY);

    childMaxBounds.delta = std::min(maxBounds.phi, GetDeltaBound(delta1));
    if (cand == bestIndex
	|| bestIndex >= maxChildIndex
	|| children.GetBounds(bestIndex,childrenBounds).delta
	   >= childMaxBounds.delta)
    {
	bestIndex = cand;
        childMaxBounds.delta = std::min(maxBounds.phi, GetDeltaBound(delta2));
    }
    childMaxBounds.delta = std::min(childMaxBounds.delta, limitOnDelta);

    // Compute maximum bound for child
    const DfpnBounds childBounds(children.GetBounds(bestIndex,childrenBounds));
    childMaxBounds.phi = maxBounds.delta - (currentBounds.delta-childBounds.phi);
    if (currentBounds.delta < childBounds.phi)
      throw 42;
    BenzeneAssert(childMaxBounds.GreaterThan(childBounds));
    if (delta2 != DfpnBounds::INFTY && m_threads == 1)
        m_deltaIncrease.Add(float(childMaxBounds.delta-childBounds.delta));
}

template <class T>
void DfpnSolver::SelectChildReversible(size_t& bestIndex,
			     DfpnBounds& childMaxBounds,
			     size_t reverserIndex,
			     bool reverserChosen,
			     const DfpnBounds& currentBounds,
			     const DfpnChildren& children,
                             const std::vector<T>& childrenBounds,
                             const DfpnBounds& maxBounds,
                             size_t maxChildIndex)
{
    if (reverserChosen)
    {
        DfpnBoundType delta1 = DfpnBounds::INFTY;
        for (size_t i = 0; i < maxChildIndex; ++i)
	{
	    if (i==reverserIndex)
	        continue;
	    const DfpnBounds child = children.GetBounds(i,childrenBounds);
	    if (child.delta < delta1)
		delta1 = child.delta;
	}
        childMaxBounds.delta = maxBounds.phi;
	childMaxBounds.phi = std::min(maxBounds.delta,GetDeltaBound(delta1));
	BenzeneAssert(childMaxBounds.phi
		      > children.GetBounds(reverserIndex,childrenBounds).phi);
	bestIndex = reverserIndex;
	return;
    }

    const DfpnBounds reverserBounds
      (children.GetBounds(reverserIndex, childrenBounds));
    DfpnBoundType limitOnDelta = GetDeltaBound(reverserBounds.phi);
    SelectChild(bestIndex, childMaxBounds, currentBounds,
		children, childrenBounds, maxBounds, maxChildIndex,
	        limitOnDelta);
}

void DfpnSolver::SelectChildClaimedWin(size_t& bestIndex,
			     DfpnBounds& childMaxBounds,
			     size_t reverserIndex,
                             const DfpnBounds& maxBounds)
{
    childMaxBounds.delta = maxBounds.phi;
    childMaxBounds.phi = maxBounds.delta;
    bestIndex = reverserIndex;
}

template <class T>
void DfpnSolver::UpdateBounds(DfpnBounds& bounds,
			      const DfpnChildren& children,
                              const std::vector<T>& childrenBounds,
                              size_t maxChildIndex) const
{
    DfpnBounds boundsAll(DfpnBounds::INFTY, 0);
    BenzeneAssert(1 <= maxChildIndex && maxChildIndex <= childrenBounds.size());
    for (std::size_t i = 0; i < childrenBounds.size(); ++i)
    {
        const DfpnBounds childBounds = children.GetBounds(i,childrenBounds);
        // Abort on losing child (a winning move)
        if (childBounds.IsLosing())
        {
            DfpnBounds::SetToWinning(bounds);
            return;
        }
        if (i < maxChildIndex)
            boundsAll.phi = std::min(boundsAll.phi, childBounds.delta);
        BenzeneAssert(childBounds.phi != DfpnBounds::INFTY);
        boundsAll.delta += childBounds.phi;
    }
    if (boundsAll.phi == DfpnBounds::INFTY)
        boundsAll.delta = 0;
    bounds = boundsAll;
}

// We use the reverser instead of the usual most-proving when it is
// easier to disprove using the reverser than to prove using the
// most-proving.
template <class T>
bool DfpnSolver::UpdateReversibleBounds(DfpnBounds& bounds,
			      size_t reverserIndex,
			      const DfpnChildren& children,
                              const std::vector<T>& childrenBounds,
                              size_t maxChildIndex) const
{
    UpdateBounds(bounds, children, childrenBounds, maxChildIndex);
    DfpnBounds reverserBounds =
      children.GetBounds(reverserIndex,childrenBounds);
    reverserBounds.Swap();
    if (reverserBounds.delta <= bounds.phi)
    // In case of tie, we reverse.
    {
	bounds = reverserBounds;
	return true;
    }
    return false;
}

template <class T>
bool DfpnSolver::UpdateClaimedWinBounds(DfpnBounds& bounds,
			      size_t reverserIndex,
			      const DfpnChildren& children,
                              const std::vector<T>& childrenBounds) const
{
    DfpnBounds reverserBounds =
      children.GetBounds(reverserIndex,childrenBounds);
    if (reverserBounds.IsWinning())
    // This is a problem, as the child was claimed losing, so
    // we forget our claim.
        return false;
    reverserBounds.Swap();
    bounds = reverserBounds;
    return true;
}

void DfpnSolver::LookupDataTT(DfpnData& data, const DfpnChildren& children, 
			      std::size_t childIndex, HexState& state)
{
    children.PlayMove(childIndex, state);
    TTReadNoLock(state, data);
    children.UndoMove(childIndex, state);
}

bool DfpnSolver::LookupDataDB(DfpnData& data, const DfpnChildren& children,
                              std::size_t childIndex, HexState& state)
{
    children.PlayMove(childIndex, state);
    bool res = DBRead(state, data);
    children.UndoMove(childIndex, state);
    return res;
}

void DfpnSolver::LookupChildrenTT(std::vector<DfpnData>& childrenData,
                                const DfpnChildren& children)
{
    boost::shared_lock<boost::shared_mutex> lock(m_tt_mutex);
    for (size_t i = 0; i < children.Size(); ++i)
        LookupDataTT(childrenData[i], children, i, *m_state);
}

void DfpnSolver::LookupChildrenDB(std::vector<DfpnData>& childrenData,
                                  const DfpnChildren& children)
{
    std::vector<bool> dbRead(children.Size());
    bool allRead = true;
    for (size_t i = 0; i < children.Size(); ++i)
    {
        dbRead[i] = LookupDataDB(childrenData[i], children, i, *m_state);
        allRead &= dbRead[i];
    }
    if (allRead)
        return;
    boost::shared_lock<boost::shared_mutex> lock(m_tt_mutex);
    for (size_t i = 0; i < children.Size(); ++i)
        if (!dbRead[i])
            LookupDataTT(childrenData[i], children, i, *m_state);
}

void DfpnSolver::LookupChildren(size_t depth,
                                std::vector<DfpnBounds>& virtualBounds,
                                const std::vector<DfpnData>& childrenData,
                                const DfpnChildren& children)
{
    for (size_t i = 0; i < children.Size(); ++i)
    {
        virtualBounds[i] = children.GetBounds(i,childrenData);
        if (virtualBounds[i].IsSolved())
            continue;
        children.PlayMove(i, *m_state);
        m_vtt.Lookup(depth, m_state->Hash(), virtualBounds[i]);
        children.UndoMove(i, *m_state);
    }
}

bool DfpnSolver::TTReadNoLock(const HexState& state, DfpnData& data)
{
    return m_positions->GetHT(state, data);
}

void DfpnSolver::TTWrite(const HexState& state, DfpnData& data)
{
    data.m_bounds.CheckConsistency();
    data.m_reversibleBounds.CheckConsistency();
    {
        boost::upgrade_lock<boost::shared_mutex> lock(m_tt_mutex);
        DfpnData prev;
        bool hit = m_positions->GetHT(state, prev);
        if (hit && prev.m_bounds.IsSolved())
            data = prev;
        else
        {
            boost::upgrade_to_unique_lock<boost::shared_mutex> unique_lock(lock);
            m_positions->PutHT(state, data);
        }
    }
    // Full supports rarely help elsewhere, except at restricted roots
    // where even the full board can exclude an independent region.
    if (data.m_hasProof && (state.Position().GetEmpty() - data.m_proof).any())
        StoreProofReuse(state, data);
}

bool DfpnSolver::TTRead(const HexState& state, DfpnData& data)
{
    boost::shared_lock<boost::shared_mutex> lock(m_tt_mutex);
    return TTReadNoLock(state, data);
}

void DfpnSolver::DBWrite(const HexState& state, DfpnData& data)
{
    TTWrite(state, data);
    DfpnData prev;
    bool hit = m_positions->GetDB(state, prev);
    if (hit && prev.m_bounds.IsSolved())
    {
        data = prev;
        return;
    }
    m_positions->PutDB(state, data);
}

bool DfpnSolver::DBRead(const HexState& state, DfpnData& data)
{
    const bool found = m_positions->GetDB(state, data);
    DfpnData cached;
    if (TTRead(state, cached) && (!found || data.ReplaceBy(cached)))
    {
        data = cached;
        m_positions->PutDB(state, data);
        return true;
    }
    return found;
}

//----------------------------------------------------------------------------

void DfpnSolver::PropagateBackwards(const Game& game, DfpnStates& pos)
{
    HexState state(game.Board(), BLACK);
    MoveSequence history(game.History());
    if (history.empty())
        return;
    do
    {
        HexPoint cell = history.back().Point();
        state.UndoMove(cell);
        state.SetToPlay(history.back().Color());
        history.pop_back();
        DfpnData data;
        if (!pos.Get(state, data))
            break;
        if (data.m_bounds.IsSolved())
            break;
        std::vector<DfpnData> childrenData(data.m_children.Size());
        for (size_t i = 0; i < data.m_children.Size(); ++i)
            LookupDataDB(childrenData[i], data.m_children, i, state);
        size_t maxChildIndex =
	  ComputeMaxChildIndex(data.m_children, childrenData);
        UpdateBounds(data.m_bounds, data.m_children,
		     childrenData, maxChildIndex);
	if (data.m_reversible)
	    UpdateReversibleBounds(data.m_reversibleBounds,
				   data.m_children.MoveIndex(data.m_reverser),
				   data.m_children, childrenData,
				   maxChildIndex);
        pos.Put(state, data);
    } while(!history.empty());
}

//----------------------------------------------------------------------------

void DfpnSolver::DbDump(DfpnStates& positions)
{
    if (!positions.UseDatabase())
        throw BenzeneException("No open database!\n");
    if (m_db_bak_filename.empty())
        throw BenzeneException("Db backup filename is empty!\n");
    ofstream os(m_db_bak_filename.c_str(), ios::out|ios::binary|ios::trunc);
    if (!os.is_open())
        throw BenzeneException() << "Error creating file '"
				 << m_db_bak_filename << "'\n";
    positions.Database()->Dump(os);
}

void DfpnSolver::DbRestore(DfpnStates& positions)
{
    if (!positions.UseDatabase())
        throw BenzeneException("No open database!\n");
    if (m_db_bak_filename.empty())
        throw BenzeneException("Db backup filename is empty!\n");
    ifstream is(m_db_bak_filename.c_str(), ios::in|ios::binary);
    if (!is.is_open())
        throw BenzeneException() << "Error opening file '"
				 << m_db_bak_filename << "'\n";
    positions.Database()->Restore(is);
}

void DfpnSolver::TtDump(DfpnStates& positions, bool locked)
{
    SgTimer timer;
    timer.Start();
    if (!positions.UseHashTable())
        throw BenzeneException("No tt used!\n");
    if (m_tt_bak_filename.empty())
        throw BenzeneException("Tt backup filename is empty!\n");
    if (locked)
        m_tt_mutex.unlock_shared();
    ofstream os(m_tt_bak_filename.c_str(), ios::out|ios::binary|ios::trunc);
    if (!os.is_open())
        throw BenzeneException() << "Error creating file '"
				 << m_tt_bak_filename << "'\n";
    size_t count = 0;
    if (locked)
        m_tt_mutex.lock_shared();
    for (DfpnHashTable::Iterator i(*positions.HashTable()); i; ++i)
    {
        SgHashCode k = i->m_hash;
        int size = i->m_data.PackedSize();
        boost::scoped_array<byte> data(new byte[size]);
        i->m_data.Pack(data.get());
        if (locked)
            m_tt_mutex.unlock_shared();
        os.write(reinterpret_cast<const char *>(&k), sizeof(k));
        os.write(reinterpret_cast<const char *>(data.get()), size);
        if (os.bad())
            throw BenzeneException() << "Error writing to file '"
				     << m_tt_bak_filename << "'\n";
        count++;
        if (locked)
            m_tt_mutex.lock_shared();
    }
    timer.Stop();
    LogDfpnThread()
        << "Tt dump: #entries=" << count
        << " time=" << timer.GetTime() << '\n';
}

void DfpnSolver::TtRestore(DfpnStates& positions)
{
    SgTimer timer;
    timer.Start();
    if (!positions.UseHashTable())
        throw BenzeneException("No tt used!\n");
    if (m_tt_bak_filename.empty())
        throw BenzeneException("Tt backup filename is empty!\n");
    ifstream is(m_tt_bak_filename.c_str(), ios::in|ios::binary|ios::ate);
    if (!is.is_open())
        throw BenzeneException() << "Error opening file '"
				 << m_tt_bak_filename << "'\n";
    ifstream::pos_type size = is.tellg();
    is.seekg(0, ios::beg);
    static const size_t SIZE = 1 << 20;
    size_t pos = 0;
    size_t in = 0;
    size_t count = 0;
    byte buf[2 * SIZE];
    while (in > 0 || is.tellg() < size)
    {
        if (in < SIZE && is.tellg() < size)
        {
            if (pos > 0)
            {
                memmove(buf, buf + pos, in);
                pos = 0;
            }
            size_t to_read = min(SIZE, size_t(size - is.tellg()));
            is.read(reinterpret_cast<char *>(buf + in), to_read);
            in += to_read;
        }
        SgHashCode k;
        std::memcpy(&k, buf + pos, sizeof(k));
        pos += sizeof(k);
        in -= sizeof(k);
        DfpnData d;
        d.Unpack(buf + pos);
        DfpnData previous;
        if (!positions.HashTable()->Lookup(k, &previous)
            || previous.ReplaceBy(d))
            positions.HashTable()->Store(k, d);
        pos += d.PackedSize();
        in -= d.PackedSize();
        count++;
    }
    timer.Stop();
    LogDfpnThread()
        << "Tt restore: #entries=" << count
        << " time=" << timer.GetTime() << '\n';
}

// Each tree is assume to be composed of alternating turns, but the starting
// player can be anyone. Swap is not handled. Point added are handled in a
// very simple way, you should do it only at the root to be safe.
// (in particular this may mess up with the player to move)
// Every claimedWinner move is assumed to win, if there are several the first
// one is kept but the others are used to do deeper claims.
// For details about the implementation, see the comment on m_reverser in
// DfpnSolver.hpp.
size_t DfpnSolver::AddClaimsToTt(SgGameReader& sgreader, HexColor claimedWinner,
				 const HexBoard& board, DfpnStates& positions)
{
    size_t claims = 0;

    m_positions = &positions;
    ClearProofReuse();
    m_thread_id.reset(new int(0));
    // Initialize boards and history.
    m_workBoard.reset(new HexBoard(board)); // no need to empty
    m_proofBoard.reset();
    m_state.reset(new HexState(m_workBoard->GetPosition(), ARBITRARY_COLOR));
    m_state->Position().StartNewGame();
    PreparePatternProofIndex(m_state->Position());
    m_history.reset(new DfpnHistory());
    
    DfpnData parentData;
    for (SgNode* node = sgreader.ReadGame(); node; node = sgreader.ReadGame())
    {
        HexSgUtil::GameTree tree(node);
        int size;
        if (node->GetIntProp(SG_PROP_SIZE, &size) && size != board.Width())
            throw BenzeneException("SGF size does not match the board");
        if (!node->LeftMostSon())
            continue;
        m_state->SetToPlay(HexSgUtil::SgColorToHexColor(
			          node->LeftMostSon()->NodePlayer()));
        claims += AddNodeToTt(node, claimedWinner, parentData);
    }
    
    return claims;
}

// Auxiliary function for AddClaimsToTt().
size_t DfpnSolver::AddNodeToTt(const SgNode* node, HexColor claimedWinner,
			       const DfpnData& parentData)
{
    if (!node)
	return 0;
    
    int height = m_state->Position().Height();

    // Handling points added.
    if (HexSgUtil::NodeHasSetupInfo(node))
    {
        std::vector<HexPoint> black, white, empty;
	HexSgUtil::GetSetupPosition(node, height,
				    black, white, empty);
	for (std::vector<HexPoint>::iterator it = black.begin();
	     it != black.end(); ++it)
	    m_state->Position().PlayMove(BLACK, *it);
	for (std::vector<HexPoint>::iterator it = white.begin();
	     it != white.end(); ++it)
	    m_state->Position().PlayMove(WHITE, *it);
    }
  
    size_t claims = 0;
    
    HexPoint move =
      (node->HasNodeMove() ?
       HexSgUtil::SgPointToHexPoint(node->NodeMove(), height)
       : INVALID_POINT);

    if (move)
        m_state->PlayMove(move);

    SgNode* son = node->LeftMostSon();
    SgNode* bro = node->RightBrother();
    
    DfpnData data;
    if (son)
        // I don't know how locks work, but this part is always
        // called with one single thread running so there should
        // not be any problem.
        TTReadNoLock(*m_state, data);
    
    // If claimedWinner is to play, we add to the tt
    if (m_state->ToPlay() == claimedWinner && son)
    {
	CreateData(data, parentData);
	if (!data.m_bounds.IsSolved()
	    && !data.ClaimedWin())
	{
	    HexPoint sonMove =
	      HexSgUtil::SgPointToHexPoint(son->NodeMove(), height);
	    if (data.m_children.Exists(sonMove))
	    {
	        data.ClaimWin(true);
	        data.m_reverser = sonMove;
	        TTWrite(*m_state, data);
	        ++claims;
	    }
	}
    }

    // Recursive call on the first child.
    claims += AddNodeToTt(son, claimedWinner, data);

    if (move)
        m_state->UndoMove(move);
    
    // Recursive call on the next brother.
    claims += AddNodeToTt(bro, claimedWinner, parentData);

    return claims;
}

void DfpnSolver::TryDoBackups(bool adjust_start)
{
    boost::unique_lock<boost::mutex> lock(m_backup_mutex, boost::try_to_lock);
    if (!lock)
        return;
    if (!m_db_bak_period.is_negative())
    {
        bool backup = false;
        if (!adjust_start)
        {
            if (second_clock::local_time() >= m_db_bak_start)
            {
                backup = true;
                m_db_bak_start += m_db_bak_period;
                try {
                    boost::lock_guard<boost::mutex> dblock(m_topmid_mutex);
                    BenzeneAssert(m_positions);
                    DbDump(*m_positions);
                } catch (BenzeneException& e) {
                    LogSevere() << "DbDump(): " << e.what();
                }
            }
        }
        if (adjust_start || backup)
        {
            ptime t(second_clock::local_time());
            while (m_db_bak_start < t)
                m_db_bak_start += m_db_bak_period;
        }
    }
    if (!m_tt_bak_period.is_negative())
    {
        bool backup = false;
        if (!adjust_start)
        {
            if (second_clock::local_time() >= m_tt_bak_start)
            {
                backup = true;
                m_tt_bak_start += m_tt_bak_period;
                try {
                    boost::shared_lock<boost::shared_mutex> lock(m_tt_mutex);
                    BenzeneAssert(m_positions);
                    TtDump(*m_positions, true);
                } catch (BenzeneException& e) {
                    LogSevere() << "TtDump(): " << e.what();
                }
            }
        }
        if (adjust_start || backup)
        {
            ptime t(second_clock::local_time());
            while (m_tt_bak_start < t)
                m_tt_bak_start += m_tt_bak_period;
        }
    }
}

//----------------------------------------------------------------------------
