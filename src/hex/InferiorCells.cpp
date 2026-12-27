//----------------------------------------------------------------------------
/** @file InferiorCells.cpp

    @note The set of inferior cells must be recomputed each time the
    inferioriry graph or the reversible info is changed.
    Inferior() does this computation lazily when required.
*/
//----------------------------------------------------------------------------

#include "BitsetIterator.hpp"
#include "InferiorCells.hpp"

using namespace benzene;

//----------------------------------------------------------------------------

InferiorCells::InferiorCells()
    : m_inferior_computed(false)
{
}

//----------------------------------------------------------------------------

bitset_t InferiorCells::Inferior() const
{
    if (!m_inferior_computed) {
        
        // Remove strong-reversible cells from graph
        Digraph<HexPoint> g(m_inf_graph);
        for (BitsetIterator p(Vulnerable()); p; ++p)
            g.RemoveVertex(*p);
	for (BitsetIterator p(SReversible()); p; ++p)
            g.RemoveVertex(*p);

        m_inferior = InferiorCellsUtil::PrunableFromInferiorityGraph(g);
        m_inferior_computed = true;

        /// TODO: ensure m_inferior is disjoint from all others.
        BenzeneAssert((m_inferior & Vulnerable()).none());
	BenzeneAssert((m_inferior & SReversible()).none());
    }
    return m_inferior;
}

bitset_t InferiorCells::Inferior(const bitset_t& knownLosingMoves) const
{
    return Inferior(knownLosingMoves, SReversible());
}

bitset_t InferiorCells::Inferior(const bitset_t& knownLosingMoves,
                               const bitset_t& reversible) const
{
    bitset_t ordinary;
    bitset_t excluded = Vulnerable() | reversible;
    if (reversible == SReversible())
        ordinary = Inferior();
    else
    {
        Digraph<HexPoint> graph(m_inf_graph);
        for (BitsetIterator p(excluded); p; ++p)
            graph.RemoveVertex(*p);
        ordinary = InferiorCellsUtil::PrunableFromInferiorityGraph(graph);
    }
    if (knownLosingMoves.none())
        return ordinary;
    bitset_t losing;
    std::vector<HexPoint> pending;
    const std::set<HexPoint>& vertices = m_inf_graph.Vertices();
    for (std::set<HexPoint>::const_iterator it = vertices.begin();
         it != vertices.end(); ++it)
        if (knownLosingMoves.test(*it) && !excluded.test(*it))
        {
            losing.set(*it);
            pending.push_back(*it);
        }
    while (!pending.empty())
    {
        HexPoint point = pending.back();
        pending.pop_back();
        const std::set<HexPoint>& predecessors = m_inf_graph.InSet(point);
        for (std::set<HexPoint>::const_iterator it = predecessors.begin();
             it != predecessors.end(); ++it)
            if (!losing.test(*it) && !excluded.test(*it))
            {
                losing.set(*it);
                pending.push_back(*it);
            }
    }
    return ordinary | losing;
}

