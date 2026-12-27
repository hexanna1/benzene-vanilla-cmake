#ifndef EDGECUTS_HPP
#define EDGECUTS_HPP

#include "LocalWiring.hpp"
#include <vector>

_BEGIN_BENZENE_NAMESPACE_

/** A cut suggests a restriction after a move. It needs a separate proof. */
struct EdgeCut
{
    enum Kind { ANCHOR, BYPASS, FLANK, RIM, CONNECT, PAIR, BRIDGE };
    Kind kind;
    HexPoint move;
    LocalWiring::Contract wiring;
    bitset_t omit;

    /** With no preferred move, bridge and wing cuts use the current board. */
    static std::vector<EdgeCut> Find(const StoneBoard& board, HexColor color,
                                     const PointSequence& preferred);

    /** The grant applies after the opponent's intrusion. */
    struct Settlement { HexPoint move; bitset_t grant; };
    static std::vector<Settlement> Settlements(const StoneBoard& board,
                                               HexColor color);

    /** Reversing attack and reply is sound only if the donor strategy works
        without the lost contacts. */
    struct Exchange { HexPoint attack; HexPoint reply; bitset_t lost; };
    static std::vector<Exchange> DeferredPairs(const StoneBoard& board,
                                               HexColor color,
                                               std::size_t maxLost = 0);

    static std::vector<LocalWiring::Contract> Enclosures(
        const StoneBoard& board, HexColor owner);
};

_END_BENZENE_NAMESPACE_

#endif
