#include "SgSystem.h"
#include "LocalConnection.hpp"

#include "BitsetIterator.hpp"
#include "VCPattern.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <memory>
#include <unordered_map>
#include <utility>

using namespace benzene;

namespace {

typedef __uint128_t Mask;

unsigned Count(Mask mask)
{
    return static_cast<unsigned>(__builtin_popcountll(static_cast<std::uint64_t>(mask))
        + __builtin_popcountll(static_cast<std::uint64_t>(mask >> 64)));
}

unsigned First(Mask mask)
{
    const std::uint64_t low = static_cast<std::uint64_t>(mask);
    return low ? static_cast<unsigned>(__builtin_ctzll(low))
        : 64 + static_cast<unsigned>(__builtin_ctzll(
            static_cast<std::uint64_t>(mask >> 64)));
}

size_t HashMask(Mask mask)
{
    return std::hash<std::uint64_t>()(static_cast<std::uint64_t>(mask))
        ^ (std::hash<std::uint64_t>()(
            static_cast<std::uint64_t>(mask >> 64)) * size_t(0x9e3779b9));
}

struct StateKey
{
    Mask owned, blocked;
    bool operator==(const StateKey& other) const
    {
        return owned == other.owned && blocked == other.blocked;
    }
};

struct StateHash
{
    size_t operator()(const StateKey& key) const
    {
        return HashMask(key.owned)
            ^ (HashMask(key.blocked) << 1);
    }
};

struct Answer
{
    Answer(LocalConnection::Status value = LocalConnection::UNKNOWN,
           Mask cells = 0, Mask opening = 0)
        : status(value), support(cells), firstMove(opening) { }
    LocalConnection::Status status;
    Mask support;
    Mask firstMove;
};

struct DisjointSets
{
    explicit DisjointSets(size_t size) : parent(size)
    {
        for (size_t i = 0; i < size; ++i)
            parent[i] = static_cast<int>(i);
    }
    int Find(int x)
    {
        return parent[x] == x ? x : parent[x] = Find(parent[x]);
    }
    void Join(int x, int y)
    {
        parent[Find(x)] = Find(y);
    }
    std::vector<int> parent;
};

struct Semi
{
    Mask carrier;
    Mask key;
};

/** Any choice of one cell per disjoint pair connects the endpoints. */
struct Pairing
{
    Mask cells;
    std::vector<Mask> pairs;
};

typedef std::shared_ptr<const Pairing> PairingPtr;

PairingPtr JoinPairings(const PairingPtr& first, const PairingPtr& second)
{
    const Mask shared = first->cells & second->cells;
    for (Mask pair : first->pairs)
        if ((pair & shared)
            && std::find(second->pairs.begin(), second->pairs.end(), pair)
                == second->pairs.end())
            return PairingPtr();
    if ((first->cells | second->cells) == first->cells)
        return first;
    if ((first->cells | second->cells) == second->cells)
        return second;
    std::shared_ptr<Pairing> result(new Pairing(*first));
    result->cells |= second->cells;
    for (Mask pair : second->pairs)
        if (!(pair & first->cells))
            result->pairs.push_back(pair);
    std::sort(result->pairs.begin(), result->pairs.end());
    return result;
}

struct PairedSemi
{
    Mask key;
    PairingPtr pairing;
};

struct Connections
{
    std::vector<Mask> full;
    std::vector<Semi> semi;
};

struct PairedConnections
{
    std::vector<PairingPtr> full;
    std::vector<PairedSemi> semi;
};

struct InitialConnection
{
    int first, second;
    Mask carrier, key;
};

typedef std::vector<bitset_t> GoalGraph;

void DeleteVertex(GoalGraph& graph, size_t vertex)
{
    for (bitset_t& adjacent : graph)
        adjacent.reset(vertex);
    graph[vertex].reset();
}

bool GraphConnected(const GoalGraph& graph, size_t source, size_t target)
{
    bitset_t reached, pending;
    reached.set(source);
    pending = reached;
    while (pending.any())
    {
        const size_t vertex = pending._Find_first();
        pending.reset(vertex);
        const bitset_t added = graph[vertex] - reached;
        reached |= added;
        pending |= added;
    }
    return reached.test(target);
}

void NormalizeGoals(GoalGraph& graph, size_t source, size_t target)
{
    for (size_t goal : {source, target})
    {
        const bitset_t adjacent = graph[goal];
        for (BitsetIterator vertex(adjacent); vertex; ++vertex)
        {
            graph[*vertex] |= adjacent;
            graph[*vertex].reset(*vertex);
        }
    }
    const bool connected = graph[source].test(target);
    if (connected || !GraphConnected(graph, source, target))
    {
        for (bitset_t& adjacent : graph)
            adjacent.reset();
        if (connected)
        {
            graph[source].set(target);
            graph[target].set(source);
        }
    }
}

GoalGraph MixedWorld(const GoalGraph& graph, size_t owned, size_t blocked,
                    size_t source, size_t target)
{
    GoalGraph result = graph;
    bitset_t adjacent = graph[owned];
    adjacent.reset(blocked);
    for (BitsetIterator vertex(adjacent); vertex; ++vertex)
    {
        result[*vertex] |= adjacent;
        result[*vertex].reset(*vertex);
    }
    DeleteVertex(result, owned);
    DeleteVertex(result, blocked);
    NormalizeGoals(result, source, target);
    return result;
}

bool Simplicial(const GoalGraph& graph, size_t vertex)
{
    const bitset_t adjacent = graph[vertex];
    for (BitsetIterator other(adjacent); other; ++other)
    {
        bitset_t missing = adjacent - graph[*other];
        missing.reset(*other);
        if (missing.any())
            return false;
    }
    return true;
}

/** H-search assumes friendly endpoints and excludes both from the carrier. */
class ConnectionsSearch
{
public:
    ConnectionsSearch(const std::vector<std::vector<int>>& edges,
                      const std::vector<Mask>& cells, int source, int target,
                      const std::vector<InitialConnection>& initial,
                      bool makerToPlay, bool usePairing, size_t& totalWork,
                      size_t& pairedOverlaps)
        : m_edges(edges), m_cells(cells), m_size(cells.size()),
          m_pairs(m_size * (m_size + 1) / 2),
          m_pairings(usePairing ? m_pairs.size() : 0), m_fullPeers(m_size),
          m_anyPeers(m_size), m_source(source), m_target(target),
          m_initial(initial), m_makerToPlay(makerToPlay), m_usePairing(usePairing),
          m_work(0), m_totalWork(totalWork), m_pairedOverlaps(pairedOverlaps)
    { }

