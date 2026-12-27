//----------------------------------------------------------------------------
/** @file VCPattern.cpp */
//----------------------------------------------------------------------------

#include <algorithm>
#include <utility>

#include "BitsetIterator.hpp"
#include "BoardUtil.hpp"
#include "Misc.hpp"
#include "StoneBoard.hpp"
#include "VCPattern.hpp"

using namespace benzene;

//----------------------------------------------------------------------------

/** Tools for constructing patterns. */
namespace
{

/** The start/end of a ladder pattern. */
struct BuilderPattern
{
    std::string name;
    bitset_t black, empty;
    HexPoint endpoint;
    int height;
    bool local;
    
    BuilderPattern(const std::string& n, const bitset_t& b,
                   const bitset_t& em, HexPoint e, int h, bool l)
        : name(n), black(b), empty(em), endpoint(e), height(h), local(l)
    { };
};

/** Shifts a BuilderPattern in the given direction. Returns true
    if pattern remains inside the board, false otherwise. */
bool ShiftBuilderPattern(BuilderPattern& pat, HexDirection dir,
                         const StoneBoard& brd)
{
    bitset_t black, empty, bad;
    HexPoint endpoint = BoardUtil::PointInDir(brd.Const(), pat.endpoint, dir);
    if (!BoardUtil::ShiftBitset(brd.Const(), pat.black, dir, black)) 
        return false;
    if (!BoardUtil::ShiftBitset(brd.Const(), pat.empty, dir, empty)) 
        return false;
    pat = BuilderPattern(pat.name, black, empty, endpoint, pat.height, pat.local);
    return true;
}

//---------------------------------------------------------------------------

/** Rotates pattern on given board. */
VCPattern RotatePattern(const VCPattern& pat, const StoneBoard& brd)
{
    HexPoint endpoint1 = BoardUtil::Rotate(brd.Const(), pat.Endpoint(0));
    HexPoint endpoint2 = BoardUtil::Rotate(brd.Const(), pat.Endpoint(1));
    bitset_t must = BoardUtil::Rotate(brd.Const(), pat.MustHave());
    bitset_t oppt = BoardUtil::Rotate(brd.Const(), pat.NotOpponent());
    return VCPattern(pat.Name(), endpoint1, endpoint2, must, oppt, pat.IsLocal());
}

/** Mirrors pattern on given board. */
VCPattern MirrorPattern(const VCPattern& pat, const ConstBoard& brd)
{
    HexPoint endpoint1 = BoardUtil::Mirror(brd, pat.Endpoint(0));
    HexPoint endpoint2 = BoardUtil::Mirror(brd, pat.Endpoint(1));
    bitset_t must = BoardUtil::Mirror(brd, pat.MustHave());
    bitset_t oppt = BoardUtil::Mirror(brd, pat.NotOpponent());
    return VCPattern(pat.Name(), endpoint1, endpoint2, must, oppt, pat.IsLocal());
}

/** Applies the reverse-mapping; used to reverse the direction of
    ladder vcs. Returns INVALID_POINT if this point would be reversed
    off the board. */
HexPoint ReversePoint(HexPoint point, const StoneBoard& brd, bool horizontal)
{
    if (HexPointUtil::isEdge(point)) 
        return point;
    int x, y;
    HexPointUtil::pointToCoords(point, x, y);
    const int column = (brd.Width() - 1 - x) + (brd.Height() - 1 - y);
    if (column >= (horizontal ? brd.Height() : brd.Width()))
        return INVALID_POINT;
    return horizontal ? HexPointUtil::coordsToPoint(x, column)
                      : HexPointUtil::coordsToPoint(column, y);
}

/** Reverses bitset using ReversePoint(). Returns true if all points
    were reversed successfully, false otherwise. */
bool ReverseBitset(const bitset_t& bs, const StoneBoard& brd,
                   bitset_t& out, bool horizontal)
{
    out.reset();
    for (BitsetIterator p(bs); p; ++p) 
    {
        HexPoint rp = ReversePoint(*p, brd, horizontal);
        if (rp == INVALID_POINT) 
            return false;
        out.set(rp);
    }
    return true;
}

/** Reverses a pattern situated in the bottom left corner. */
bool ReversePattern(VCPattern& pat, const StoneBoard& brd, bool horizontal)
{
    do 
    {
        bitset_t must, oppt, badp;
        if (ReverseBitset(pat.MustHave(), brd, must, horizontal)
            && ReverseBitset(pat.NotOpponent(), brd, oppt, horizontal))
        {
            HexPoint endpoint1 = ReversePoint(pat.Endpoint(0), brd, horizontal);
            HexPoint endpoint2 = ReversePoint(pat.Endpoint(1), brd, horizontal);
            pat = VCPattern(pat.Name(), endpoint1, endpoint2, must, oppt,
                            pat.IsLocal());
            return true;
        }
    } while (pat.ShiftPattern(horizontal ? DIR_SOUTH : DIR_EAST, brd));
    return false;
}

//---------------------------------------------------------------------------

/** Rotations preserve the placement count but can change the stride. */
struct PatternRun
{
    VCPattern pattern;
    int direction;
    int count;

