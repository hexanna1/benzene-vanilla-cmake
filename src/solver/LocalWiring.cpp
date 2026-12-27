#include "SgSystem.h"
#include "LocalWiring.hpp"
#include "PortGame.hpp"

#include "BitsetIterator.hpp"
#include "BoardUtil.hpp"
#include "Groups.hpp"

#include <vector>

using namespace benzene;

namespace {

bitset_t EdgePair(HexColor color)
{
    bitset_t result;
    result.set(HexPointUtil::colorEdge1(color));
    result.set(HexPointUtil::colorEdge2(color));
    return result;
}

bool WellFormed(const StoneBoard& board)
{
    const bitset_t black = board.GetBlack();
    const bitset_t white = board.GetWhite();
    const bitset_t edges = board.Const().GetLocations()
        - board.Const().GetCells();
    return !(black & white).any()
        && board.Const().IsLocation(black | white)
        && (black & edges) == EdgePair(BLACK)
        && (white & edges) == EdgePair(WHITE);
}

/** Compare active groups by their playable contacts after wiring the
    endpoints. A group whose ports all touch the source can merge into it. */
bool SameQuotient(const StoneBoard& original, const StoneBoard& synthetic,
                  const bitset_t& carrier, const bitset_t& sources,
                  const bitset_t& targets, const bitset_t& promised,
                  HexColor color, bitset_t& privateTargets,
                  const bitset_t& copies, std::vector<bitset_t>& conditional)
{
    Groups before, after;
    GroupBuilder::Build(original, before);
    GroupBuilder::Build(synthetic, after);
    bitset_t sourceGroups = before.CaptainizeBitset(sources);
    const bitset_t targetGroups = before.CaptainizeBitset(targets);
    if (sourceGroups.none() || targetGroups.none()
        || (sourceGroups & targetGroups).any())
        return false;

    HexPoint first = color == WHITE ? WEST : NORTH;
    HexPoint last = color == WHITE ? EAST : SOUTH;
    if (promised.any() && (sources.test(last) || targets.test(first)))
        std::swap(first, last);
    const HexPoint start = after.CaptainOf(first);
    const HexPoint finish = after.CaptainOf(last);
    if (start == finish)
        return false;

    std::vector<bitset_t> originalPorts(BITSETSIZE);
    std::vector<bitset_t> originalsAt(BITSETSIZE);
    bitset_t active, sourcePorts = promised, targetPorts;
    if (promised.any())
    {
        for (BitsetIterator c(sourceGroups); c; ++c)
            sourcePorts |= before.Nbs(*c) & carrier;
        for (GroupIterator group(before, color); group; ++group)
        {
            const HexPoint c = group->Captain();
            if (after.CaptainOf(c) == start && !targetGroups.test(c)
                && ((group->Nbs() & carrier) - sourcePorts).none())
                sourceGroups.set(c);
        }
    }
    for (GroupIterator group(before, color); group; ++group)
    {
        const HexPoint captain = group->Captain();
        const bitset_t ports = group->Nbs() & carrier;
        originalPorts[captain] = ports;
        if (sourceGroups.test(captain))
            sourcePorts |= ports;
        if (targetGroups.test(captain))
            targetPorts |= ports;
        if (ports.none())
            continue;
        active.set(captain);

        // Original groups cannot split because all friendly stones survive.
        const HexPoint image = after.CaptainOf(captain);
        if (sourceGroups.test(captain))
        {
            if (image != start)
                return false;
        }
        else if (targetGroups.test(captain))
        {
            if (image != finish)
                return false;
        }
        else if (image == start || image == finish)
            return false;
        originalsAt[image].set(captain);
    }

    bitset_t seen;
    for (GroupIterator group(after, color); group; ++group)
    {
        const HexPoint captain = group->Captain();
        const bitset_t ports = group->Nbs() & carrier;
        const bitset_t& originals = originalsAt[captain];
        if (captain == start)
        {
            if (ports != sourcePorts || originals != (sourceGroups & active))
                return false;
        }
        else if (captain == finish)
        {
            if (ports != targetPorts || originals != (targetGroups & active))
                return false;
        }
        else
        {
            if (ports.none() && originals.none())
                continue;
            if (originals.count() != 1)
                return false;
            const HexPoint originalCaptain =
                static_cast<HexPoint>(originals._Find_first());
            if (ports != originalPorts[originalCaptain])
                return false;
        }
        if ((seen & originals).any())
            return false;
        seen |= originals;
    }
    // A shared cell represents two moves. Start the public path at its last
    // friendly copy. The private strategy must supply the next contact.
    for (BitsetIterator copy(copies); copy; ++copy)
    {
        const bitset_t neighbors = after.Nbs(*copy);
        if (!neighbors.test(start) || neighbors.test(finish))
            return false;
        bitset_t contacts = neighbors & carrier;
        for (GroupIterator group(after, color); group; ++group)
            if (group->Nbs().test(*copy))
                contacts |= group->Nbs() & carrier;
        conditional.push_back(contacts - sourcePorts);
    }
    if (promised.any() && targetPorts.any())
    {
        // Any winning path must use a target contact. A group touching every
        // such contact can therefore stand in for the target.
        for (GroupIterator group(before, color); group; ++group)
            if ((targetPorts - group->Nbs()).none())
                privateTargets.set(group->Captain());
    }
    return seen == active;
}

} // namespace

