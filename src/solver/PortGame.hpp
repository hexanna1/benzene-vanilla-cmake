#ifndef PORTGAME_HPP
#define PORTGAME_HPP

#include "LocalConnection.hpp"

#include <vector>

_BEGIN_BENZENE_NAMESPACE_

/** The opponent moves first. One strategy must connect the sources to the
    targets or touch every required port. Ports are unplayable. Each
    conditional move taken by the attacker adds its set of required contacts. */
class PortGame
{
public:
    static LocalConnection::Result Solve(
        const StoneBoard& board, HexColor winner, const bitset_t& sources,
        const bitset_t& targets, const bitset_t& privateCells,
        const bitset_t& ports,
        const std::vector<bitset_t>& conditional = {});

    struct Moves
    {
        bitset_t wins;
        size_t nodes = 0;
        bool complete = false;
    };

    /** Only real cells can be openings. The public game still needs proof. */
    static Moves WinningMoves(
        const StoneBoard& board, HexColor winner, const bitset_t& sources,
        const bitset_t& targets, const bitset_t& privateCells,
        const bitset_t& ports, const std::vector<bitset_t>& conditional);
};

_END_BENZENE_NAMESPACE_

#endif