    void Run()
    {
        const PairingPtr empty = m_usePairing
            ? PairingPtr(new Pairing{0, {}}) : PairingPtr();
        for (size_t x = 0; x < m_size; ++x)
            for (int y : m_edges[x])
                if (x < static_cast<size_t>(y))
                {
                    if (m_usePairing)
                        AddPairedFull(static_cast<int>(x), y, empty);
                    else
                        AddFull(static_cast<int>(x), y, 0);
                }
        for (const InitialConnection& connection : m_initial)
        {
            if (connection.key)
                AddSemi(connection.first, connection.second,
                        connection.carrier, connection.key);
            else
                AddFull(connection.first, connection.second, connection.carrier);
        }
        while (!m_queue.empty() && m_work < 50000 && Goal().full.empty()
               && (!m_makerToPlay || Goal().semi.empty()))
        {
            const Work item = m_queue.front();
            m_queue.pop_front();
            Extend(item.x, item.y, item.carrier, item.key, item.pairing);
            Extend(item.y, item.x, item.carrier, item.key, item.pairing);
        }
        m_totalWork += m_work;
    }

    const Connections& Goal() const
    {
        return m_pairs[Index(m_source, m_target)];
    }

private:
    struct Work { int x, y; Mask carrier, key; PairingPtr pairing; };
    const std::vector<std::vector<int>>& m_edges;
    const std::vector<Mask>& m_cells;
    size_t m_size;
    std::vector<Connections> m_pairs;
    std::vector<PairedConnections> m_pairings;
    std::vector<bitset_t> m_fullPeers, m_anyPeers;
    int m_source, m_target;
    const std::vector<InitialConnection>& m_initial;
    bool m_makerToPlay;
    bool m_usePairing;
    size_t m_work;
    size_t& m_totalWork;
    size_t& m_pairedOverlaps;
    std::deque<Work> m_queue;

    size_t Index(int x, int y) const
    {
        if (x > y)
            std::swap(x, y);
        return static_cast<size_t>(x) * (2 * m_size - x - 1) / 2 + y;
    }

    void AddFull(int x, int y, Mask carrier, bool enqueue = true)
    {
        if (x == y || (carrier & (m_cells[x] | m_cells[y])))
            return;
        std::vector<Mask>& full = m_pairs[Index(x, y)].full;
        for (Mask existing : full)
            if ((existing & carrier) == existing)
                return;
        full.erase(std::remove_if(full.begin(), full.end(),
            [carrier](Mask existing) { return (existing & carrier) == carrier; }),
            full.end());
        full.push_back(carrier);
        m_fullPeers[x].set(y);
        m_fullPeers[y].set(x);
        m_anyPeers[x].set(y);
        m_anyPeers[y].set(x);
        std::stable_sort(full.begin(), full.end(),
            [](Mask a, Mask b) { return Count(a) < Count(b); });
        if (full.size() > 4)
            full.pop_back();
        if (enqueue && std::find(full.begin(), full.end(), carrier) != full.end())
            m_queue.push_back({x, y, carrier, 0, PairingPtr()});
    }

