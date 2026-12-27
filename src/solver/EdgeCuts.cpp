#include "SgSystem.h"
#include "EdgeCuts.hpp"
#include "BitsetIterator.hpp"
#include "BoardUtil.hpp"
#include "Groups.hpp"

#include <algorithm>
#include <tuple>

using namespace benzene;

namespace {

struct Coord
{
    int x, y;
    Coord(HexPoint p, HexColor color)
    {
        HexPointUtil::pointToCoords(p, x, y);
        if (color == WHITE) std::swap(x, y);
    }
    int diagonal() const { return x + y; }
    int lateral() const { return 2*x + y; }
};

typedef std::vector<bitset_t> Links;

struct Finder
{
    const StoneBoard& board;
    HexColor color;
    PointSequence preferred;
    HexPoint source, target;
    Groups groups;
    bitset_t cells, exits;
    std::vector<EdgeCut> cuts;

    Finder(const StoneBoard& b, HexColor c, const PointSequence& order)
        : board(b), color(c), preferred(order),
          source(c == WHITE ? WEST : NORTH), target(c == WHITE ? EAST : SOUTH)
    {
        GroupBuilder::Build(board, groups);
        bitset_t open = board.GetEmpty() | board.GetColor(c);
        open -= groups.GetGroup(source).Members();
        if (open.test(target))
            cells = BoardUtil::ReachableOnBitset(b.Const(), open, {}, target)
                & board.GetEmpty();
        exits = groups.Nbs(source) & cells;
    }

    HexPoint Outside(const bitset_t& region) const
    {
        for (HexPoint p : preferred)
            if (cells.test(p) && !region.test(p)) return p;
        return INVALID_POINT;
    }

    bitset_t Contacts(const StoneBoard& position, const bitset_t& playable) const
    {
        Groups current;
        GroupBuilder::Build(position, current);
        return current.Nbs(source) & playable;
    }

    // Expose only contacts common to every choice of one guard per pair.
    // LocalWiring checks the strategy and group connections.
    void Add(EdgeCut::Kind kind, HexPoint move, bitset_t omit, const Links& links)
    {
        if (omit.none() || (move == INVALID_POINT && !preferred.empty())) return;
        StoneBoard child(board);
        bitset_t playable = cells - omit;
        if (move != INVALID_POINT)
        {
            child.PlayMove(color, move);
            playable.reset(move);
        }
        LocalWiring::Contract w;
        w.sources.set(source);
        w.targets.set(target);
        for (const auto& pair : links) w.privateCells |= pair;
        w.carrier = playable - w.privateCells;
        if (!links.empty())
        {
            bitset_t common = w.carrier, best;
            for (size_t mask = 0; mask < (size_t(1) << links.size()); ++mask)
            {
                StoneBoard path(child);
                bitset_t cables;
                for (size_t i = 0; i < links.size(); ++i)
                {
                    BitsetIterator guard(links[i]);
                    if ((mask >> i) & 1) ++guard;
                    path.PlayMove(color, *guard);
                    cables.set(*guard);
                }
                bitset_t contacts = Contacts(path, w.carrier);
                common &= contacts;
                if (!mask || contacts.count() < best.count())
                {
                    best = contacts;
                    w.cables = cables;
                }
            }
            w.ports = common - Contacts(child, w.carrier);
            if (w.ports.none()) return;
            omit |= best - common;
            w.carrier -= best - common;
        }
        cuts.push_back({kind, move, w, omit});
    }

    // Preserve the anchor row and both bridge guards.
    void Anchors()
    {
        bitset_t stones = (board.GetColor(color) & board.Const().GetCells())
            - groups.GetGroup(source).Members() - groups.GetGroup(target).Members();
        for (BitsetIterator p(stones); p; ++p)
        {
            bitset_t guards = Neighbors(*p) & exits;
            if (guards.count() != 2) continue;
            Coord a(*p, color);
            BitsetIterator g(guards);
            int first = Coord(*g, color).lateral() - a.lateral();
            ++g;
            if (first * (Coord(*g, color).lateral() - a.lateral()) <= 0) continue;
            for (bool left : {true, false})
            {
                bitset_t wing, flank;
                for (BitsetIterator q(cells - guards); q; ++q)
                {
                    const Coord b(*q, color);
                    if (left ? b.x > a.x : b.diagonal() < a.diagonal()) continue;
                    flank.set(*q);
                    if (b.y > a.y) wing.set(*q);
                }
                Add(EdgeCut::ANCHOR, Outside(wing | guards), wing, {guards});
                if (preferred.empty() && flank.count() * 2 <= cells.count())
                    Add(EdgeCut::FLANK, INVALID_POINT, flank, {});
            }
        }
    }

