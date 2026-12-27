#ifndef LOCALCONNECTION_HPP
#define LOCALCONNECTION_HPP

#include "StoneBoard.hpp"

#include <string>

_BEGIN_BENZENE_NAMESPACE_

/** Local Maker-Breaker game between two unions of friendly groups. The
    opponent owns every vacancy outside the carrier. */
class LocalConnection
{
public:
    enum Status { PROVED, REFUTED, UNKNOWN };

    struct Result
    {
        Result() : status(UNKNOWN), toPlay(EMPTY), firstMove(INVALID_POINT),
                   nodes(0), hsearchWork(0), pairedOverlaps(0), neutralPairs(0) { }
        Status status;
        HexColor toPlay;
        HexPoint firstMove;
        /** For REFUTED, Maker may take every unsupported carrier cell.
            Exterior cells stay hostile. */
        bitset_t support;
        size_t nodes;
        size_t hsearchWork;
        size_t pairedOverlaps;
        size_t neutralPairs;
    };

    static Result Solve(const StoneBoard& board, HexColor winner,
                        const bitset_t& carrier, const bitset_t& sources,
                        const bitset_t& targets, HexColor toPlay,
                        size_t nodeBudget,
                        const std::string& excludedPattern = std::string(),
                        bool usePairing = false, bool useLocalPatterns = true);
};

_END_BENZENE_NAMESPACE_

#endif