bitset_t InferiorCells::SReversible(const bitset_t& rawMustplay) const
{
    bitset_t result = SReversible();
    if (m_rejected_reversible_patterns.empty())
        return result;

    bool omitted = false;
    for (const ReversiblePattern& pattern : m_reversible_patterns)
        if (!result.test(pattern.reversed) || !rawMustplay.test(pattern.reversed))
        {
            omitted = true;
            break;
        }
    // Adding dependencies cannot make a rejected pattern admissible.
    if (!omitted)
        return result;
    const bitset_t eligible = rawMustplay - result - Vulnerable();
    bool retry = false;
    for (const ReversiblePattern& pattern : m_rejected_reversible_patterns)
        if (eligible.test(pattern.reversed))
        {
            retry = true;
            break;
        }
    if (!retry)
        return result;

    // A subset of the accepted dependencies is still acyclic.
    std::vector<ReversiblePattern> selected;
    bitset_t carriers, blockers;
    for (std::size_t i = 0; i < m_reversible_patterns.size(); ++i)
    {
        const ReversiblePattern& pattern = m_reversible_patterns[i];
        if (result.test(pattern.reversed) && rawMustplay.test(pattern.reversed))
        {
            selected.push_back(pattern);
            carriers |= pattern.carrier;
            blockers |= pattern.blockers;
        }
    }
    const bitset_t filled = Fillin(BLACK) | Fillin(WHITE);
    for (std::size_t i = 0; i < m_rejected_reversible_patterns.size(); ++i)
    {
        const ReversiblePattern& pattern = m_rejected_reversible_patterns[i];
        if (!rawMustplay.test(pattern.reversed)
            || result.test(pattern.reversed)
            || Vulnerable().test(pattern.reversed)
            || ((pattern.carrier | pattern.blockers) & filled).any())
            continue;
        if ((pattern.carrier & blockers).none()
            || (pattern.blockers & carriers).none()
            || CanAddReversiblePattern(pattern.carrier, pattern.blockers, selected))
        {
            selected.push_back(pattern);
            result.set(pattern.reversed);
            carriers |= pattern.carrier;
            blockers |= pattern.blockers;
        }
    }
    return result;
}


bitset_t InferiorCells::All() const
{
    return  Fillin(BLACK) | Fillin(WHITE)
      | Vulnerable() | SReversible()
      | Inferior();
}

//----------------------------------------------------------------------------

void InferiorCells::AddFillin(HexColor color, HexPoint fillin)
{
    m_fillin[color].set(fillin);
    RemoveVulnerable(fillin);
    RemoveSReversible(fillin);
    RemoveInferior(fillin);
}

void InferiorCells::AddFillin(HexColor color, const bitset_t& fillin)
{
    m_fillin[color] |= fillin;

    RemoveVulnerable(fillin);
    RemoveSReversible(fillin);
    RemoveInferior(fillin);

    AssertPairwiseDisjoint();
}

void InferiorCells::AddVulnerable(HexPoint vulnerable, HexPoint killer)
{
    m_vulnerable.set(vulnerable);
    m_killers[vulnerable].insert(killer);
    RemoveSReversible(vulnerable);
    m_inferior_computed = false;

    AssertPairwiseDisjoint();
}

void InferiorCells::AddVulnerable(HexPoint vulnerable,
                                  const std::set<HexPoint>& killers)
{
    m_vulnerable.set(vulnerable);
    std::set<HexPoint>::iterator it = killers.begin();
    for (; it != killers.end(); ++it) {
      m_killers[vulnerable].insert(*it);
    }
    RemoveSReversible(vulnerable);
    m_inferior_computed = false;

    AssertPairwiseDisjoint();
}

/** The theorem used is that, if we can sort some (s_n,r_n,C_n) with
    s_n strong-(resp. threat-)reversed by r_n with carrier C_n in such
    a way that for all k<n, r_k (resp. r_k and s_k) not in C_n, then
    all the s_n can be pruned.
    (the carrier does not include s_n nor r_n)
    A pattern i must precede j when C_i contains a blocker of j.
    Thus any acyclic dependency graph supplies the required ordering.
*/
/** blocker is INVALID_POINT for a strong-reverse pattern, and the
    reversed for a threat-reverse one. */