    void AddPairedFull(int x, int y, const PairingPtr& pairing)
    {
        if (pairing->pairs.size() > 8)
        {
            AddFull(x, y, pairing->cells);
            return;
        }
        if (x == y || (pairing->cells & (m_cells[x] | m_cells[y])))
            return;
        std::vector<PairingPtr>& full = m_pairings[Index(x, y)].full;
        for (const PairingPtr& existing : full)
            if (existing->pairs == pairing->pairs)
                return;
        full.push_back(pairing);
        std::stable_sort(full.begin(), full.end(),
            [](const PairingPtr& a, const PairingPtr& b)
            { return Count(a->cells) < Count(b->cells); });
        if (full.size() > 4)
            full.pop_back();
        AddFull(x, y, pairing->cells, false);
        if (std::find(full.begin(), full.end(), pairing) != full.end())
            m_queue.push_back({x, y, pairing->cells, 0, pairing});
    }

    void AddPairedSemi(int x, int y, Mask key, const PairingPtr& pairing)
    {
        const Mask carrier = pairing->cells | key;
        if (pairing->pairs.size() > 8)
        {
            AddSemi(x, y, carrier, key);
            return;
        }
        if (x == y || !key || (key & pairing->cells)
            || (carrier & (m_cells[x] | m_cells[y])))
            return;
        std::vector<PairedSemi>& semis = m_pairings[Index(x, y)].semi;
        for (const PairedSemi& existing : semis)
            if (existing.key == key && existing.pairing->pairs == pairing->pairs)
                return;
        semis.push_back({key, pairing});
        std::stable_sort(semis.begin(), semis.end(),
            [](const PairedSemi& a, const PairedSemi& b)
            { return Count(a.pairing->cells) < Count(b.pairing->cells); });
        if (semis.size() > 8)
            semis.pop_back();
        AddSemi(x, y, carrier, key);

        // Pair the keys so either reply completes a semi.
        const std::vector<PairedSemi> alternatives = semis;
        for (const PairedSemi& other : alternatives)
        {
            const Mask keys = key | other.key;
            if (key == other.key || (keys & (pairing->cells | other.pairing->cells)))
                continue;
            const PairingPtr joined = JoinPairings(pairing, other.pairing);
            if (!joined)
                continue;
            std::shared_ptr<Pairing> result(new Pairing(*joined));
            result->cells |= keys;
            result->pairs.push_back(keys);
            std::sort(result->pairs.begin(), result->pairs.end());
            AddPairedFull(x, y, result);
        }
    }

    void AddSemi(int x, int y, Mask carrier, Mask key)
    {
        if (x == y || !key || !(key & carrier)
            || (carrier & (m_cells[x] | m_cells[y])))
            return;
        Connections& pair = m_pairs[Index(x, y)];
        for (Mask full : pair.full)
            if ((full & carrier) == full)
                return;
        for (const Semi& existing : pair.semi)
            if ((existing.carrier & carrier) == existing.carrier)
                return;
        pair.semi.erase(std::remove_if(pair.semi.begin(), pair.semi.end(),
            [carrier](const Semi& existing)
            { return (existing.carrier & carrier) == carrier; }), pair.semi.end());
        pair.semi.push_back({carrier, key});
        m_anyPeers[x].set(y);
        m_anyPeers[y].set(x);
        std::stable_sort(pair.semi.begin(), pair.semi.end(),
            [](const Semi& a, const Semi& b)
            { return Count(a.carrier) < Count(b.carrier); });
        if (pair.semi.size() > 8)
            pair.semi.pop_back();
        if (std::find_if(pair.semi.begin(), pair.semi.end(),
            [carrier, key](const Semi& semi)
            { return semi.carrier == carrier && semi.key == key; })
                != pair.semi.end())
            m_queue.push_back({x, y, carrier, key, PairingPtr()});

        // The OR rule permits overlap if the total intersection is empty.
        Mask intersection = carrier;
        Mask united = carrier;
        for (const Semi& semi : pair.semi)
        {
            if (intersection == 0)
                break;
            const Mask next = intersection & semi.carrier;
            if (next != intersection)
            {
                intersection = next;
                united |= semi.carrier;
            }
        }
        if (intersection == 0)
            AddFull(x, y, united);
    }

