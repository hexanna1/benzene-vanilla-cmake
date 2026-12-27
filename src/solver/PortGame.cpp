#include "SgSystem.h"
#include "PortGame.hpp"

#include "BitsetIterator.hpp"
#include "Groups.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

using namespace benzene;

namespace {

typedef std::uint64_t Mask;
typedef unsigned Id;

Mask Bit(unsigned i) { return Mask(1) << i; }
Mask First(Mask cells) { return cells & -cells; }

struct Answer
{
    unsigned winner;
    Mask support;
};

struct LimitReached { };

/** In this reduced ordered binary decision diagram, a variable means Maker
    owns the cell. The residual function and turn determine the game. An absent
    variable is equivalent to a pass. */
class Diagram
{
    struct Node
    {
        unsigned variable;
        Id child[2];
        Mask live;
        Mask immediate[2];
        double probability;
        unsigned stamp;
        Id restricted;
        double mass;
    };

    static const unsigned MAX_NODES = 1U << 22;
    std::vector<Node> m_nodes;
    std::vector<Id> m_unique;
    std::unordered_map<Mask, Id> m_binary;
    std::unordered_map<Id, Answer> m_solved;
    std::vector<Id> m_postorder;
    unsigned m_stamp;

public:
    Diagram() : m_unique(256), m_stamp(0)
    {
        for (Id i = 0; i < 2; ++i)
            m_nodes.push_back({64, {i, i}, 0, {0, 0}, double(i), 0, 0, 0});
    }

    Id Variable(unsigned i) { return Make(i, 0, 1); }
    Id And(Id a, Id b) { return Combine(a, b, 0); }
    Id Or(Id a, Id b) { return Combine(a, b, 1); }
    size_t States() const { return m_solved.size(); }

    void FinishGoal()
    {
        // Search uses only cofactors, so the combination cache can be freed.
        std::unordered_map<Mask, Id>().swap(m_binary);
    }

    /** Low-before-high postorder gives equal diagrams the same numbering.
        Cache both arcs and the variable at each node. Keep real moves and
        conditional copies distinct when indexing supports. */
    Answer SolveInitial(Id root, unsigned cells, unsigned copies, size_t& states)
    {
        if (root < 2)
            return {root, 0};
        typedef std::vector<Id> Key;
        struct Entry { Answer answer; size_t states; };
        static thread_local std::map<Key, Entry> memo;

        ++m_stamp;
        m_postorder.clear();
        Visit(root);
        Key key;
        if (m_postorder.size() <= 2048)
        {
            key.reserve(2 + 3 * m_postorder.size());
            key.push_back(cells);
            key.push_back(copies);
            Id next = 2;
            for (Id v : m_postorder)
            {
                Node& node = m_nodes[v];
                key.push_back(node.variable);
                for (Id child : node.child)
                    key.push_back(child < 2 ? child : m_nodes[child].restricted);
                node.restricted = next++; // Scratch for this traversal only.
            }
            const auto found = memo.find(key);
            if (found != memo.end())
            {
                states = found->second.states;
                return found->second.answer;
            }
        }
        const Answer answer = Solve(root, 0);
        states = States();
        if (!key.empty())
        {
            if (memo.size() >= 256)
                memo.clear();
            memo.emplace(std::move(key), Entry{answer, states});
        }
        return answer;
    }

    Answer Solve(Id root, unsigned side)
    {
        if (root < 2)
            return {root, 0};
        const Node node = m_nodes[root];
        if (node.immediate[side])
            return {side, First(node.immediate[side])};
        const Mask forced = node.immediate[!side];
        if (forced & (forced - 1))
            return {unsigned(!side), First(forced) | First(forced & (forced - 1))};
        const Id key = root * 2 + side;
        const auto found = m_solved.find(key);
        if (found != m_solved.end())
            return found->second;
        if (m_solved.size() >= MAX_NODES / 2)
            throw LimitReached();

        Mask consider = forced ? forced : node.live;
        Mask proof = forced;
        unsigned moves[64], count = 0;
        for (Mask rest = consider; rest; rest &= rest - 1)
            moves[count++] = __builtin_ctzll(rest);
        if (count > 1)
        {
            // Equal mixed cofactors let us answer either move with its mate
            // and resume the same game with the original turn.
            const Mask pair = OrderAndFindPair(root, moves, count);
            if (pair)
            {
                ++m_stamp;
                const Id half = Restrict(root, __builtin_ctzll(pair), 0);
                ++m_stamp;
                const Id subgame = Restrict(half, 63 - __builtin_clzll(pair), 1);
                Answer result = Solve(subgame, side);
                result.support |= pair;
                return m_solved[key] = result;
            }
        }
        for (unsigned k = 0; k < count && consider; ++k)
        {
            const unsigned i = moves[k];
            if (!(consider & Bit(i)))
                continue;
            ++m_stamp;
            const Answer reply = Solve(Restrict(root, i, side), !side);
            if (reply.winner == side)
                return m_solved[key] = Answer{side, reply.support | Bit(i)};
            // A reply covers every attack outside its support.
            // A loss needs the union of all opposing replies.
            proof |= reply.support;
            consider &= reply.support;
        }
        return m_solved[key] = Answer{unsigned(!side), proof};
    }