    // Two guards can bypass the midpoint via a group touching the near endpoint.
    // The fill must preserve every open contact of that group.
    void Bypasses()
    {
        for (GroupIterator g(groups, color); g; ++g)
        {
            if (g->Captain() == groups.CaptainOf(source)
                || g->Captain() == groups.CaptainOf(target)) continue;
            const bitset_t contacts = g->Nbs() & cells;
            if (contacts.count() < 3) continue;
            for (BitsetIterator mid(contacts); mid; ++mid)
            {
                for (int i = 0; i < NUM_DIRECTIONS; ++i)
                {
                    const auto dir = static_cast<HexDirection>(i);
                    const auto reverse = static_cast<HexDirection>((i + 3) % NUM_DIRECTIONS);
                    const HexPoint end = BoardUtil::PointInDir(board.Const(), *mid, dir);
                    if (!contacts.test(end)) continue;
                    const HexPoint far = BoardUtil::PointInDir(board.Const(), *mid, reverse);
                    if (!board.Const().GetCells().test(far) || contacts.test(far)) continue;
                    if (!cells.test(far) && !board.GetColor(color).test(far)) continue;
                    const Coord a(*mid, color), b(end, color);
                    if (a.y == b.y) continue;
                    bitset_t guards = contacts & Neighbors(far);
                    guards.reset(*mid);
                    for (BitsetIterator guard(guards); guard; ++guard)
                        BypassWing(a, a.x == b.x, Coord(*guard, color), contacts);
                }
            }
        }
    }

    void BypassWing(const Coord& mid, bool file, const Coord& guard,
                    const bitset_t& contacts)
    {
        const auto side = [&](const Coord& c) {
            return file ? c.x - mid.x : c.diagonal() - mid.diagonal();
        };
        bitset_t wing;
        for (BitsetIterator p(cells - contacts); p; ++p)
            if (side(guard) * side(Coord(*p, color)) > 0) wing.set(*p);
        if ((exits - wing).none() || wing.count() * 2 > cells.count()) return;
        for (const EdgeCut& cut : cuts)
            if (cut.omit == wing) return;
        Add(EdgeCut::BYPASS, Outside(wing), wing, {});
    }

    bitset_t Wing(bitset_t rest, HexPoint p, HexPoint q) const
    {
        rest.reset(p);
        if (q != INVALID_POINT) rest.reset(q);
        bitset_t ends = Neighbors(p) & rest;
        if (ends.count() < 2) return {};
        bitset_t side = BoardUtil::ReachableOnBitset(
            board.Const(), rest, {}, *BitsetIterator(ends));
        ends -= side;
        if (ends.none()) return {};
        bitset_t other = BoardUtil::ReachableOnBitset(
            board.Const(), rest, {}, *BitsetIterator(ends));
        if (q != INVALID_POINT)
        {
            bitset_t near = Neighbors(q);
            if ((near & side).none() || (near & other).none()) return {};
        }
        return other.count() < side.count() ? other : side;
    }

    // Keep both descents from an inner gate cell available for a bridge to goal.
    void Rim(bool pairs, std::vector<EdgeCut::Settlement>* proposals = nullptr)
    {
        const bitset_t interior = cells - exits;
        const bitset_t rim = Neighbors(target);
        for (BitsetIterator p(interior & rim); p; ++p)
        {
            bitset_t side = Wing(interior, *p, INVALID_POINT);
            if (!proposals && side.count() > 1)
                Add(EdgeCut::RIM, Outside(side), side, {});
            if (!pairs || side.any()) continue;
            for (BitsetIterator q(Neighbors(*p) & (interior - rim)); q; ++q)
            {
                side = Wing(interior, *p, *q);
                if (side.count() <= 1 || (side & Neighbors(*q) & rim).any()) continue;
                if (proposals) Settle(*p, side, rim, *proposals);
                else Add(EdgeCut::PAIR, Outside(side), side, {});
            }
        }
    }

    void Settle(HexPoint gate, const bitset_t& side, const bitset_t& rim,
                std::vector<EdgeCut::Settlement>& proposals) const
    {
        bitset_t near = Neighbors(gate);
        for (BitsetIterator p(near & side & rim); p; ++p)
            for (BitsetIterator m((Neighbors(*p) & side) - rim); m; ++m)
            {
                bitset_t bridge = Neighbors(*m) & rim & side;
                if (bridge.count() != 2) continue;
                bitset_t grant = side - bridge - (near - rim);
                grant.reset(*m);
                for (BitsetIterator s(grant & side); s; ++s)
                    for (BitsetIterator e(Neighbors(*s) & exits); e; ++e)
                        if (Coord(*e, color).y == Coord(*s, color).y)
                            grant.set(*e);
                proposals.push_back({*m, grant});
            }
    }