    void Extend(int pivot, int x, Mask carrier, Mask key,
                const PairingPtr& pairing)
    {
        // A semi spends its opening on the key, leaving no move for a free pivot.
        if (key && m_cells[pivot])
            return;
        const bitset_t& peers = !key && !m_cells[pivot]
            ? m_anyPeers[pivot] : m_fullPeers[pivot];
        // Read the live bitmap so later insertions in this row are visited.
        for (size_t y = peers._Find_first(); y < m_size && m_work < 50000;
             y = peers._Find_next(y))
        {
            if (static_cast<int>(y) == pivot || static_cast<int>(y) == x
                || (carrier & m_cells[y]))
                continue;
            // The source (pivot, y) stays valid because x differs from pivot.
            const size_t source = Index(pivot, static_cast<int>(y));
            const Connections& other = m_pairs[source];
            const std::vector<PairingPtr>* witnesses = pairing
                ? &m_pairings[source].full : nullptr;
            for (Mask second : other.full)
            {
                if (witnesses && std::find_if(witnesses->begin(), witnesses->end(),
                    [second](const PairingPtr& witness)
                    { return witness->cells == second; }) != witnesses->end())
                    continue;
                ++m_work;
                if ((carrier & second) || (second & m_cells[x]))
                    continue;
                const Mask united = carrier | second;
                if (key)
                    AddSemi(x, static_cast<int>(y), united, key);
                else if (m_cells[pivot])
                    AddSemi(x, static_cast<int>(y), united | m_cells[pivot],
                            m_cells[pivot]);
                else
                    AddFull(x, static_cast<int>(y), united);
            }
            if (!key && !m_cells[pivot])
            {
                for (const Semi& semi : other.semi)
                {
                    if (++m_work >= 50000)
                        break;
                    if (!(carrier & semi.carrier)
                        && !(semi.carrier & m_cells[x]))
                        AddSemi(x, static_cast<int>(y), carrier | semi.carrier,
                                semi.key);
                }
            }
            if (key || !witnesses)
                continue;
            for (const PairingPtr& second : *witnesses)
            {
                if (++m_work >= 50000)
                    break;
                if (second->cells & m_cells[x])
                    continue;
                const PairingPtr joined = JoinPairings(pairing, second);
                if (!joined)
                    continue;
                if (pairing->cells & second->cells)
                    ++m_pairedOverlaps;
                // Shared cells must have the same mate in both strategies.
                if (m_cells[pivot])
                    AddPairedSemi(x, static_cast<int>(y), m_cells[pivot], joined);
                else
                    AddPairedFull(x, static_cast<int>(y), joined);
            }
        }
    }
};

class Solver
{
public:
    Solver(const StoneBoard& board, HexColor winner, const bitset_t& carrier,
           const bitset_t& sources, const bitset_t& targets, size_t budget,
           const std::string& excludedPattern, bool usePairing, bool useLocalPatterns)
        : m_board(board), m_winner(winner), m_budget(budget), m_nodes(0),
          m_hsearchWork(0), m_pairedOverlaps(0), m_neutralPairs(0),
          m_usePairing(usePairing),
          m_all(0), m_source(0), m_target(0)
    {
        Build(carrier, sources, targets);
        CompilePatterns(carrier, excludedPattern, useLocalPatterns);
    }

    LocalConnection::Result Run(bool makerToPlay)
    {
        Mask owned = 0, blocked = 0;
        if (m_budget && !Connected(0) && Connected(m_all))
            ReduceNeutralPairs(owned, blocked);
        Answer answer = Search(owned, blocked, makerToPlay);
        // Both guards are needed for the paired response, whichever side wins.
        answer.support |= owned | blocked;
        LocalConnection::Result result;
        result.status = answer.status;
        result.toPlay = makerToPlay ? m_winner : !m_winner;
        result.nodes = m_nodes;
        result.hsearchWork = m_hsearchWork;
        result.pairedOverlaps = m_pairedOverlaps;
        result.neutralPairs = m_neutralPairs;
        if (answer.status != LocalConnection::UNKNOWN)
        {
            result.support = m_board.GetColor(
                answer.status == LocalConnection::PROVED ? m_winner : !m_winner);
            for (size_t i = 0; i < m_playable.size(); ++i)
                if (answer.support & (Mask(1) << i))
                    result.support.set(m_playable[i]);
            if (makerToPlay && answer.status == LocalConnection::PROVED
                && !Connected(0))
            {
                // A second-player win leaves the opening free for a guard.
                const Mask opening = answer.firstMove ? answer.firstMove
                    : owned ? owned : answer.support;
                BenzeneAssert(opening);
                result.firstMove = m_playable[First(opening)];
            }
        }
        return result;
    }

private:
    const StoneBoard& m_board;
    HexColor m_winner;
    size_t m_budget, m_nodes, m_hsearchWork, m_pairedOverlaps, m_neutralPairs;
    bool m_usePairing;
    Mask m_all;
    int m_source, m_target;
    std::vector<HexPoint> m_playable;
    std::vector<Mask> m_cells;
    std::vector<std::vector<int>> m_edges;
    std::vector<int> m_priority;
    std::unordered_map<StateKey, Answer, StateHash> m_table;
    int m_vertexOf[BITSETSIZE];
    struct PatternConnection
    {
        int first, second;
        Mask required, carrier;
    };
    std::vector<PatternConnection> m_patterns;

    struct Frontier
    {
        Mask relevant = 0, remaining = 0, combined = 0, neutral = 0;
        bool omittedDominated = false;
        bool ready = false;
        std::unique_ptr<Frontier> afterNeutral;
    };