    /** A refutation after x also covers y outside its support. Grant Maker x
        and ignore y. */
    void WinningMoves(Id root, const std::vector<HexPoint>& cells, bitset_t& wins)
    {
        Mask remaining = cells.size() == 64 ? ~Mask(0) : Bit(cells.size()) - 1;
        while (remaining)
        {
            const unsigned i = __builtin_ctzll(remaining);
            remaining &= remaining - 1;
            ++m_stamp;
            const Answer reply = Solve(Restrict(root, i, 1), 0);
            if (reply.winner)
                wins.set(cells[i]);
            else
                remaining &= reply.support;
        }
    }

private:
    size_t Slot(unsigned i, Id low, Id high) const
    {
        const Mask key = (Mask(i) << 44) | (Mask(low) << 22) | high;
        const size_t mask = m_unique.size() - 1;
        size_t pos = (key * 0x9e3779b97f4a7c15ULL) >> __builtin_clzll(mask);
        while (m_unique[pos])
        {
            const Node& v = m_nodes[m_unique[pos]];
            if (v.variable == i && v.child[0] == low && v.child[1] == high)
                break;
            pos = (pos + 1) & mask;
        }
        return pos;
    }

    Id Make(unsigned i, Id low, Id high)
    {
        if (low == high)
            return low;
        if (3 * m_nodes.size() >= 2 * m_unique.size())
        {
            m_unique.assign(2 * m_unique.size(), 0);
            for (Id j = 2; j < m_nodes.size(); ++j)
            {
                const Node& v = m_nodes[j];
                m_unique[Slot(v.variable, v.child[0], v.child[1])] = j;
            }
        }
        const size_t pos = Slot(i, low, high);
        if (m_unique[pos])
            return m_unique[pos];
        const Id id = m_nodes.size();
        if (id >= MAX_NODES)
            throw LimitReached();
        const Node& a = m_nodes[low];
        const Node& b = m_nodes[high];
        const Node node = {i, {low, high}, a.live | b.live | Bit(i),
            {b.immediate[0] | (low == 0 ? Bit(i) : 0),
             a.immediate[1] | (high == 1 ? Bit(i) : 0)},
            (a.probability + b.probability) * 0.5, 0, 0, 0};
        m_nodes.push_back(node);
        m_unique[pos] = id;
        return id;
    }

    Id Combine(Id a, Id b, Id absorbing)
    {
        if (a == absorbing || b == absorbing)
            return absorbing;
        if (a < 2 || a == b)
            return b;
        if (b < 2)
            return a;
        if (a > b)
            std::swap(a, b);
        const Mask key = (Mask(absorbing) << 44) | (Mask(a) << 22) | b;
        const auto found = m_binary.find(key);
        if (found != m_binary.end())
            return found->second;
        if (m_binary.size() >= MAX_NODES)
            throw LimitReached();
        const unsigned i = std::min(m_nodes[a].variable, m_nodes[b].variable);
        const auto branch = [&](Id v, unsigned c) {
            return m_nodes[v].variable == i ? m_nodes[v].child[c] : v;
        };
        const Id low = Combine(branch(a, 0), branch(b, 0), absorbing);
        const Id high = Combine(branch(a, 1), branch(b, 1), absorbing);
        return m_binary[key] = Make(i, low, high);
    }

    Id Restrict(Id v, unsigned i, unsigned value)
    {
        if (!(m_nodes[v].live & Bit(i)))
            return v;
        if (m_nodes[v].variable == i)
            return m_nodes[v].child[value];
        if (m_nodes[v].stamp == m_stamp)
            return m_nodes[v].restricted;
        const Id low = Restrict(m_nodes[v].child[0], i, value);
        const Id high = Restrict(m_nodes[v].child[1], i, value);
        const Id result = Make(m_nodes[v].variable, low, high);
        m_nodes[v].stamp = m_stamp;
        m_nodes[v].restricted = result;
        return result;
    }

