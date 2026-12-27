//----------------------------------------------------------------------------
/** @file Resistance.cpp

    Resistance/energy calculation based very closely on Six's circuit
    implementation.

    We use the same open source code to solve the linear system that
    Six uses. We actually tried linking with two different external
    linear algebra libraries (GNU Scientific library and
    boost::numeric::ublas) but both fail in some instances that our
    current code handles without complaint.

    These instances seem to include a linear dependence among the rows
    of our G matrix. In this simplest case, this can happen if one
    group's set of connections is a superset of another group's. We
    haven't been able to find a way around this, as any fix seems more
    expensive than worthwhile.

    We also hoped these external libraries would be faster; again,
    this does not appear to be the case. 

    It is possible that a more powerful library like LAPACK would
    address both of these issues, but the hassle of adding this
    external dependency to benzene probably outweighs the gain.    
*/
//----------------------------------------------------------------------------

#include <cmath>

#include "Hex.hpp"
#include "BitsetIterator.hpp"
#include "VCS.hpp"
#include "Resistance.hpp"
#include "Pattern.hpp"
#include "HashedPatternSet.hpp"

#include "lssolve.h"

using namespace benzene;

//----------------------------------------------------------------------------

Resistance::Resistance()
    : m_score(0)
{
}

Resistance::~Resistance()
{
}

//----------------------------------------------------------------------------

void Resistance::Evaluate(const HexBoard& brd)
{
    ConductanceValues values;
    for (BWIterator c; c; ++c)
        ComputeScores(*c, brd.GetGroups(), brd.Cons(*c), values, m_scores[*c]);
    ComputeScore();
}

void Resistance::Evaluate(const HexBoard& brd, 
                          AdjacencyGraph graph[BLACK_AND_WHITE])
{
    ConductanceValues values;
    for (BWIterator c; c; ++c) 
        ComputeScores(*c, brd.GetGroups(), graph[*c], values, m_scores[*c]);
    ComputeScore();
}

void Resistance::Evaluate(const Groups& groups, 
                          AdjacencyGraph graph[BLACK_AND_WHITE])
{
    ConductanceValues values;
    for (BWIterator c; c; ++c) 
        ComputeScores(*c, groups, graph[*c], values, m_scores[*c]);
    ComputeScore();
}

//----------------------------------------------------------------------------

namespace
{
    int ConnectionSize(const AdjacencyGraph& graph, HexPoint a, HexPoint b)
    {
        return graph[a][b];
    }

    int ConnectionSize(const VCS& connections, HexPoint a, HexPoint b)
    {
        return connections.FullExists(a, b)
            ? 1 + static_cast<int>(connections.FullIntersection(a, b).count())
            : 0;
    }

    bitset_t EarlierNeighbors(const AdjacencyGraph&, HexPoint,
                              const bitset_t& earlier)
    {
        return earlier;
    }

    bitset_t EarlierNeighbors(const VCS& connections, HexPoint p,
                              const bitset_t& earlier)
    {
        return earlier & connections.GetFullNbs(p);
    }

    /** Sets all cell scores to an explicitly undefined value. */
    void SetAllToInfinity(const StoneBoard& brd, HexEval* out)
    {
        for (BoardIterator it(brd.Const().Interior()); it; ++it) 
            out[*it] = EVAL_INFINITY;
    }

    /** Returns the conductance between two cells by comparing their
        colors and whether they are connected or not. */
    double Conductance(const StoneBoard& brd, HexColor color, 
                       HexPoint a, HexPoint b, int connected,
                       const ConductanceValues& values)
    {
        if (!connected)
            return values.no_connection;
    
        HexColor ac = brd.GetColor(a);
        HexColor bc = brd.GetColor(b);

        if (ac == EMPTY && bc == EMPTY)
            return values.empty_to_empty / connected;
        
        if (ac == color && bc == color)
            return values.color_to_color / connected;
        
        return values.color_to_empty / connected;
    }
}

