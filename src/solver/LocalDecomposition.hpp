#ifndef LOCALDECOMPOSITION_HPP
#define LOCALDECOMPOSITION_HPP

#include "LocalConnection.hpp"

#include <vector>

_BEGIN_BENZENE_NAMESPACE_

class LocalDecomposition
{
public:
    struct Contract
    {
        bitset_t carrier;
        bitset_t sources;
        bitset_t targets;
    };

    struct Result
    {
        Result() : proved(false), firstMove(INVALID_POINT), nodes(0),
                   hsearchWork(0) { }
        bool proved;
        HexPoint firstMove;
        bitset_t support;
        size_t nodes;
        size_t hsearchWork;
        std::vector<LocalConnection::Result> localResults;
    };

    /** If only one component needs the winner's opening, retry it on that
        player's turn with a fresh budget. Failure is inconclusive. */
    static Result Solve(const StoneBoard& board, HexColor winner, HexColor toPlay,
                        const std::vector<Contract>& contracts,
                        size_t nodeBudgetPerContract,
                        const std::string& excludedPattern = std::string(),
                        bool useLocalPatterns = true);

    /** Callers supply proved local results. Check that their resources are
        disjoint, their turns compatible and their conclusions sufficient. */
    static Result ComposeCertified(
        const StoneBoard& board, HexColor winner, HexColor toPlay,
        const std::vector<Contract>& contracts,
        const std::vector<LocalConnection::Result>& localResults);
};

_END_BENZENE_NAMESPACE_

#endif