    void Visit(Id v)
    {
        if (v < 2 || m_nodes[v].stamp == m_stamp)
            return;
        m_nodes[v].stamp = m_stamp;
        m_nodes[v].mass = 0;
        Visit(m_nodes[v].child[0]);
        Visit(m_nodes[v].child[1]);
        m_postorder.push_back(v);
    }

    /** Influence under random fills sets move order only. */
    Mask OrderAndFindPair(Id root, unsigned* moves, unsigned count)
    {
        double influence[64] = {};
        ++m_stamp;
        m_postorder.clear();
        Visit(root);
        m_nodes[root].mass = 1;
        for (auto it = m_postorder.rbegin(); it != m_postorder.rend(); ++it)
        {
            Node& v = m_nodes[*it];
            Node& low = m_nodes[v.child[0]];
            Node& high = m_nodes[v.child[1]];
            influence[v.variable] += v.mass * (high.probability - low.probability);
            low.mass += v.mass * 0.5;
            high.mass += v.mass * 0.5;
        }
        std::sort(moves, moves + count, [&](unsigned a, unsigned b) {
            return influence[a] > influence[b];
        });
        // Rounding can miss a pair. Only exact comparisons prove symmetry.
        size_t budget = 32 * m_postorder.size();
        for (unsigned a = 0; a + 1 < count && budget; ++a)
            for (unsigned b = a + 1; b < count && budget; ++b)
            {
                if (influence[moves[a]] != influence[moves[b]])
                    break;
                const unsigned i = std::min(moves[a], moves[b]);
                const unsigned j = std::max(moves[a], moves[b]);
                ++m_stamp;
                if (Symmetric(root, i, j, budget))
                    return Bit(i) | Bit(j);
            }
        return 0;
    }

    /** Compare a at j=1 with b at j=0 without building either restriction. */
    bool SameAfter(Id a, Id b, unsigned j, size_t& budget) const
    {
        if (budget == 0)
            return false;
        --budget;
        const Node& x = m_nodes[a];
        const Node& y = m_nodes[b];
        if (a == b)
            return !(x.live & Bit(j));
        if (!((x.live | y.live) & Bit(j)))
            return false;
        const unsigned k = std::min(x.variable, y.variable);
        if (k >= j)
            return (x.variable == j ? x.child[1] : a)
                == (y.variable == j ? y.child[0] : b);
        for (unsigned c = 0; c < 2; ++c)
            if (!SameAfter(x.variable == k ? x.child[c] : a,
                           y.variable == k ? y.child[c] : b, j, budget))
                return false;
        return true;
    }