template<class Connections>
void Resistance::ComputeScores(HexColor color, const Groups& groups,
                               const Connections& connections,
                               const ConductanceValues& values, 
                               HexEval* out)
{
    const StoneBoard& brd = groups.Board();
    SetAllToInfinity(brd, out);

    const HexColorSet not_other = HexColorSetUtil::ColorOrEmpty(color);
    const HexPoint source = HexPointUtil::colorEdge1(color);
    const HexPoint sink = HexPointUtil::colorEdge2(color);
    const int n = static_cast<int>(groups.NumGroups(not_other) - 1);

    // Compute index that does not contain the sink
    int pointToIndex[BITSETSIZE];
    HexPoint indexToPoint[BITSETSIZE];
    {
        int index = 0;
        for (GroupIterator i(groups, not_other); i; ++i)
        {
            if (i->Captain() == sink)
                continue;
            pointToIndex[i->Captain()] = index;
            indexToPoint[index] = i->Captain();
            index++;
        }
    }

    // Compute conductances between groups
    Mat<double> G(n, n);
    std::vector<double> sinkG(n, 0.0);
    G = 0.0;
    bitset_t earlier;
    for (int i = 0; i < n; ++i)
    {
        HexPoint ip = indexToPoint[i];
        // Captain order preserves the order of floating-point additions.
        const bitset_t peers = values.no_connection == 0.0
            ? EarlierNeighbors(connections, ip, earlier) : earlier;
        for (BitsetIterator it(peers); it; ++it)
        {
            HexPoint jp = *it;
            int j = pointToIndex[jp];
            double c = Conductance(brd, color, ip, jp,
                                   ConnectionSize(connections, ip, jp), values);
            G(i, i) += c;
            G(j, j) += c;
            G(i, j) -= c;
            G(j, i) -= c;                
        }
        double c = Conductance(brd, color, ip, sink,
                               ConnectionSize(connections, ip, sink), values);
        G(i, i) += c;
        sinkG[i] += c;
        earlier.set(ip);
    }

    // Put some current on the source
    Vec<double> I(n);
    I = 0.0;
    I[pointToIndex[source]] = 1.0;

    // Solve for voltages
    const Vec<double>& V = lsSolve(G, I);
    m_resistance[color] = fabs(V[pointToIndex[source]]);

    // Compute energy
    for (int i = 0; i < n; ++i)
    {
        double sum = fabs(sinkG[i] * V[i]);
        for (int j = 0; j < n; ++j)
            sum += fabs(G(j, i) * (V[i] - V[j]));
        out[indexToPoint[i]] = sum;
    }
}

void Resistance::ComputeScore()
{
    double r = m_resistance[WHITE] / m_resistance[BLACK];
    m_score = log(r);
}

double Resistance::Resist(HexColor color) const
{
    return log(m_resistance[color]);
}

//---------------------------------------------------------------------------
// AdjacencyGraph computations

namespace
{

/** Computes a AdjacencyGraph for color on the given board. */
void AddAdjacent(HexColor color, const HexBoard& brd,
                 AdjacencyGraph& graph)
{
    const StoneBoard& bd = brd.GetPosition();
    for (BoardIterator x(brd.Const().EdgesAndInterior()); x; ++x)
    {
        if (bd.GetColor(*x) == !color)
            continue;
        for (BoardIterator y(brd.Const().EdgesAndInterior()); *y!=*x; ++y) 
        {
            if (bd.GetColor(*y) == !color)
                continue;
            HexPoint cx = brd.GetGroups().CaptainOf(*x);
            HexPoint cy = brd.GetGroups().CaptainOf(*y);
            int size = 0;
            if (cx == cy)
                size = 1;
            else if (brd.Cons(color).FullExists(cx, cy))
                size = 1 + (int)brd.Cons(color)
                    .FullIntersection(cx, cy).count();
            if (size)
            {
                graph[*x][*y] = size;
                graph[*y][*x] = size;
            }
        }
    }
}

} // annonymous namespace

void ResistanceUtil::AddAdjacencies(const HexBoard& brd,
                                    AdjacencyGraph graph[BLACK_AND_WHITE])
{
    for (BWIterator c; c; ++c) 
        AddAdjacent(*c, brd, graph[*c]);
}
//----------------------------------------------------------------------------
