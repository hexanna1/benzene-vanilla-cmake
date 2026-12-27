//----------------------------------------------------------------------------
/** @file ProofUtil.cpp */
//----------------------------------------------------------------------------

#include "Hex.hpp"
#include "BoardUtil.hpp"
#include "BitsetIterator.hpp"
#include "DfsSolver.hpp"
#include "ProofUtil.hpp"
#include "VCPattern.hpp"
#include "SortedSequence.hpp"

#include <algorithm>
#include <utility>

using namespace benzene;

//----------------------------------------------------------------------------

bool ProofUtil::PatternConnectionProof(const StoneBoard& board, HexColor winner,
                                      const VCPattern& pattern, bitset_t& support)
{
    const bitset_t own = board.GetColor(winner);
    if (!pattern.Matches(own, board.GetColor(!winner))
        || !own.test(pattern.Endpoint(0)) || !own.test(pattern.Endpoint(1)))
        return false;
    const HexPoint first = HexPointUtil::colorEdge1(winner);
    const HexPoint second = HexPointUtil::colorEdge2(winner);
    const bitset_t reached = BoardUtil::ReachableOnBitset(
        board.Const(), own, EMPTY_BITSET, first);
    const HexPoint a = pattern.Endpoint(0), b = pattern.Endpoint(1);
    if (!((reached.test(a) && BoardUtil::ConnectedOnBitset(board.Const(), own, b, second))
          || (reached.test(b) && BoardUtil::ConnectedOnBitset(board.Const(), own, a, second))))
        return false;
    support = pattern.NotOpponent() | own;
    return true;
}

bitset_t ProofUtil::MaximumProofSet(const StoneBoard& actual, HexColor winner)
{
    return actual.GetEmpty() | actual.GetColor(winner);
}

bitset_t ProofUtil::InitialProofForOpponent(const HexBoard& brd, 
                                            HexColor toPlay)
{
    // Add opponent played stones and deduction set.
    const InferiorCells& inf = brd.GetInferiorCells();
    bitset_t proof = brd.GetPosition().GetPlayed(!toPlay);
    proof |= inf.Fillin(!toPlay);

    // Add all semi-connections from the mustplay.
    proof |= brd.Cons(!toPlay).GetSmallestSemisUnion();

    // Add reversers.
    // TODO: Currently, we just add the first reverser: we should see if
    // any reverser is already in the proof, since then we wouldn't need
    // to add one.
    for (BitsetIterator p(inf.SReversible()); p; ++p) 
    {
        const std::set<HexPoint>& reversers = inf.SReversers(*p);
        proof.set(*reversers.begin());
    }
    for (BitsetIterator p(inf.Vulnerable()); p; ++p) 
    {
        const std::set<HexPoint>& killers = inf.Killers(*p);
        proof.set(*killers.begin());
    }
    return proof;
}

bool ProofUtil::ShrinkProof(bitset_t& proof, const StoneBoard& board, 
                            HexColor loser, const ICEngine& ice)
{
    StoneBoard brd(board.Width(), board.Height());
    PatternState pastate(brd);
    Groups groups;

    // Give loser all cells outside proof
    bitset_t cells_outside_proof = (~proof & brd.Const().GetCells());
    brd.AddColor(loser, cells_outside_proof);

    // Give winner only his stones inside proof; 
    HexColor winner = !loser;
    brd.AddColor(winner, board.GetColor(winner) & proof);
    pastate.Update();
    GroupBuilder::Build(brd, groups);

    // Remove stones that the opponent could fillin from the proof
    InferiorCells inf;
    ice.ComputeFillin(groups, pastate, inf, loser,
		      ICEngine::MONOCOLOR);
    BenzeneAssert(inf.Fillin(winner).none());

    bitset_t shrunk_proof = proof - inf.Fillin(loser);
    bool shrunk_the_proof = shrunk_proof.count() < proof.count();
    proof = shrunk_proof;
    return shrunk_the_proof;
}

//----------------------------------------------------------------------------

bitset_t ProofUtil::ConnectionAnchors(
    const StoneBoard& actual, HexColor winner, const bitset_t& carrier)
{
    // A fixed component connects all its carrier and goal contacts.
    // Keep one attachment per contact to preserve those paths under any play.
    bitset_t goals;
    goals.set(HexPointUtil::colorEdge1(winner));
    goals.set(HexPointUtil::colorEdge2(winner));
    bitset_t kept;
    bitset_t unvisited = actual.GetColor(winner);
    HexPoint queue[BITSETSIZE];
    HexPoint parent[BITSETSIZE];
    while (unvisited.any())
    {
        bitset_t endpoints = unvisited & goals;
        HexPoint root = static_cast<HexPoint>(
            (endpoints.any() ? endpoints : unvisited)._Find_first());
        bitset_t contacts, needed;
        unvisited.reset(root);
        parent[root] = root;
        std::size_t head = 0, tail = 1;
        queue[0] = root;
        while (head < tail)
        {
            const HexPoint p = queue[head++];
            if (goals.test(p))
                needed.set(p);
            for (BoardIterator n(actual.Const().Nbs(p)); n; ++n)
            {
                if (unvisited.test(*n))
                {
                    unvisited.reset(*n);
                    parent[*n] = p;
                    queue[tail++] = *n;
                }
                else if (carrier.test(*n) && !contacts.test(*n))
                {
                    needed.set(p);
                    contacts.set(*n);
                }
            }
        }

        // A clique of contacts can bypass the interior component.
        if (!goals.test(root) && contacts.count() <= 3)
        {
            bool redundant = true;
            for (BitsetIterator p(contacts); p && redundant; ++p)
                for (BitsetIterator q(contacts); q && *q < *p; ++q)
                    if (!actual.Const().Adjacent(*p, *q))
                    {
                        redundant = false;
                        break;
                    }
            if (redundant)
                continue;
        }
        for (BitsetIterator p(needed); p; ++p)
        {
            HexPoint n = *p;
            while (!kept.test(n))
            {
                kept.set(n);
                if (n == root)
                    break;
                n = parent[n];
            }
        }
    }
    return kept;
}

bitset_t ProofUtil::SelectProofCover(
    const bitset_t& attacks, const std::vector<bitset_t>& supports,
    bitset_t& selected)
{
    std::vector<std::pair<std::size_t, std::size_t>> ordered;
    ordered.reserve(supports.size());
    for (std::size_t i = 0; i < supports.size(); ++i)
        ordered.emplace_back((supports[i] & attacks).count(), i);
    std::sort(ordered.begin(), ordered.end());

    bitset_t remaining = attacks;
    selected.reset();
    for (const auto& entry : ordered)
    {
        if (remaining.none())
            break;
        const bitset_t& support = supports[entry.second];
        const bitset_t next = remaining & support;
        if (next != remaining)
        {
            selected |= support;
            remaining = next;
        }
    }
    return remaining;
}