void InferiorCells::AddSReversible(HexPoint reversible,
				   const bitset_t& carrier,
				   HexPoint reverser,
				   bool is_threat)
{
    // First, we check that adding this would give more pruning, in order
    // not to load m_blockers and m_s_reversible_carriers for nothing.
    if (m_vulnerable.test(reversible) || m_s_reversible.test(reversible))
        return;

    BenzeneAssert(!carrier.test(reversible) && !carrier.test(reverser));
    bitset_t blockers;
    blockers.set(reverser);
    if (is_threat)
        blockers.set(reversible);

    if ((!m_s_reversible_carriers.test(reverser)
	 && (!is_threat ||
	     !m_s_reversible_carriers.test(reversible)))
	||
	(carrier & m_blockers).none()
        || CanAddReversiblePattern(carrier, blockers, m_reversible_patterns))
    {
        m_reversible_patterns.push_back(
            ReversiblePattern(reversible, carrier, blockers));
        m_blockers |= blockers;
	m_s_reversible_carriers |= carrier;
	m_s_reversible.set(reversible);
	m_s_reversers[reversible].insert(reverser);
    
	m_inferior_computed = false;
	AssertPairwiseDisjoint();
    }
    else
        m_rejected_reversible_patterns.push_back(
            ReversiblePattern(reversible, carrier, blockers));
} 

bool InferiorCells::CanAddReversiblePattern(const bitset_t& carrier,
                         const bitset_t& blockers,
                         const std::vector<ReversiblePattern>& patterns)
{
    // Any new cycle must pass through the added pattern.
    std::vector<bool> reached(patterns.size(), false);
    std::vector<std::size_t> pending;
    for (std::size_t i = 0; i < patterns.size(); ++i)
        if ((carrier & patterns[i].blockers).any())
        {
            reached[i] = true;
            pending.push_back(i);
        }
    while (!pending.empty())
    {
        std::size_t i = pending.back();
        pending.pop_back();
        if ((patterns[i].carrier & blockers).any())
            return false;
        for (std::size_t j = 0; j < patterns.size(); ++j)
            if (!reached[j]
                && (patterns[i].carrier & patterns[j].blockers).any())
            {
                reached[j] = true;
                pending.push_back(j);
            }
    }
    return true;
}

void InferiorCells::AddInferior(HexPoint inferior,
				HexPoint superior)
{
    m_inf_graph.AddEdge(inferior, superior);
    m_inferior_computed = false;

    //AssertPairwiseDisjoint();
}

void InferiorCells::AddInferior(HexPoint inferior,
				const std::set<HexPoint>& superiors)
{
    m_inf_graph.AddEdges(inferior, superiors);
    m_inferior_computed = false;

    //AssertPairwiseDisjoint();
}


//----------------------------------------------------------------------------

void InferiorCells::AddVulnerableFrom(const InferiorCells& other)
{
    for (BitsetIterator p(other.Vulnerable()); p; ++p)
        AddVulnerable(*p, other.m_killers[*p]);
    AssertPairwiseDisjoint();
}

void InferiorCells::AddSReversibleFrom(const InferiorCells& other)
{
    BenzeneAssert(m_reversible_patterns.empty());
    BenzeneAssert(m_rejected_reversible_patterns.empty());
    m_reversible_patterns = other.m_reversible_patterns;
    m_rejected_reversible_patterns = other.m_rejected_reversible_patterns;
    for (BitsetIterator p(other.SReversible()); p; ++p)
    {
        m_s_reversible.set(*p);
	m_s_reversers[*p].insert(other.m_s_reversers[*p].begin(),
				 other.m_s_reversers[*p].end());
    }
    m_blockers |= other.m_blockers ;
    m_s_reversible_carriers |= other.m_s_reversible_carriers ;
    m_inferior_computed = false;
    AssertPairwiseDisjoint();
}

void InferiorCells::AddInferiorFrom(const InferiorCells& other)
{
    bitset_t vertices=BitsetUtil::SetToBitset(other.m_inf_graph.Vertices());
    for (BitsetIterator p(vertices); p; ++p)
        AddInferior(*p, other.m_inf_graph.OutSet(*p));
    //AssertPairwiseDisjoint();
}

//----------------------------------------------------------------------------

void InferiorCells::Clear()
{
    for (BWIterator c; c; ++c) {
        ClearFillin(*c);
    }
    ClearVulnerable();
    ClearSReversible();
    ClearInferior();
}