    PatternRun(const VCPattern& p, const StoneBoard& board,
               int dir, bool horizontal)
        : pattern(p), direction(dir), count(horizontal ? board.Height() : board.Width())
    {
        if (direction < 0)
            ReversePattern(pattern, board, horizontal);
        for (BitsetIterator cell(pattern.MustHave() | pattern.NotOpponent());
             cell; ++cell)
        {
            int x, y;
            HexPointUtil::pointToCoords(*cell, x, y);
            const int col = horizontal ? y : x;
            const int span = horizontal ? board.Height() : board.Width();
            count = std::min(count, direction > 0 ? span - col : col + 1);
        }
    }
};

/** The run length prevents shifted masks from wrapping across an edge. */
void AddTranslations(const VCPattern& pattern, int count, int stride,
                     VCPatternSet& out)
{
    const bitset_t must = pattern.MustHave();
    const bitset_t open = pattern.NotOpponent();
    for (int i = 0; i < count; ++i)
    {
        const int offset = i * stride;
        auto endpoint = [offset](HexPoint p) {
            return HexPointUtil::isEdge(p) ? p : static_cast<HexPoint>(p + offset);
        };
        out.emplace_back(pattern.Name(), endpoint(pattern.Endpoint(0)),
                         endpoint(pattern.Endpoint(1)),
                         offset > 0 ? must << offset : must >> -offset,
                         offset > 0 ? open << offset : open >> -offset,
                         pattern.IsLocal());
    }
}

} // anonymous namespace

//----------------------------------------------------------------------------

VCPattern::VCPatternSetMap& VCPattern::GetConstructed(HexColor color)
{
    static GlobalData data;
    return data.constructed[color];
}

const VCPatternSet& 
VCPattern::GetPatterns(int width, int height, HexColor color)
{
    const auto key = std::make_pair(width, height);
    const VCPatternSetMap& table = GetConstructed(color);
    auto found = table.find(key);
    if (found != table.end())
        return found->second;
    if (color == BLACK)
        CreatePatterns(width, height, color);
    else
        CreatePatterns(height, width, color);
    return table.at(key);
}

VCPattern::VCPatternChecksMap& VCPattern::GetConstructedChecks(HexColor color)
{
    static VCPatternChecksMap checks[BLACK_AND_WHITE];
    return checks[color];
}

const VCPatternChecks& VCPattern::GetChecks(int width, int height, HexColor color)
{
    const auto key = std::make_pair(width, height);
    const VCPatternChecksMap& table = GetConstructedChecks(color);
    auto found = table.find(key);
    if (found != table.end())
        return found->second;
    GetPatterns(width, height, color);
    return table.at(key);
}