    struct PendingMove
    {
        size_t move;
        Frontier frontier;
    };

    void AddEdge(int x, int y)
    {
        if (x != y)
        {
            m_edges[x].push_back(y);
            m_edges[y].push_back(x);
        }
    }

    void Build(const bitset_t& carrier, const bitset_t& sources,
               const bitset_t& targets)
    {
        const bitset_t own = m_board.GetColor(m_winner);
        bitset_t unvisited = own;
        int componentOf[BITSETSIZE];
        std::fill(componentOf, componentOf + BITSETSIZE, -1);
        std::vector<bitset_t> components;
        while (unvisited.any())
        {
            const HexPoint first = static_cast<HexPoint>(unvisited._Find_first());
            std::vector<HexPoint> queue(1, first);
            bitset_t component;
            unvisited.reset(first);
            for (size_t i = 0; i < queue.size(); ++i)
            {
                const HexPoint p = queue[i];
                component.set(p);
                componentOf[p] = static_cast<int>(components.size());
                for (BoardIterator n(m_board.Const().Nbs(p)); n; ++n)
                    if (unvisited.test(*n))
                    {
                        unvisited.reset(*n);
                        queue.push_back(*n);
                    }
            }
            components.push_back(component);
        }
        const size_t fixed = components.size();
        std::fill(m_vertexOf, m_vertexOf + BITSETSIZE, -1);
        for (BitsetIterator p(own); p; ++p)
            m_vertexOf[*p] = componentOf[*p];
        for (BitsetIterator p(carrier); p; ++p)
        {
            m_vertexOf[*p] = static_cast<int>(fixed + m_playable.size());
            m_playable.push_back(*p);
        }
        m_source = static_cast<int>(fixed + m_playable.size());
        m_target = m_source + 1;
        m_edges.resize(static_cast<size_t>(m_target + 1));
        m_cells.resize(m_edges.size(), 0);
        for (size_t i = 0; i < m_playable.size(); ++i)
        {
            const int x = static_cast<int>(fixed + i);
            m_cells[x] = Mask(1) << i;
            m_all |= m_cells[x];
            for (BoardIterator n(m_board.Const().Nbs(m_playable[i])); n; ++n)
                if (carrier.test(*n))
                    AddEdge(x, m_vertexOf[*n]);
                else if (own.test(*n))
                    AddEdge(x, componentOf[*n]);
        }
        for (size_t i = 0; i < fixed; ++i)
        {
            if ((components[i] & sources).any())
                AddEdge(m_source, static_cast<int>(i));
            if ((components[i] & targets).any())
                AddEdge(m_target, static_cast<int>(i));
        }
        for (std::vector<int>& edges : m_edges)
        {
            std::sort(edges.begin(), edges.end());
            edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
        }
        m_priority.resize(m_playable.size(), 0);
        for (size_t i = 0; i < m_playable.size(); ++i)
            m_priority[i] = static_cast<int>(m_edges[fixed + i].size());
    }

    Mask Cells(const bitset_t& cells) const
    {
        Mask result = 0;
        for (size_t i = 0; i < m_playable.size(); ++i)
            if (cells.test(m_playable[i]))
                result |= Mask(1) << i;
        return result;
    }

    void CompilePatterns(const bitset_t& carrier,
                         const std::string& excludedPattern, bool useLocalPatterns)
    {
        const bitset_t allowed = m_board.GetColor(m_winner) | carrier;
        for (const VCPattern& pattern : VCPattern::GetPatterns(
                 m_board.Width(), m_board.Height(), m_winner))
        {
            const bitset_t required = pattern.MustHave();
            const bitset_t available = pattern.NotOpponent();
            if (pattern.Name() == excludedPattern
                || (pattern.IsLocal() && !useLocalPatterns)
                || (required - allowed).any() || (available - allowed).any()
                || !allowed.test(pattern.Endpoint(0))
                || !allowed.test(pattern.Endpoint(1)))
                continue;
            // Endpoints are assumed friendly. Test only interior premises.
            m_patterns.push_back({m_vertexOf[pattern.Endpoint(0)],
                                  m_vertexOf[pattern.Endpoint(1)],
                                  Cells(required)
                                      & ~m_cells[m_vertexOf[pattern.Endpoint(0)]]
                                      & ~m_cells[m_vertexOf[pattern.Endpoint(1)]],
                                  Cells(available)});
        }
    }

    bool Connected(Mask allowed) const
    {
        std::vector<bool> reached(m_edges.size(), false);
        std::vector<int> queue(1, m_source);
        reached[m_source] = true;
        for (size_t i = 0; i < queue.size(); ++i)
        {
            const int x = queue[i];
            if (x == m_target)
                return true;
            for (int y : m_edges[x])
                if (!reached[y] && (!m_cells[y] || (allowed & m_cells[y])))
                {
                    reached[y] = true;
                    queue.push_back(y);
                }
        }
        return false;
    }