void InferiorCells::ClearFillin(HexColor color)
{
    m_fillin[color].reset();
}

void InferiorCells::ClearVulnerable()
{
    RemoveVulnerable(m_vulnerable);
    m_inferior_computed = false;
}

void InferiorCells::ClearSReversible()
{
    RemoveSReversible(m_s_reversible);
    m_blockers = EMPTY;
    m_s_reversible_carriers = EMPTY;
    m_reversible_patterns.clear();
    m_rejected_reversible_patterns.clear();
    m_inferior_computed = false;
}

void InferiorCells::ClearInferior()
{
    m_inf_graph.Clear();
    m_inferior_computed = false;
}

//----------------------------------------------------------------------------

void InferiorCells::RemoveVulnerable(HexPoint vulnerable)
{
  if (m_vulnerable.test(vulnerable)) {
      m_killers[vulnerable].clear();
      m_vulnerable.reset(vulnerable);
      m_inferior_computed = false;
  }
}

void InferiorCells::RemoveVulnerable(const bitset_t& vulnerable)
{
    for (BitsetIterator p(vulnerable & m_vulnerable); p; ++p) {
        m_killers[*p].clear();
    }
    m_vulnerable = m_vulnerable - vulnerable;
    m_inferior_computed = false;
}

/** m_blockers and m_s_reversible_carriers are not updated, as we
    can't remove anything because maybe another strong-reversible
    move has the same carrier or blocker.
    Thus, calling this function should be avoided. */
void InferiorCells::RemoveSReversible(HexPoint reversible)
{
  bitset_t removed;
  removed.set(reversible);
  RemoveRejectedReversible(removed);
  if (m_s_reversible.test(reversible)) {
      m_s_reversers[reversible].clear();
      m_s_reversible.reset(reversible);
      m_inferior_computed = false;
  }
}

void InferiorCells::RemoveSReversible(const bitset_t& reversible)
{
    RemoveRejectedReversible(reversible);
    for (BitsetIterator p(reversible & m_s_reversible); p; ++p) {
        m_s_reversers[*p].clear();
    }
    m_s_reversible = m_s_reversible - reversible;
    m_inferior_computed = false;
}

void InferiorCells::RemoveRejectedReversible(const bitset_t& reversed)
{
    std::vector<ReversiblePattern>::iterator out =
        m_rejected_reversible_patterns.begin();
    for (std::vector<ReversiblePattern>::iterator it = out;
         it != m_rejected_reversible_patterns.end(); ++it)
        if (!reversed.test(it->reversed))
        {
            if (out != it)
                *out = *it;
            ++out;
        }
    m_rejected_reversible_patterns.erase(out,
                                        m_rejected_reversible_patterns.end());
}

void InferiorCells::RemoveInferior(HexPoint inferior)
{
  if (m_inferior.test(inferior)) {
      m_inf_graph.RemoveVertex(inferior);
      m_inferior_computed = false;
  }
}

void InferiorCells::RemoveInferior(const bitset_t& inferior)
{
    bitset_t vertices = BitsetUtil::SetToBitset(m_inf_graph.Vertices());
    for (BitsetIterator p(vertices & inferior); p; ++p) {
        m_inf_graph.RemoveVertex(*p);
    }
    m_inferior_computed = false;
}

//----------------------------------------------------------------------------

void InferiorCells::AssertPairwiseDisjoint() const
{
    BenzeneAssert((m_vulnerable & m_s_reversible).none());
    BenzeneAssert(!m_inferior_computed || (m_vulnerable & m_inferior).none());
    BenzeneAssert(!m_inferior_computed || (m_s_reversible & m_inferior).none());

    for (BWIterator c; c; ++c) {
        BenzeneAssert(!m_inferior_computed
                  || (m_fillin[*c] & m_inferior).none());
        BenzeneAssert((m_fillin[*c] & m_vulnerable).none());
	BenzeneAssert((m_fillin[*c] & m_s_reversible).none());
        BenzeneAssert((m_fillin[*c] & m_fillin[!*c]).none());
    }
}