void VCPattern::CreatePatterns(int width, int height, HexColor requested)
{
    LogFine() << "VCPattern::CreatePatterns(" 
              << width << ", " << height << ")\n";
    // Place South-facing rows directly to avoid allocating a transposed board.
    const bool horizontal = width != height && requested == WHITE;
    const HexPoint edge = horizontal ? EAST : SOUTH;
    const HexDirection along = horizontal ? DIR_SOUTH : DIR_EAST;
    const auto point = [horizontal](int x, int y) {
        return horizontal ? HexPointUtil::coordsToPoint(y, x)
                          : HexPointUtil::coordsToPoint(x, y);
    };
    StoneBoard sb(horizontal ? height : width, horizontal ? width : height);
    std::stringstream fin;
    struct PatternFile
    {
        const char* name;
        bool local;
    };
    const PatternFile patternFiles[] = {
        { "vc-patterns.txt", false },
        { "edge-template-vc-patterns.txt", false },
        { "local-connection-patterns.txt", true }
    };
    std::vector<std::pair<std::streamoff, bool> > sourceStarts;
    for (std::size_t i = 0; i < sizeof(patternFiles) / sizeof(patternFiles[0]);
         ++i)
    {
        std::ifstream source;
        try {
            std::string file = MiscUtil::OpenFile(patternFiles[i].name, source);
            LogConfig() << "VCPattern: loading pattern templates from '"
                        << file << "'.\n";
            sourceStarts.push_back(std::make_pair(
                static_cast<std::streamoff>(fin.tellp()), patternFiles[i].local));
            fin << source.rdbuf() << "\n\n";
        }
        catch (BenzeneException& e) {
            throw BenzeneException() << "VCPattern: " << e.what();
        }
    }
    std::vector<BuilderPattern> start, end;
    std::vector<VCPattern> complete;
    int numConstructed = 0;
    int numComplete = 0;
    std::size_t sourceIndex = 0;
    std::string line;
    while (true) 
    {
        int patternHeight;
        std::string tmp, name, type;
        std::vector<std::string> carrier;
        std::istringstream is;
        bool foundHeader = false;
        std::streamoff headerPosition = 0;
        while (true)
        {
            headerPosition = static_cast<std::streamoff>(fin.tellg());
            if (!getline(fin, line))
                break;
            std::string::size_type first = line.find_first_not_of(" \t");
            if (first != std::string::npos && line[first] != '#')
            {
                foundHeader = true;
                break;
            }
        }
        if (!foundHeader)
            break;
        while (sourceIndex + 1 < sourceStarts.size()
               && headerPosition >= sourceStarts[sourceIndex + 1].first)
            ++sourceIndex;
        const bool local = sourceStarts[sourceIndex].second;
        is.str(line);
        is >> tmp >> name;
        if (tmp != "name" || name.empty())
            throw BenzeneException("Malformed VC pattern name: " + line);
        is.clear();
        
        if (!getline(fin, line))
            throw BenzeneException("Missing type for VC pattern " + name);
        is.str(line);
        is >> tmp >> type;
        if (tmp != "type")
            throw BenzeneException("Malformed type for VC pattern " + name);
        is.clear();

        if (!getline(fin, line))
            throw BenzeneException("Missing height for VC pattern " + name);
        is.str(line);
        is >> tmp;
        is >> patternHeight;
        if (tmp != "height" || !is)
            throw BenzeneException("Malformed height for VC pattern " + name);
        is.clear();

        while (true) 
        {
            if (!getline(fin, line) || line.empty())
                break;
            carrier.push_back(line);
        }
        if (carrier.empty())
            throw BenzeneException("Empty carrier for VC pattern " + name);
        if (patternHeight != -1 && patternHeight > (int)carrier.size())
            throw BenzeneException("Invalid height for VC pattern " + name);

        // abort if pattern too large for board
        if ((int)carrier.size() > height) 
            continue;
        
        int row = height - 1;
        int numcol = -1;
        HexPoint endpoint = edge;
        bitset_t black, empty;
        bool patternFits = true;
        for (int i = static_cast<int>(carrier.size() - 1); i >= 0; --i) 
        {
            is.clear();
            is.str(carrier[i]);

            std::string sym;
            int col = 0;
            while (is >> sym) 
            {
                if (col >= width) 
                {
                    patternFits = false;
                    break;
                }
                HexPoint p = point(col, row);
                if (sym == "*")
                    empty.set(p);
                else if (sym == "E")
                {
                    if (endpoint != edge)
                        throw BenzeneException("Multiple endpoints in VC pattern "
                                               + name);
                    endpoint = p;
                    empty.set(p);
                }
                else if (sym == "B")
                    black.set(p);
                else if (sym != ".")
                    throw BenzeneException("Invalid symbol in VC pattern "
                                           + name + ": " + sym);
                col++;
            }
            if (!patternFits)
                break;
            if (numcol == -1) 
                numcol = col;
            if (numcol != col)
                throw BenzeneException("Unequal row widths in VC pattern "
                                       + name);
            row--;
        }

        // abort if pattern too large for board 
        if (!patternFits)
            continue;

        if (type == "complete") 
        {
            if (endpoint == edge)
                throw BenzeneException("Complete pattern with no endpoint: "
                                       + name);
            numComplete++;
            VCPattern pat(name, endpoint, edge, black, empty, local);
            complete.push_back(pat);
        } 
        else if (type == "start") 
        {
            if (endpoint == edge)
                throw BenzeneException("Start pattern with no endpoint!");
            start.push_back(BuilderPattern(name, black, empty, endpoint,
                                           patternHeight, local));
        } 
        else if (type == "end") 
        {
            end.push_back(BuilderPattern(name, black, empty, endpoint,
                                         patternHeight, local));
        }
        else
        {
            throw BenzeneException("Unknown type for VC pattern " + name
                                   + ": " + type);
        }
    }
    // Build ladder patterns by combining start and end patterns
    LogFine() << "Combining start(" << start.size()
              << ") and end(" << end.size() << ")...\n";

    for (std::size_t s = 0; s < start.size(); ++s) 
    {
        const BuilderPattern& st = start[s];
        for (std::size_t e = 0; e < end.size(); ++e) 
        {
            const BuilderPattern& en = end[e];
            if (en.height < st.height) 
                continue;
            // Shift end pattern until it does not hit start pattern
            sb.StartNewGame();
            BuilderPattern bp(en);
            int col = 0;
            bool onBoard = true;
            while (onBoard) 
            {
		if (((bp.empty|bp.black) & (st.empty|st.black)).none()) 
                    break;
                onBoard = ShiftBuilderPattern(bp, along, sb);
                col++;
            }
            if (!onBoard) 
                continue;

            int startCol = col;
            while (onBoard) 
            {
                bitset_t empty = st.empty | bp.empty;
                bitset_t black = st.black | bp.black;
                for (int i = startCol; i < col; ++i) 
                {
                    for (int j = 0; j < st.height; ++j) 
                    {
                        HexPoint p 
                            = point(i, height-1-j);
                        empty.set(p);
                    }
                }
                // No point creating a pattern with adjacent
                // endpoints, since the add will always fail.
                if (!sb.Const().Adjacent(st.endpoint, bp.endpoint))
                {
                    VCPattern pat(st.name + "+" + bp.name,
                                  st.endpoint, bp.endpoint, black, empty,
                                  st.local || bp.local);
                    complete.push_back(pat);
                    numConstructed++;
                }
                onBoard = ShiftBuilderPattern(bp, along, sb);
                col++;
            }
        }
    }
    LogFine() << "Constructed " << numConstructed << ".\n" 
	      << "Parsed " << numComplete << " complete.\n";
    LogFine() << "Translating, rotating, mirroring...\n";
    std::vector<PatternRun> runs;
    runs.reserve(2 * complete.size());
    std::size_t count = 0;
    for (const VCPattern& pattern : complete)
        for (int dir : {1, -1})
        {
            runs.emplace_back(pattern, sb, dir, horizontal);
            count += 2 * runs.back().count;
        }
    LogFine() << count << " total patterns\n";

    for (BWIterator color; color; ++color)
    {
        if (width != height && *color != requested)
            continue;
        const bool mirror = width == height && *color == WHITE;
        const auto key = std::make_pair(sb.Width(), sb.Height());
        VCPatternSet out;
        out.reserve(count);
        for (const PatternRun& run : runs)
        {
            const VCPattern pattern = mirror
                ? MirrorPattern(run.pattern, sb.Const()) : run.pattern;
            const int stride = run.direction * (*color == WHITE ? MAX_WIDTH : 1);
            AddTranslations(pattern, run.count, stride, out);
            AddTranslations(RotatePattern(pattern, sb), run.count, -stride, out);
        }

        VCPatternChecks& checks = GetConstructedChecks(*color)[key];
        checks.reserve(out.size());
        for (const VCPattern& pattern : out)
        {
            bitset_t required = pattern.MustHave();
            const HexPoint anchor = required.any()
                ? static_cast<HexPoint>(required._Find_first())
                : INVALID_POINT;
            if (anchor != INVALID_POINT)
                required.reset(anchor);
            const HexPoint second_anchor = required.any()
                ? static_cast<HexPoint>(required._Find_first())
                : INVALID_POINT;
            checks.push_back({pattern.Endpoint(0), pattern.Endpoint(1),
                              anchor, second_anchor, pattern.IsLocal()});
        }
        GetConstructed(*color)[key] = std::move(out);
    }
    LogFine() << "Done.\n";
}