    GoalGraph RootGoalGraph() const
    {
        DisjointSets sets(m_edges.size());
        for (size_t x = 0; x < m_edges.size(); ++x)
            if (!m_cells[x])
                for (int y : m_edges[x])
                    if (!m_cells[y])
                        sets.Join(static_cast<int>(x), y);
        const size_t source = m_playable.size(), target = source + 1;
        GoalGraph graph(target + 1), ports(m_edges.size());
        for (size_t x = 0; x < m_edges.size(); ++x)
            if (m_cells[x])
            {
                const size_t index = First(m_cells[x]);
                for (int y : m_edges[x])
                    if (m_cells[y])
                        graph[index].set(First(m_cells[y]));
            }
            else
            {
                bitset_t& adjacent = ports[sets.Find(static_cast<int>(x))];
                if (static_cast<int>(x) == m_source)
                    adjacent.set(source);
                if (static_cast<int>(x) == m_target)
                    adjacent.set(target);
                for (int y : m_edges[x])
                    if (m_cells[y])
                        adjacent.set(First(m_cells[y]));
            }
        for (const bitset_t& adjacent : ports)
            for (BitsetIterator vertex(adjacent); vertex; ++vertex)
            {
                graph[*vertex] |= adjacent;
                graph[*vertex].reset(*vertex);
            }
        NormalizeGoals(graph, source, target);
        return graph;
    }

    void ReduceNeutralPairs(Mask& owned, Mask& blocked)
    {
        GoalGraph graph = RootGoalGraph();
        const size_t source = m_playable.size(), target = source + 1;
        bool reduced = true;
        while (reduced && !graph[source].test(target)
               && GraphConnected(graph, source, target))
        {
            reduced = false;
            const Mask free = m_all & ~(owned | blocked);
            for (size_t first = 0; first < m_playable.size() && !reduced; ++first)
                if ((free & (Mask(1) << first)) && !Simplicial(graph, first))
                    for (size_t second = first + 1;
                         second < m_playable.size(); ++second)
                        if ((free & (Mask(1) << second))
                            && !Simplicial(graph, second))
                        {
                            GoalGraph a = MixedWorld(graph, first, second,
                                                     source, target);
                            const GoalGraph b = MixedWorld(graph, second, first,
                                                          source, target);
                            if (a != b)
                                continue;
                            // Either split of the pair leaves the same
                            // labeled graph on the remaining cells.
                            owned |= Mask(1) << first;
                            blocked |= Mask(1) << second;
                            graph.swap(a);
                            ++m_neutralPairs;
                            reduced = true;
                            break;
                        }
        }
    }