    /** Check f(i=0,j=1) == f(i=1,j=0) for every prefix before i. */
    bool Symmetric(Id id, unsigned i, unsigned j, size_t& budget)
    {
        Node& v = m_nodes[id];
        const Mask pair = Bit(i) | Bit(j);
        if (!(v.live & pair) || v.stamp == m_stamp)
            return true;
        if ((v.live & pair) != pair)
            return false;
        v.stamp = m_stamp;
        if (v.variable == i)
            return SameAfter(v.child[0], v.child[1], j, budget);
        return Symmetric(v.child[0], i, j, budget)
            && Symmetric(v.child[1], i, j, budget);
    }
};

/** Each edge encodes paths through eliminated vertices only. Endpoints and
    ports must never become intermediate vertices. */
Id Goal(Diagram& diagram, const StoneBoard& board, HexColor winner,
        const bitset_t& sources, const bitset_t& targets,
        const std::vector<HexPoint>& cells, const bitset_t& required,
        const std::vector<bitset_t>& conditional)
{
    bitset_t ports = required;
    for (const bitset_t& contacts : conditional)
        ports |= contacts;
    Groups groups;
    GroupBuilder::Build(board, groups);
    const bitset_t from = groups.CaptainizeBitset(sources);
    const bitset_t to = groups.CaptainizeBitset(targets);
    const unsigned n = cells.size(), m = n + 2 + ports.count();
    // Reverse elimination lets one new node gate a whole path.
    std::vector<HexPoint> points(cells.rbegin(), cells.rend());
    points.push_back(INVALID_POINT);
    points.push_back(INVALID_POINT);
    for (BitsetIterator p(ports); p; ++p)
        points.push_back(*p);
    std::vector<bitset_t> contacts(m);
    contacts[n] = from;
    contacts[n+1] = to;
    for (unsigned i = 0; i < m; ++i)
        if (points[i] != INVALID_POINT)
            contacts[i] = groups.CaptainizeBitset(groups.Nbs(points[i], winner));

    std::vector<std::vector<Id> > edge(m, std::vector<Id>(m));
    for (unsigned i = 0; i < m; ++i)
        for (unsigned j = i + 1; j < m; ++j)
            if ((contacts[i] & contacts[j]).any()
                || (points[i] != INVALID_POINT && points[j] != INVALID_POINT
                    && board.Const().Adjacent(points[i], points[j])))
                edge[i][j] = edge[j][i] = 1;
    for (unsigned k = 0; k < n; ++k)
    {
        const Id own = diagram.Variable(n - 1 - k);
        for (unsigned i = k + 1; i < m; ++i)
        {
            if (!edge[i][k])
                continue;
            const Id enter = diagram.And(own, edge[i][k]);
            for (unsigned j = i + 1; j < m; ++j)
                if (edge[k][j] && edge[i][j] != 1)
                    edge[j][i] = edge[i][j] = diagram.Or(
                        edge[i][j], diagram.And(enter, edge[k][j]));
        }
    }
    Id joint = 1;
    for (unsigned i = n + 2; i < m; ++i)
    {
        // A contact is optional only if the defender denies every public copy
        // that requires it.
        Id denied = required.test(points[i]) ? 0 : 1;
        for (unsigned j = 0; j < conditional.size() && denied; ++j)
            if (conditional[j].test(points[i]))
                denied = diagram.And(denied, diagram.Variable(n + j));
        joint = diagram.And(joint, diagram.Or(edge[n][i], denied));
    }
    const Id root = diagram.Or(edge[n][n+1], joint);
    diagram.FinishGoal();
    return root;
}

bool CollectPrivateCells(std::vector<HexPoint>& cells,
    const StoneBoard& board, HexColor winner, const bitset_t& sources,
    const bitset_t& targets, const bitset_t& privateCells, const bitset_t& ports,
    const std::vector<bitset_t>& conditional)
{
    bitset_t terminals = ports;
    for (const bitset_t& contacts : conditional)
        terminals |= contacts;
    if (!HexColorUtil::isBlackWhite(winner) || terminals.none()
        || sources.none() || targets.none() || privateCells.count() + conditional.size() > 64
        || ((sources | targets) - board.GetColor(winner)).any()
        || ((privateCells | terminals) - board.GetEmpty()).any()
        || (privateCells & terminals).any())
        return false;

    for (BitsetIterator p(privateCells); p; ++p)
        cells.push_back(*p);
    std::sort(cells.begin(), cells.end(), [winner](HexPoint a, HexPoint b) {
        int x, y, u, v;
        HexPointUtil::pointToCoords(a, x, y);
        HexPointUtil::pointToCoords(b, u, v);
        return winner == WHITE ? std::make_pair(x,y) > std::make_pair(u,v)
                               : std::make_pair(y,x) > std::make_pair(v,u);
    });
    return true;
}

} // namespace

LocalConnection::Result PortGame::Solve(
    const StoneBoard& board, HexColor winner, const bitset_t& sources,
    const bitset_t& targets, const bitset_t& privateCells, const bitset_t& ports,
    const std::vector<bitset_t>& conditional)
{
    LocalConnection::Result result;
    std::vector<HexPoint> cells;
    if (!CollectPrivateCells(cells, board, winner, sources, targets,
                             privateCells, ports, conditional))
        return result;
    Diagram diagram;
    try
    {
        const Id root = Goal(diagram, board, winner, sources, targets,
                             cells, ports, conditional);
        const Answer answer = diagram.SolveInitial(root, cells.size(),
                                                   conditional.size(), result.nodes);
        result.toPlay = !winner;
        result.status = answer.winner ? LocalConnection::PROVED
                                      : LocalConnection::REFUTED;
        result.support = board.GetColor(answer.winner ? winner : !winner);
        for (unsigned i = 0; i < cells.size(); ++i)
            if (answer.support & Bit(i))
                result.support.set(cells[i]);
    }
    catch (const LimitReached&)
    {
        result.status = LocalConnection::UNKNOWN;
        result.nodes = diagram.States();
    }
    return result;
}

PortGame::Moves PortGame::WinningMoves(
    const StoneBoard& board, HexColor winner, const bitset_t& sources,
    const bitset_t& targets, const bitset_t& privateCells, const bitset_t& ports,
    const std::vector<bitset_t>& conditional)
{
    Moves moves;
    std::vector<HexPoint> cells;
    if (!CollectPrivateCells(cells, board, winner, sources, targets,
                             privateCells, ports, conditional))
        return moves;
    Diagram diagram;
    try
    {
        const Id root = Goal(diagram, board, winner, sources, targets,
                             cells, ports, conditional);
        diagram.WinningMoves(root, cells, moves.wins);
        moves.complete = true;
    }
    catch (const LimitReached&)
    {
        // Proved openings remain valid. The list may be incomplete.
    }
    moves.nodes = diagram.States();
    return moves;
}