//----------------------------------------------------------------------------

VCPattern::VCPattern(const std::string& name, HexPoint end1, HexPoint end2,
                     const bitset_t& must_have, const bitset_t& not_oppt,
                     bool local)
    : m_must_have(must_have), 
      m_not_oppt(not_oppt), 
      m_end1(end1), 
      m_end2(end2),
      m_name(name), m_local(local)
{
}

VCPattern::~VCPattern()
{
}

//----------------------------------------------------------------------------

bool VCPattern::Matches(const bitset_t& own, const bitset_t& opponent) const
{
    return ((m_not_oppt & opponent).none()
            && BitsetUtil::IsSubsetOf(m_must_have, own));
}

//----------------------------------------------------------------------------

bool VCPattern::ShiftPattern(HexDirection dir, const StoneBoard& brd)
{
    bitset_t must, oppt, bad;
    if (!BoardUtil::ShiftBitset(brd.Const(), MustHave(), dir, must)) 
        return false;
    if (!BoardUtil::ShiftBitset(brd.Const(), NotOpponent(), dir, oppt)) 
        return false;
    HexPoint endpoint1 = BoardUtil::PointInDir(brd.Const(), Endpoint(0), dir);
    HexPoint endpoint2 = BoardUtil::PointInDir(brd.Const(), Endpoint(1), dir);
    m_end1 = endpoint1;
    m_end2 = endpoint2;
    m_must_have = must;
    m_not_oppt = oppt;
    return true;
}

//----------------------------------------------------------------------------