    void GoalConnections(Mask owned, Mask blocked, bool makerToPlay,
                         std::vector<Mask>& full, std::vector<Semi>& semi,
                         Mask& relevant, Mask& preferred, Mask& neutral)
    {
        DisjointSets sets(m_edges.size());
        for (size_t x = 0; x < m_edges.size(); ++x)
            if (!m_cells[x] || (owned & m_cells[x]))
                for (int y : m_edges[x])
                    if (!m_cells[y] || (owned & m_cells[y]))
                        sets.Join(static_cast<int>(x), y);
        std::vector<int> indices(m_edges.size(), -1);
        std::vector<Mask> cells;
        for (size_t x = 0; x < m_edges.size(); ++x)
            if (!(blocked & m_cells[x]))
            {
                const int root = sets.Find(static_cast<int>(x));
                if (indices[root] == -1)
                {
                    indices[root] = static_cast<int>(cells.size());
                    cells.push_back((m_cells[x] & owned) ? 0 : m_cells[x]);
                }
                indices[x] = indices[root];
            }
        std::vector<std::vector<int>> edges(cells.size());
        for (size_t x = 0; x < m_edges.size(); ++x)
            if (!(blocked & m_cells[x]))
                for (int y : m_edges[x])
                    if (!(blocked & m_cells[y]) && indices[x] != indices[y])
                        edges[indices[x]].push_back(indices[y]);
        for (std::vector<int>& adjacent : edges)
        {
            std::sort(adjacent.begin(), adjacent.end());
            adjacent.erase(std::unique(adjacent.begin(), adjacent.end()), adjacent.end());
        }
        // Contract friendly paths while keeping the groups as pattern endpoints.
        for (size_t x = 0; x < cells.size(); ++x)
            if (!cells[x])
            {
                const std::vector<int> adjacent = edges[x];
                for (int y : adjacent)
                    for (int z : adjacent)
                        if (y != z)
                            edges[y].push_back(z);
            }
        for (std::vector<int>& adjacent : edges)
        {
            std::sort(adjacent.begin(), adjacent.end());
            adjacent.erase(std::unique(adjacent.begin(), adjacent.end()), adjacent.end());
        }

        // A simplicial vertex can be bypassed through its neighbor clique.
        std::vector<bool> alive(cells.size(), true);
        std::vector<bitset_t> graphNeighbors(cells.size());
        bitset_t active;
        const int source = indices[m_source], target = indices[m_target];
        for (size_t x = 0; x < cells.size(); ++x)
        {
            active.set(x);
            for (int y : edges[x])
                graphNeighbors[x].set(y);
        }
        bool removed = true;
        while (removed)
        {
            removed = false;
            for (size_t x = 0; x < cells.size(); ++x)
            {
                if (!alive[x] || static_cast<int>(x) == source
                    || static_cast<int>(x) == target)
                    continue;
                const bitset_t adjacent = graphNeighbors[x] & active;
                bool redundant = adjacent.count() <= 1;
                if (!redundant && cells[x])
                {
                    redundant = true;
                    for (BitsetIterator y(adjacent); y; ++y)
                    {
                        bitset_t missing = adjacent - graphNeighbors[*y];
                        missing.reset(*y);
                        if (missing.any())
                        {
                            redundant = false;
                            break;
                        }
                    }
                }
                if (redundant)
                {
                    alive[x] = false;
                    active.reset(x);
                    removed = true;
                }
            }
        }
        relevant = 0;
        for (size_t x = 0; x < cells.size(); ++x)
            if (alive[x])
                relevant |= cells[x];
        preferred = relevant;
        std::vector<bitset_t> neighbors(cells.size());
        for (size_t x = 0; x < cells.size(); ++x)
            if (alive[x])
                for (int y : edges[x])
                    if (alive[y])
                        neighbors[x].set(y);
        for (size_t x = 0; x < cells.size(); ++x)
            if (alive[x] && cells[x])
                for (size_t y = 0; y < cells.size(); ++y)
                    if (x != y && alive[y] && cells[y])
                    {
                        bitset_t first = neighbors[x], second = neighbors[y];
                        first.reset(y);
                        second.reset(x);
                        if (first == second)
                        {
                            neutral = cells[x] | cells[y];
                            return;
                        }
                        if ((first - second).none()
                            && ((second - first).any() || x > y))
                        {
                            preferred &= ~cells[x];
                            break;
                        }
                    }
        if (preferred == 0)
            preferred = relevant;
        if (cells.size() > 256)
            return;

        std::vector<InitialConnection> initial;
        for (const PatternConnection& pattern : m_patterns)
            if (!(pattern.required & blocked) && !(pattern.carrier & blocked)
                && !(m_cells[pattern.first] & blocked)
                && !(m_cells[pattern.second] & blocked))
            {
                const Mask missing = pattern.required & ~owned;
                if (Count(missing) > 1)
                    continue;
                const int first = indices[pattern.first];
                const int second = indices[pattern.second];
                initial.push_back({first, second,
                    (pattern.carrier & ~owned & ~cells[first] & ~cells[second])
                        | missing, missing});
            }
        ConnectionsSearch search(edges, cells, indices[m_source],
                                 indices[m_target], initial, makerToPlay, m_usePairing,
                                 m_hsearchWork, m_pairedOverlaps);
        search.Run();
        full = search.Goal().full;
        semi = search.Goal().semi;
    }

    Answer Save(const StateKey& key, const Answer& answer)
    {
        if (answer.status != LocalConnection::UNKNOWN)
            m_table.emplace(key, answer);
        return answer;
    }

    Answer PrepareFrontier(Mask owned, Mask blocked, bool makerToPlay,
                           Frontier& frontier)
    {
        if (Connected(owned))
            return Answer(LocalConnection::PROVED, owned);
        if (!Connected(m_all & ~blocked))
            return Answer(LocalConnection::REFUTED, blocked);

        std::vector<Mask> full;
        std::vector<Semi> semi;
        frontier.remaining = m_all & ~(owned | blocked);
        frontier.relevant = frontier.remaining;
        Mask preferred = frontier.remaining;
        GoalConnections(owned, blocked, makerToPlay, full, semi,
                        frontier.relevant, preferred, frontier.neutral);
        if (frontier.neutral)
            return Answer();
        if (!full.empty())
            return Answer(LocalConnection::PROVED, owned | full.front());
        if (makerToPlay && !semi.empty())
            return Answer(LocalConnection::PROVED, owned | semi.front().carrier,
                          semi.front().key);

        frontier.combined = makerToPlay ? blocked : owned;
        if (!makerToPlay)
            for (const Semi& connection : semi)
            {
                const Mask next = frontier.remaining & connection.carrier;
                if (next != frontier.remaining)
                {
                    frontier.combined |= connection.carrier;
                    frontier.remaining = next;
                }
            }
        frontier.omittedDominated = frontier.remaining & frontier.relevant & ~preferred;
        frontier.remaining &= preferred;
        return Answer();
    }