bitset_t LocalWiring::Normalize(const StoneBoard& actual, HexColor winner,
                              const bitset_t& points)
{
    BenzeneAssert(HexColorUtil::isBlackWhite(winner));
    BenzeneAssert(winner == WHITE || actual.Width() == actual.Height());
    BenzeneAssert(actual.Const().IsLocation(points));
    return winner == WHITE ? points : BoardUtil::Mirror(actual.Const(), points);
}

bool LocalWiring::Realize(const StoneBoard& actual, HexColor winner,
                         const Contract& contract, StoneBoard& wired,
                         size_t& privateNodes)
{
    privateNodes = 0;
    const HexColor color = contract.WiredColor(winner);
    if (!HexColorUtil::isBlackWhite(winner)
        || (winner != color && actual.Width() != actual.Height())
        || !WellFormed(actual))
        return false;
    const bitset_t friendly = actual.GetColor(winner);
    if (!actual.Const().IsCell(contract.carrier | contract.cables)
        || ((contract.carrier | contract.privateCells) - actual.GetEmpty()).any()
        || (contract.ports - contract.carrier).any()
        || (contract.privateCells & contract.ports).any()
        || (contract.privateCells.any() && contract.ports.none())
        || (contract.cables & (contract.carrier | actual.GetColor(!winner))).any()
        || contract.sources.none() || contract.targets.none()
        || (contract.sources - friendly).any()
        || (contract.targets - friendly).any())
        return false;

    const bitset_t cells = actual.Const().GetCells();
    const auto coordinates = [&](const bitset_t& points) {
        return color == winner ? points : Normalize(actual, winner, points);
    };
    const bitset_t carrier = coordinates(contract.carrier);
    const bitset_t own = coordinates(friendly & cells);
    const bitset_t hostile = coordinates(actual.GetColor(!winner) & cells);
    const bitset_t cables = coordinates(contract.cables);
    const bitset_t sources = coordinates(contract.sources);
    const bitset_t targets = coordinates(contract.targets);

    StoneBoard original(actual.Width(), actual.Height());
    original.AddColor(color, own);
    original.AddColor(!color, hostile);
    original.AddPlayed(own | hostile);

    StoneBoard candidate(actual.Width(), actual.Height());
    const bitset_t syntheticOwn = own | cables;
    const bitset_t syntheticHostile = cells - syntheticOwn - carrier;
    candidate.AddColor(color, syntheticOwn);
    candidate.AddColor(!color, syntheticHostile);
    candidate.AddPlayed(syntheticOwn | syntheticHostile);
    const bitset_t copies = contract.privateCells & carrier;
    std::vector<bitset_t> conditional;
    bitset_t privateTargets = targets;
    if (!SameQuotient(original, candidate, carrier - copies, sources, targets,
                      contract.ports, color, privateTargets, copies, conditional))
        return false;
    if (contract.ports.any())
    {
        const LocalConnection::Result game = PortGame::Solve(
            actual, winner, contract.sources, privateTargets,
            contract.privateCells, contract.ports, conditional);
        privateNodes = game.nodes;
        if (game.status != LocalConnection::PROVED)
            return false;
    }

    wired = candidate;
    return true;
}

bitset_t LocalWiring::TransportSupport(const StoneBoard& actual, HexColor winner,
                                     const Contract& contract,
                                     const bitset_t& wiredProof)
{
    if (contract.WiredColor(winner) == winner)
        return wiredProof & contract.carrier;
    const bitset_t playable = wiredProof & Normalize(actual, winner, contract.carrier);
    return Normalize(actual, winner, playable);
}