    bitset_t Neighbors(HexPoint p) const
    {
        bitset_t result;
        for (BoardIterator q(board.Const().Nbs(p)); q; ++q)
            if (cells.test(*q)) result.set(*q);
        return result;
    }

    // Try short routes from a detached chain. A single private strategy
    // must supply all exposed contacts.
    void Connect()
    {
        HexPoint move = Outside({});
        if (move == INVALID_POINT) return;
        StoneBoard child(board);
        child.PlayMove(color, move);
        Groups after;
        GroupBuilder::Build(child, after);
        const Group& chain = after.GetGroup(move);
        if (chain.Members().count() >= 2)
            ConnectChain(child, after, chain, move);
        const Group* anchor = nullptr;
        for (GroupIterator g(after, color); g; ++g)
        {
            if (g->Members().test(move) || g->Members().test(source)
                || g->Members().test(target) || g->Members().count() < 3) continue;
            if (!anchor || g->Members().count() > anchor->Members().count())
                anchor = &after.GetGroup(g->Captain());
        }
        if (anchor) ConnectChain(child, after, *anchor, move);
    }

    void ConnectChain(const StoneBoard& child, const Groups& after,
                      const Group& chain, HexPoint move)
    {
        if (chain.Members().test(source) || chain.Members().test(target)) return;
        const bitset_t open = cells & child.GetEmpty();
        const bitset_t near = chain.Nbs() & open;
        if ((near & exits).count() >= 2) return;
        LocalWiring::Contract w;
        w.sources.set(source);
        w.targets.set(target);
        w.privateCells = near & exits;
        bitset_t contacts = near;
        for (GroupIterator g(after, color); g; ++g)
        {
            if (g->Members().test(source) || g->Members().test(target)
                || g->Captain() == chain.Captain()) continue;
            const bitset_t shared = g->Nbs() & near;
            if (shared.count() != 2) continue;
            contacts |= g->Nbs() & open;
            w.privateCells |= shared;
        }
        for (BitsetIterator p(exits & open); p; ++p)
        {
            bitset_t second = Neighbors(*p) & contacts;
            if (second.none()) continue;
            w.privateCells.set(*p);
            w.privateCells |= second;
            bitset_t finish = second & near;
            if (finish.any() && w.cables.none())
            {
                w.cables.set(*p);
                w.cables.set(*BitsetIterator(finish));
            }
        }
        if (w.cables.none() || w.privateCells.count() > 10) return;
        Coord start(chain.Captain(), color);
        int low = start.x, high = start.diagonal();
        for (BitsetIterator p(chain.Members()); p; ++p)
        {
            Coord a(*p, color);
            low = std::min(low, a.x);
            high = std::max(high, a.diagonal());
        }
        const bool extended = chain.Members().test(move);
        const int margin = extended ? 1 : -1;
        bitset_t left, right;
        for (BitsetIterator p(open - w.privateCells); p; ++p)
        {
            Coord a(*p, color);
            if (a.x < low - margin) left.set(*p);
            if (a.diagonal() > high + margin) right.set(*p);
        }
        bitset_t omit = left.count() <= right.count() ? left : right;
        if (!extended)
        {
            Coord m(move, color);
            if (m.x > low && m.diagonal() > high) omit = left;
            else if (m.x < low && m.diagonal() < high) omit = right;
            else return;
        }
        if (omit.none()) return;
        w.carrier = open - w.privateCells - omit;
        w.ports = (near - exits) & w.carrier;
        if (w.ports.none()) return;
        StoneBoard wired(board.Width(), board.Height());
        size_t nodes;
        if (LocalWiring::Realize(child, color, w, wired, nodes))
            cuts.push_back({EdgeCut::CONNECT, move, w, omit});
    }

    // Each bridge needs two guards unused by earlier links.
    void Extend(bitset_t front, bitset_t free, bitset_t used, Links links)
    {
        for (BitsetIterator m(free - front - exits); m; ++m)
        {
            bitset_t guards = Neighbors(*m) & front & free;
            if (guards.count() != 2) continue;
            Coord a(*m, color);
            bitset_t left, right;
            for (BitsetIterator p(free - guards); p; ++p)
            {
                Coord b(*p, color);
                if (b.x < a.x - 1 && b.diagonal() < a.diagonal()) left.set(*p);
                if (b.diagonal() > a.diagonal() + 1 && b.x > a.x) right.set(*p);
            }
            links.push_back(guards);
            Add(EdgeCut::BRIDGE, *m, left.count() <= right.count() ? left : right, links);
            links.pop_back();
        }
        if (links.size() == 2) return;
        for (GroupIterator g(groups, color); g; ++g)
        {
            HexPoint c = g->Captain();
            if (used.test(c)) continue;
            bitset_t guards = g->Nbs() & front & free;
            if (guards.count() != 2) continue;
            links.push_back(guards);
            used.set(c);
            Extend(g->Nbs() & free, free - guards, used, links);
            used.reset(c);
            links.pop_back();
        }
    }
};

} // namespace

