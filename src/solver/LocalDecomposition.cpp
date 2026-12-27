#include "SgSystem.h"
#include "LocalDecomposition.hpp"

#include "BitsetIterator.hpp"
#include "Groups.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

using namespace benzene;

namespace {

typedef std::uint32_t Mask;

Mask EndpointMask(const bitset_t& points, const Groups& groups,
                  const int* index)
{
    Mask result = 0;
    for (BitsetIterator point(points); point; ++point)
        result |= Mask(1) << index[groups.CaptainOf(*point)];
    return result;
}

/** A contract forces a crossing only if the cut separates all sources from all
    targets. Cover every separating cut to connect the goals. */
bool ContractsImplyGoal(const Groups& groups, HexColor winner,
                       const std::vector<LocalDecomposition::Contract>& contracts)
{
    const HexPoint first = HexPointUtil::colorEdge1(winner);
    const HexPoint last = HexPointUtil::colorEdge2(winner);
    const HexPoint firstGroup = groups.CaptainOf(first);
    const HexPoint lastGroup = groups.CaptainOf(last);
    if (firstGroup == lastGroup)
        return true;

    bitset_t touched;
    touched.set(firstGroup);
    touched.set(lastGroup);
    for (const LocalDecomposition::Contract& contract : contracts)
        touched |= groups.CaptainizeBitset(contract.sources | contract.targets);
    if (touched.count() > 16)
        return false;

    int index[BITSETSIZE];
    std::fill(index, index + BITSETSIZE, -1);
    unsigned count = 0;
    for (BitsetIterator point(touched); point; ++point)
        index[*point] = static_cast<int>(count++);
    const Mask firstBit = Mask(1) << index[firstGroup];
    const Mask lastBit = Mask(1) << index[lastGroup];
    std::vector<std::pair<Mask, Mask>> endpoints;
    for (const LocalDecomposition::Contract& contract : contracts)
        endpoints.push_back(std::make_pair(
            EndpointMask(contract.sources, groups, index),
            EndpointMask(contract.targets, groups, index)));

    for (Mask cut = 0; cut < (Mask(1) << count); ++cut)
    {
        if (!(cut & firstBit) || (cut & lastBit))
            continue;
        bool forced = false;
        for (const std::pair<Mask, Mask>& endpoint : endpoints)
            if (((cut & endpoint.first) == endpoint.first
                 && !(cut & endpoint.second))
                || ((cut & endpoint.second) == endpoint.second
                    && !(cut & endpoint.first)))
            {
                forced = true;
                break;
            }
        if (!forced)
            return false;
    }
    return true;
}

} // namespace

LocalDecomposition::Result LocalDecomposition::Solve(
    const StoneBoard& board, HexColor winner, HexColor toPlay,
    const std::vector<Contract>& contracts, size_t nodeBudgetPerContract,
    const std::string& excludedPattern, bool useLocalPatterns)
{
    Result result;
    BenzeneAssert(HexColorUtil::isBlackWhite(winner));
    BenzeneAssert(HexColorUtil::isBlackWhite(toPlay));
    const bitset_t friendly = board.GetColor(winner);
    for (const Contract& contract : contracts)
        if (contract.sources.none() || contract.targets.none()
            || (contract.sources - friendly).any()
            || (contract.targets - friendly).any())
            return result;

    Groups groups;
    GroupBuilder::Build(board, groups);
    if (!ContractsImplyGoal(groups, winner, contracts))
        return result;

    size_t unsuccessful = 0, retry = 0;
    result.localResults.reserve(contracts.size());
    for (size_t i = 0; i < contracts.size(); ++i)
    {
        const Contract& contract = contracts[i];
        const LocalConnection::Result local = LocalConnection::Solve(
            board, winner, contract.carrier, contract.sources, contract.targets,
            !winner, nodeBudgetPerContract, excludedPattern, false, useLocalPatterns);
        result.nodes += local.nodes;
        result.hsearchWork += local.hsearchWork;
        result.localResults.push_back(local);
        if (local.status != LocalConnection::PROVED)
        {
            retry = i;
            if (++unsuccessful > 1 || toPlay != winner)
                return result;
        }
    }
    if (unsuccessful)
    {
        const Contract& contract = contracts[retry];
        const LocalConnection::Result local = LocalConnection::Solve(
            board, winner, contract.carrier, contract.sources, contract.targets,
            winner, nodeBudgetPerContract, excludedPattern, false, useLocalPatterns);
        result.nodes += local.nodes;
        result.hsearchWork += local.hsearchWork;
        result.localResults[retry] = local;
    }
    Result composed = ComposeCertified(board, winner, toPlay, contracts,
                                      result.localResults);
    // Count the failed opponent-first attempt too.
    composed.nodes = result.nodes;
    composed.hsearchWork = result.hsearchWork;
    return composed;
}

LocalDecomposition::Result LocalDecomposition::ComposeCertified(
    const StoneBoard& board, HexColor winner, HexColor toPlay,
    const std::vector<Contract>& contracts,
    const std::vector<LocalConnection::Result>& localResults)
{
    Result result;
    const bitset_t friendly = board.GetColor(winner);
    if (contracts.size() != localResults.size())
        return result;
    for (const Contract& contract : contracts)
        if (contract.sources.none() || contract.targets.none()
            || (contract.sources - friendly).any()
            || (contract.targets - friendly).any())
            return result;
    Groups groups;
    GroupBuilder::Build(board, groups);
    if (!ContractsImplyGoal(groups, winner, contracts))
        return result;
    bitset_t support = friendly;
    bitset_t used;
    size_t openings = 0;
    HexPoint firstMove = INVALID_POINT;
    for (size_t i = 0; i < contracts.size(); ++i)
    {
        const LocalConnection::Result& local = localResults[i];
        result.nodes += local.nodes;
        result.hsearchWork += local.hsearchWork;
        result.localResults.push_back(local);
        const bitset_t playable = local.support - friendly;
        if (local.status != LocalConnection::PROVED
            || (local.toPlay != winner && local.toPlay != !winner)
            || (local.support & board.GetColor(!winner)).any()
            || (playable - contracts[i].carrier).any()
            || (used & playable).any())
            return result;
        if (local.toPlay == winner)
        {
            if (++openings > 1 || toPlay != winner)
                return result;
            firstMove = local.firstMove;
        }
        used |= playable;
        support |= local.support;
    }
    result.proved = true;
    result.firstMove = firstMove;
    result.support = support;
    return result;
}