    Answer Search(Mask owned, Mask blocked, bool makerToPlay,
                  Frontier* retained = nullptr, bool shallow = false)
    {
        if (m_nodes == m_budget)
            return Answer();
        ++m_nodes;
        const StateKey key = {owned, blocked};
        const auto previous = m_table.find(key);
        if (previous != m_table.end())
            return previous->second;

        // A sibling may have solved this state since the shallow pass.
        Frontier fresh;
        Frontier& frontier = retained ? *retained : fresh;
        if (!frontier.ready)
        {
            const Answer answer = PrepareFrontier(owned, blocked, makerToPlay, frontier);
            if (answer.status != LocalConnection::UNKNOWN)
                return Save(key, answer);
            frontier.ready = true;
        }
        if (const Mask neutral = frontier.neutral)
        {
            ++m_neutralPairs;
            const Mask first = neutral & -neutral;
            if (shallow)
                frontier.afterNeutral.reset(new Frontier());
            Answer answer = Search(owned | first, blocked | (neutral ^ first),
                                   makerToPlay, frontier.afterNeutral.get(), shallow);
            answer.support |= neutral;
            if (makerToPlay && answer.status == LocalConnection::PROVED
                && !answer.firstMove)
                answer.firstMove = first;
            return Save(key, answer);
        }

        Mask remaining = frontier.remaining;
        Mask combined = frontier.combined;
        const auto covered = [&]()
        {
            const Mask fallback = m_all & ~(makerToPlay ? owned : blocked);
            return Save(key, Answer(makerToPlay ? LocalConnection::REFUTED
                                                : LocalConnection::PROVED,
                                    frontier.omittedDominated ? fallback : combined));
        };
        if (remaining == 0)
            return covered();
        if (shallow)
            return Answer();
        // Try dominated moves for short proofs before pruning them.
        const Mask probeMoves = makerToPlay ? frontier.relevant : remaining;
        std::vector<size_t> moves;
        for (size_t i = 0; i < m_playable.size(); ++i)
            if (probeMoves & (Mask(1) << i))
                moves.push_back(i);
        std::stable_sort(moves.begin(), moves.end(),
            [this](size_t a, size_t b) { return m_priority[a] > m_priority[b]; });

        // A later child can settle an earlier attack without deeper search.
        std::vector<PendingMove> unresolved;
        for (size_t move : moves)
        {
            const Mask bit = Mask(1) << move;
            if (remaining == 0)
                break;
            if (!makerToPlay && !(remaining & bit))
                continue;
            PendingMove pending{move, Frontier()};
            const Answer child = makerToPlay
                ? Search(owned | bit, blocked, false, &pending.frontier, true)
                : Search(owned, blocked | bit, true, &pending.frontier, true);
            if (makerToPlay && child.status == LocalConnection::PROVED)
                return Save(key, Answer(child.status, child.support | bit, bit));
            if (!makerToPlay && child.status == LocalConnection::REFUTED)
                return Save(key, Answer(child.status, child.support | bit));
            if (child.status == LocalConnection::UNKNOWN
                && (!makerToPlay || (remaining & bit)))
                unresolved.push_back(std::move(pending));
            else if (child.status != LocalConnection::UNKNOWN)
            {
                const Mask next = remaining & child.support;
                if (next != remaining)
                {
                    remaining = next;
                    combined |= child.support;
                }
            }
        }
        if (remaining == 0)
            return covered();
        bool unknown = false;
        for (PendingMove& pending : unresolved)
        {
            const Mask bit = Mask(1) << pending.move;
            if (!(remaining & bit))
                continue;
            const Answer child = makerToPlay
                ? Search(owned | bit, blocked, false, &pending.frontier)
                : Search(owned, blocked | bit, true, &pending.frontier);
            if (makerToPlay && child.status == LocalConnection::PROVED)
                return Save(key, Answer(child.status, child.support | bit, bit));
            if (!makerToPlay && child.status == LocalConnection::REFUTED)
                return Save(key, Answer(child.status, child.support | bit));
            if (child.status == LocalConnection::UNKNOWN)
                unknown = true;
            else
            {
                remaining &= child.support;
                combined |= child.support;
            }
        }
        if (remaining == 0)
            return covered();
        if (unknown)
            return Answer();
        return covered();
    }
};

} // namespace

LocalConnection::Result LocalConnection::Solve(
    const StoneBoard& board, HexColor winner, const bitset_t& carrier,
    const bitset_t& sources, const bitset_t& targets, HexColor toPlay,
    size_t nodeBudget, const std::string& excludedPattern, bool usePairing,
    bool useLocalPatterns)
{
    if (carrier.count() > 128 || (carrier - board.GetEmpty()).any()
        || (sources - board.GetColor(winner)).any()
        || (targets - board.GetColor(winner)).any())
        return Result();
    Solver solver(board, winner, carrier, sources, targets, nodeBudget,
                  excludedPattern, usePairing, useLocalPatterns);
    return solver.Run(winner == toPlay);
}