std::vector<EdgeCut> EdgeCut::Find(const StoneBoard& board, HexColor color,
                                   const PointSequence& preferred)
{
    Finder f(board, color, preferred);
    if (f.exits.none()) return {};
    f.Anchors();
    f.Bypasses();
    f.Rim(true);
    f.Connect();
    bitset_t used;
    used.set(f.groups.CaptainOf(f.source));
    used.set(f.groups.CaptainOf(f.target));
    f.Extend(f.exits, f.cells, used, {});
    const auto rank = [&](const EdgeCut& c) {
        int depth = c.move == INVALID_POINT ? -1 : Coord(c.move, color).y;
        int priority = c.kind == BRIDGE && c.wiring.privateCells.count() > 2
            ? 1 : -int(c.kind);
        return std::make_tuple(c.move != INVALID_POINT, priority, depth,
                               c.wiring.privateCells.count(), c.omit.count());
    };
    std::stable_sort(f.cuts.begin(), f.cuts.end(),
                     [&](const EdgeCut& a, const EdgeCut& b) { return rank(a) > rank(b); });
    return f.cuts;
}

std::vector<EdgeCut::Settlement> EdgeCut::Settlements(
    const StoneBoard& board, HexColor color)
{
    Finder f(board, color, {});
    std::vector<Settlement> result;
    if (f.exits.any()) f.Rim(true, &result);
    return result;
}

std::vector<EdgeCut::Exchange> EdgeCut::DeferredPairs(
    const StoneBoard& board, HexColor color, std::size_t maxLost)
{
    Groups groups;
    GroupBuilder::Build(board, groups);
    std::vector<Exchange> pairs;
    for (BitsetIterator reply(board.GetEmpty()); reply; ++reply)
    {
        const bitset_t joined = groups.Nbs(*reply, color);
        if (joined.none()) continue;
        bitset_t mates = board.GetEmpty();
        mates.reset(*reply);
        if (joined.count() == 1)
        {
            if (!maxLost) continue;
            mates &= groups.Nbs(*reply, EMPTY);
        }
        for (BitsetIterator g(joined); g; ++g)
            mates &= groups.Nbs(*g, EMPTY);
        for (BitsetIterator attack(mates); attack; ++attack)
        {
            // The alternate move must connect the same groups and preserve
            // every playable contact of the original reply.
            bitset_t contacts = groups.Nbs(*attack, EMPTY);
            for (BitsetIterator g(groups.Nbs(*attack, color)); g; ++g)
                contacts |= groups.Nbs(*g, EMPTY);
            contacts.set(*attack);
            const bitset_t lost = groups.Nbs(*reply, EMPTY) - contacts;
            if (lost.count() <= maxLost)
                pairs.push_back({*attack, *reply, lost});
        }
    }
    return pairs;
}

std::vector<LocalWiring::Contract> EdgeCut::Enclosures(
    const StoneBoard& board, HexColor owner)
{
    Finder f(board, !owner, {});
    f.Rim(false);
    std::vector<LocalWiring::Contract> result;
    const ConstBoard& geometry = board.Const();
    const bitset_t empty = board.GetEmpty();
    const HexPoint first = owner == WHITE ? WEST : NORTH;
    const HexPoint last = owner == WHITE ? EAST : SOUTH;
    for (const EdgeCut& cut : f.cuts)
    {
        LocalWiring::Contract w;
        w.carrier = cut.omit | (geometry.Nbs(cut.omit, 1) & f.exits);
        const bitset_t boundary = geometry.Nbs(w.carrier, 1) - w.carrier;
        const bitset_t groups = f.groups.CaptainizeBitset(boundary & board.GetColor(owner));
        if (groups.count() != 2) continue;
        const HexPoint left = f.groups.CaptainOf(first);
        const HexPoint right = f.groups.CaptainOf(last);
        if (left == right || (!groups.test(left) && !groups.test(right))) continue;
        const HexPoint wall = groups.test(left) ? left : right;
        const HexPoint tip = *BitsetIterator(groups - f.groups.GetGroup(wall).Members());
        // Filling the wing must add no new contacts to the two groups.
        const bitset_t covered = f.groups.Nbs(wall) | f.groups.Nbs(tip);
        if (((boundary & empty) - covered).any()) continue;
        w.sources.set(wall == left ? wall : tip);
        w.targets.set(wall == left ? tip : wall);
        const HexPoint end = wall == left ? last : first;
        bitset_t space = empty - w.carrier - boundary - f.groups.Nbs(wall);
        space.set(end);
        w.cables = BoardUtil::ReachableOnBitset(geometry, space, {}, end) & empty;
        result.push_back(w);
    }
    return result;
}