//----------------------------------------------------------------------------

bitset_t InferiorCells::FindPresimplicialPairs() const
{
    bitset_t fillin;
  
    /** @todo Handle reversible cycles larger than length 2? If they
        occur, they are extrememly rare, so it is probably not worth
        it. */
    
    for (BitsetIterator x(m_vulnerable); x; ++x)
    {

        for (std::set<HexPoint>::iterator y = m_killers[*x].begin();
	     y != m_killers[*x].end(); ++y)
	{
	    if (m_killers[*y].find(*x) != m_killers[*y].end())
	    {
	        fillin.set(*x);
		fillin.set(*y);
		break;
	    }
	}
    }

    return fillin;
}

//----------------------------------------------------------------------------

std::string InferiorCells::GuiOutput() const
{
    std::size_t c = 0;
    std::ostringstream out;
    for (int i = 0; i < FIRST_INVALID; ++i) 
    {
        HexPoint p = static_cast<HexPoint>(i);
        std::ostringstream os;
        
        os << " " << p << " ";
        if (Fillin(BLACK).test(i))
            os << "fb";
        else if (Fillin(WHITE).test(i))
            os << "fw";
        else if (Vulnerable().test(i)) 
        {
            os << "iv[";
            bool first=true;
            std::set<HexPoint>::const_iterator i;
            for (i = m_killers[p].begin(); i != m_killers[p].end(); ++i) 
            {
                if (!first) os << "-";
                os << *i;
                first = false;
            }
            os << "]";
        }
	else if (SReversible().test(i)) 
        {
            os << "is[";
            bool first=true;
            std::set<HexPoint>::const_iterator i;
            for (i = m_s_reversers[p].begin(); i != m_s_reversers[p].end(); ++i) 
            {
                if (!first) os << "-";
                os << *i;
                first = false;
            }
            os << "]";
        }
        else if (Inferior().test(i)) 
        {
            os << "ii[";
            bool first=true;
            std::set<HexPoint>::iterator i;
            for (i=m_inf_graph.out_begin(p); i!=m_inf_graph.out_end(p); ++i) 
            {
                if (!first) os << "-";
                os << *i;
                first = false;
            }
            os << "]";
        }
        else 
            continue;

        std::string str = os.str();
        std::size_t t = str.size();
        if (c + t > 40) 
        {
            out << '\n';
            c = t;
        } 
        else 
            c += t;

        out << str;
    }
    return out.str();
}

//----------------------------------------------------------------------------

// Based on Kosaraju's algorithm
bitset_t 
InferiorCellsUtil::PrunableFromInferiorityGraph(const Digraph<HexPoint>& graph)
{
    Digraph<HexPoint> trans_graph;
    graph.Transpose(trans_graph);
    
    std::set<HexPoint> visited;
    std::set<HexPoint> killing;
    std::vector<HexPoint> stack;
    // First, a simple DFS on the transposed graph.
    for (std::set<HexPoint>::iterator it = trans_graph.Vertices().begin();
	 it != trans_graph.Vertices().end(); ++it)
    {
        if (visited.find(*it) != visited.end())
	    continue;
	trans_graph.DFS(*it, visited, killing, stack);
    }
    
    bitset_t prunable;
    visited.clear();
    std::vector<HexPoint> useless_stack;
    // Then, a DFS starting from the top of the stack.
    for (std::vector<HexPoint>::reverse_iterator it = stack.rbegin();
	 it != stack.rend(); ++it)
    {
        if (visited.find(*it) != visited.end())
	{
	    prunable.set(*it);
	    continue;
	}
        if (graph.DFS(*it, visited, killing, useless_stack))
	    prunable.set(*it);
	killing.insert(visited.begin(), visited.end());
	visited.clear();
    }
    return prunable;
}

//----------------------------------------------------------------------------
