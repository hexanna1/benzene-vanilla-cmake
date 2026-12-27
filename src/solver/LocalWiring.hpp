#ifndef LOCALWIRING_HPP
#define LOCALWIRING_HPP

#include "StoneBoard.hpp"

_BEGIN_BENZENE_NAMESPACE_

class LocalWiring
{
public:
    struct Contract
    {
        bitset_t carrier;
        bitset_t sources;
        bitset_t targets;
        bitset_t cables;
        // Private play must supply all promised source contacts at public ports.
        // A cell in both carriers has a separate public copy.
        bitset_t privateCells;
        bitset_t ports;

        HexColor WiredColor(HexColor winner) const
        {
            const bool physical = cables.none() && sources.count() == 1
                && targets.count() == 1 && sources.test(HexPointUtil::colorEdge1(winner))
                && targets.test(HexPointUtil::colorEdge2(winner));
            return ports.any() || physical ? winner : WHITE;
        }
    };

    /** Sources and targets name fixed friendly groups. Cables may use friendly
        stones and vacancies outside the carrier. On success only carrier cells
        remain empty. Failure leaves wired unchanged. */
    static bool Realize(const StoneBoard& actual, HexColor winner,
                        const Contract& contract, StoneBoard& wired,
                        size_t& privateNodes);

    /** Transposition swaps goals on a square board and is its own inverse. */
    static bitset_t Normalize(const StoneBoard& actual, HexColor winner,
                              const bitset_t& points);

    /** Map playable cells back. The caller retains fixed stones. */
    static bitset_t TransportSupport(const StoneBoard& actual, HexColor winner,
                                    const Contract& contract,
                                    const bitset_t& wiredProof);
};

_END_BENZENE_NAMESPACE_

#endif
