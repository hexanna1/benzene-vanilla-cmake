//----------------------------------------------------------------------------
/** @file DfpnCommands.cpp */
//----------------------------------------------------------------------------

#include "SgSystem.h"
#include "SgGameReader.h"
#include "SgNode.h"

#include "BitsetIterator.hpp"
#include "EndgameUtil.hpp"
#include "EdgeCuts.hpp"
#include "DfpnCommands.hpp"
#include "LocalConnection.hpp"
#include "PortGame.hpp"
#include "VCPattern.hpp"

#include <sstream>
#include <functional>
#include <set>

using namespace benzene;
using namespace boost::posix_time;

//----------------------------------------------------------------------------

DfpnCommands::DfpnCommands(Game& game, HexEnvironment& env,
                           DfpnSolver& solver,
                           boost::scoped_ptr<DfpnHashTable>& tt,
                           boost::scoped_ptr<DfpnDB>& db,
                           DfpnStates& positions)
    : m_game(game), 
      m_env(env),
      m_solver(solver),
      m_tt(tt),
      m_ttSize(1 << 21), // TT with 2^21 entries
      m_db(db),
      m_positions(positions)
{
}

void DfpnCommands::EnsureTT()
{
    if (!m_tt && m_ttSize > 0)
        m_tt.reset(new DfpnHashTable(m_ttSize));
}

void DfpnCommands::Register(GtpEngine& e)
{
    Register(e, "param_dfpn", &DfpnCommands::CmdParam);
    Register(e, "param_dfpn_db", &DfpnCommands::CmdParamSolverDB);
    Register(e, "dfpn-clear-tt", &DfpnCommands::CmdClearTT);
    Register(e, "dfpn-get-bounds", &DfpnCommands::CmdGetBounds);
    Register(e, "dfpn-get-children", &DfpnCommands::CmdGetChildren);
    Register(e, "dfpn-get-state", &DfpnCommands::CmdGetState);    
    Register(e, "dfpn-get-proof", &DfpnCommands::CmdGetProof);
    Register(e, "dfpn-get-work", &DfpnCommands::CmdGetWork);
    Register(e, "dfpn-get-pv", &DfpnCommands::CmdGetPV);
    Register(e, "dfpn-get-frontier", &DfpnCommands::CmdGetFrontier);
    Register(e, "dfpn-get-strategy", &DfpnCommands::CmdGetStrategy);
    Register(e, "dfpn-solve-state", &DfpnCommands::CmdSolveState);
    Register(e, "local-connect", &DfpnCommands::CmdLocalConnect);
    Register(e, "local-patterns", &DfpnCommands::CmdLocalPatterns);
    Register(e, "dfpn-prove-decomposition", &DfpnCommands::CmdProveDecomposition);
    Register(e, "dfpn-prove-wired-decomposition", &DfpnCommands::CmdProveWiredDecomposition);
    Register(e, "dfpn-solve-ports", &DfpnCommands::CmdSolvePorts);
    Register(e, "dfpn-port-moves", &DfpnCommands::CmdPortMoves);
    Register(e, "dfpn-prove-port-connection", &DfpnCommands::CmdProvePortConnection);
    Register(e, "dfpn-edge-captures", &DfpnCommands::CmdEdgeCaptures);
    Register(e, "dfpn-edge-cuts", &DfpnCommands::CmdEdgeCuts);
    Register(e, "dfpn-edge-settlements", &DfpnCommands::CmdEdgeSettlements);
    Register(e, "dfpn-try-cut", &DfpnCommands::CmdTryCut);
    Register(e, "dfpn-promote-child", &DfpnCommands::CmdPromoteChild);
    Register(e, "dfpn-edge-pairs", &DfpnCommands::CmdEdgePairs);
    Register(e, "dfpn-defer-pair", &DfpnCommands::CmdDeferPair);
    Register(e, "dfpn-solver-find-winning", &DfpnCommands::CmdFindWinning);
    Register(e, "dfpn-set-order", &DfpnCommands::CmdMoveOrder);
    Register(e, "dfpn-set-strategy", &DfpnCommands::CmdStrategy);
    Register(e, "dfpn-claims", &DfpnCommands::CmdClaims);
    Register(e, "dfpn-open-db", &DfpnCommands::CmdOpenDB);
    Register(e, "dfpn-close-db", &DfpnCommands::CmdCloseDB);
    Register(e, "dfpn-merge-db", &DfpnCommands::CmdMergeDB);
    Register(e, "dfpn-dump-db", &DfpnCommands::CmdDumpDB);
    Register(e, "dfpn-restore-db", &DfpnCommands::CmdRestoreDB);
    Register(e, "dfpn-dump-tt", &DfpnCommands::CmdDumpTT);
    Register(e, "dfpn-restore-tt", &DfpnCommands::CmdRestoreTT);
    Register(e, "dfpn-db-stat", &DfpnCommands::CmdDBStat);
    Register(e, "dfpn-evaluation-info", &DfpnCommands::CmdEvaluationInfo);
}

/** Sets a move order for the state reached along a path from this board. */
void DfpnCommands::CmdMoveOrder(HtpCommand& cmd)
{
    SetGuidance(cmd, false);
}

static bitset_t Points(HtpCommand& cmd, std::size_t argument)
{
    bitset_t result;
    std::istringstream input(cmd.ArgToLower(argument));
    std::string token;
    while (std::getline(input, token, ','))
        if (token != "-")
            result.set(HexPointUtil::FromString(token));
    return result;
}

void DfpnCommands::CmdLocalConnect(HtpCommand& cmd)
{
    cmd.CheckNuArg(7);
    const LocalConnection::Result result = LocalConnection::Solve(
        m_game.Board(), HtpUtil::ColorArg(cmd, 0), Points(cmd, 4),
        Points(cmd, 2), Points(cmd, 3), HtpUtil::ColorArg(cmd, 1),
        cmd.Arg<std::size_t>(5), m_env.buildParam.disabled_pattern,
        cmd.Arg<bool>(6), m_env.buildParam.use_local_patterns);
    LogInfo() << "Local connection: " << result.nodes << " nodes, "
              << result.hsearchWork << " Hsearch operations, "
              << result.pairedOverlaps << " compatible pair overlaps, "
              << result.neutralPairs << " neutral pairs.\n";
    cmd << (result.status == LocalConnection::PROVED ? "proved" :
            result.status == LocalConnection::REFUTED ? "refuted" : "unknown")
        << ' ' << result.nodes << '\n'
        << HexPointUtil::ToString(result.support & m_game.Board().Const().GetCells());
}

void DfpnCommands::CmdProveDecomposition(HtpCommand& cmd)
{
    if (cmd.NuArg() < 6 || (cmd.NuArg() - 3) % 3 != 0)
        throw HtpFailure("expected WINNER TO_PLAY BUDGET [SOURCES TARGETS CARRIER]...");
    std::vector<LocalDecomposition::Contract> contracts;
    for (std::size_t argument = 3; argument < cmd.NuArg(); argument += 3)
    {
        LocalDecomposition::Contract contract;
        contract.sources = Points(cmd, argument);
        contract.targets = Points(cmd, argument + 1);
        contract.carrier = Points(cmd, argument + 2);
        contracts.push_back(contract);
    }
    EnsureTT();
    const LocalDecomposition::Result result = m_solver.ProveDecomposition(
        HexState(m_game.Board(), HtpUtil::ColorArg(cmd, 1)), m_positions,
        HtpUtil::ColorArg(cmd, 0), contracts, cmd.Arg<std::size_t>(2),
        m_env.buildParam.disabled_pattern, m_env.buildParam.use_local_patterns);
    LogInfo() << "Local decomposition: " << result.nodes << " nodes, "
              << result.hsearchWork << " Hsearch operations.\n";
    cmd << (result.proved ? "proved" : "unknown") << ' ' << result.nodes
        << '\n' << HexPointUtil::ToString(
            result.support & m_game.Board().Const().GetCells());
}

void DfpnCommands::CmdProveWiredDecomposition(HtpCommand& cmd)
{
    ProveWiring(cmd, false);
}

static std::vector<bitset_t> ConditionalContacts(HtpCommand& cmd)
{
    if (cmd.NuArg() < 5)
        throw HtpFailure("expected WINNER SOURCES TARGETS PRIVATE PORTS [CONTACTS ...]");
    std::vector<bitset_t> conditional;
    for (std::size_t i = 5; i < cmd.NuArg(); ++i)
        conditional.push_back(Points(cmd, i));
    return conditional;
}

void DfpnCommands::CmdSolvePorts(HtpCommand& cmd)
{
    const auto conditional = ConditionalContacts(cmd);
    const LocalConnection::Result result = PortGame::Solve(
        m_game.Board(), HtpUtil::ColorArg(cmd, 0), Points(cmd, 1),
        Points(cmd, 2), Points(cmd, 3), Points(cmd, 4), conditional);
    cmd << (result.status == LocalConnection::PROVED ? "proved" :
            result.status == LocalConnection::REFUTED ? "refuted" : "unknown")
        << ' ' << result.nodes << '\n'
        << HexPointUtil::ToString(result.support & m_game.Board().Const().GetCells());
}

void DfpnCommands::CmdPortMoves(HtpCommand& cmd)
{
    const auto conditional = ConditionalContacts(cmd);
    const PortGame::Moves result = PortGame::WinningMoves(
        m_game.Board(), HtpUtil::ColorArg(cmd, 0), Points(cmd, 1),
        Points(cmd, 2), Points(cmd, 3), Points(cmd, 4), conditional);
    cmd << (result.complete ? "complete" : "partial") << ' ' << result.nodes
        << '\n' << HexPointUtil::ToString(result.wins);
}

static std::string Csv(const bitset_t& points)
{
    std::string result;
    for (BitsetIterator p(points); p; ++p)
    {
        if (!result.empty()) result += ',';
        result += HexPointUtil::ToString(*p);
    }
    return result.empty() ? "-" : result;
}

static PointSequence Preferences(HtpCommand& cmd, size_t start)
{
    PointSequence moves;
    for (size_t i = start; i < cmd.NuArg(); ++i)
        moves.push_back(HtpUtil::MoveArg(cmd, i));
    return moves;
}

void DfpnCommands::CmdEdgeCuts(HtpCommand& cmd)
{
    const HexColor color = HtpUtil::ColorArg(cmd, 0);
    for (const EdgeCut& cut : EdgeCut::Find(m_game.Board(), color, Preferences(cmd, 1)))
    {
        const char* name = cut.kind == EdgeCut::BRIDGE ? "bridge"
            : cut.kind == EdgeCut::ANCHOR ? "anchor"
            : cut.kind == EdgeCut::BYPASS ? "bypass"
            : cut.kind == EdgeCut::FLANK ? "flank"
            : cut.kind == EdgeCut::CONNECT ? "connect"
            : cut.kind == EdgeCut::PAIR ? "pair" : "rim";
        cmd << '\n' << name << ' '
            << (cut.move == INVALID_POINT ? "-" : HexPointUtil::ToString(cut.move))
            << ' ' << Csv(cut.wiring.privateCells) << ' ' << Csv(cut.wiring.cables)
            << ' ' << Csv(cut.wiring.ports) << ' ' << Csv(cut.omit);
    }
}

void DfpnCommands::CmdEdgeSettlements(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    const HexColor color = HtpUtil::ColorArg(cmd, 0);
    for (const auto& s : EdgeCut::Settlements(m_game.Board(), color))
        cmd << '\n' << HexPointUtil::ToString(s.move) << ' ' << Csv(s.grant);
}

/** A local win transfers only with a strategy for answering intrusions. A loss
    on the friendly fill transfers by monotonicity. */
void DfpnCommands::CmdEdgeCaptures(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    const HexColor owner = HtpUtil::ColorArg(cmd, 0);
    const StoneBoard& actual = m_game.Board();
    EnsureTT();
    for (const auto& w : EdgeCut::Enclosures(actual, owner))
    {
        StoneBoard wired(actual.Width(), actual.Height());
        size_t nodes;
        if (!LocalWiring::Realize(actual, owner, w, wired, nodes)) continue;
        HexBoard local(m_env.SyncBoard(actual));
        local.GetPosition().SetPosition(wired);
        PointSequence pv;
        const HexColor color = w.WiredColor(owner);
        if (m_solver.StartSearch(HexState(wired, !color), local, m_positions, pv) == color)
            cmd << '\n' << Csv(w.sources) << ' ' << Csv(w.targets) << ' ' << Csv(w.carrier);
    }
}

void DfpnCommands::CmdTryCut(HtpCommand& cmd)
{
    const HexColor color = HtpUtil::ColorArg(cmd, 0);
    const double seconds = cmd.ArgMin<double>(1, 0.0);
    const auto cuts = EdgeCut::Find(m_game.Board(), color, Preferences(cmd, 2));
    if (cuts.empty() || cuts.front().move == INVALID_POINT)
    {
        cmd << "unknown";
        return;
    }
    const EdgeCut& cut = cuts.front();
    EnsureTT();
    const HexState root(m_game.Board(), color);
    HexState child(root);
    child.PlayMove(cut.move);
    HexBoard& board = m_env.SyncBoard(m_game.Board());
    const auto result = m_solver.ProveWiredDecomposition(
        child, board, m_positions, color, {cut.wiring}, seconds);
    bool proved = result.proved && m_solver.PromoteSolvedChild(root, m_positions, cut.move);
    cmd << (proved ? "proved" : "unknown") << ' ' << cut.move << ' ' << result.nodes;
}

void DfpnCommands::CmdProvePortConnection(HtpCommand& cmd)
{
    ProveWiring(cmd, true);
}

void DfpnCommands::ProveWiring(HtpCommand& cmd, bool ports)
{
    if (ports && cmd.NuArg() != 9)
        throw HtpFailure("expected WINNER TO_PLAY SECONDS SOURCES TARGETS PRIVATE PORTS CARRIER CABLES");
    if (!ports && (cmd.NuArg() < 7 || (cmd.NuArg() - 3) % 4 != 0))
        throw HtpFailure("expected WINNER TO_PLAY SECONDS [SOURCES TARGETS CARRIER CABLES]...");
    std::vector<LocalWiring::Contract> contracts;
    if (ports)
        contracts.push_back({Points(cmd, 7), Points(cmd, 3), Points(cmd, 4),
                             Points(cmd, 8), Points(cmd, 5), Points(cmd, 6)});
    else
        for (std::size_t i = 3; i < cmd.NuArg(); i += 4)
            contracts.push_back({Points(cmd, i + 2), Points(cmd, i),
                                 Points(cmd, i + 1), Points(cmd, i + 3), {}, {}});
    EnsureTT();
    HexBoard& board = m_env.SyncBoard(m_game.Board());
    const LocalDecomposition::Result result = m_solver.ProveWiredDecomposition(
        HexState(m_game.Board(), HtpUtil::ColorArg(cmd, 1)), board, m_positions,
        HtpUtil::ColorArg(cmd, 0), contracts, cmd.ArgMin<double>(2, 0.0));
    cmd << (result.proved ? "proved" : "unknown") << ' ' << result.nodes
        << '\n' << HexPointUtil::ToString(
            result.support & m_game.Board().Const().GetCells());
}

void DfpnCommands::CmdEdgePairs(HtpCommand& cmd)
{
    cmd.CheckNuArgLessEqual(2);
    const std::size_t maxLost = cmd.NuArg() == 2 ? cmd.Arg<std::size_t>(1) : 0;
    for (const auto& pair : EdgeCut::DeferredPairs(
             m_game.Board(), HtpUtil::ColorArg(cmd, 0), maxLost))
    {
        cmd << '\n' << HexPointUtil::ToString(pair.attack)
            << ' ' << HexPointUtil::ToString(pair.reply);
        if (maxLost) cmd << ' ' << Csv(pair.lost);
    }
}

void DfpnCommands::CmdDeferPair(HtpCommand& cmd)
{
    cmd.CheckNuArg(3);
    EnsureTT();
    cmd << (m_solver.DeferPair(HexState(m_game.Board(), !HtpUtil::ColorArg(cmd, 0)),
                               m_positions, HtpUtil::MoveArg(cmd, 1),
                               HtpUtil::MoveArg(cmd, 2)) ? "proved" : "unknown");
}

void DfpnCommands::CmdPromoteChild(HtpCommand& cmd)
{
    cmd.CheckNuArg(2);
    EnsureTT();
    cmd << (m_solver.PromoteSolvedChild(
        HexState(m_game.Board(), HtpUtil::ColorArg(cmd, 0)), m_positions,
        HtpUtil::MoveArg(cmd, 1)) ? "proved" : "unknown");
}

void DfpnCommands::CmdLocalPatterns(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    const HexColor winner = HtpUtil::ColorArg(cmd, 0);
    const StoneBoard& board = m_game.Board();
    cmd << '\n';
    for (const VCPattern& pattern : VCPattern::GetPatterns(
             board.Width(), board.Height(), winner))
        if (pattern.Name() != m_env.buildParam.disabled_pattern
            && (!pattern.IsLocal() || m_env.buildParam.use_local_patterns)
            && pattern.Matches(board.GetColor(winner), board.GetColor(!winner))
            && board.GetColor(winner).test(pattern.Endpoint(0))
            && board.GetColor(winner).test(pattern.Endpoint(1)))
            cmd << pattern.Name() << ' ' << pattern.Endpoint(0) << ' '
                << pattern.Endpoint(1) << ' ' << Csv(pattern.MustHave()) << ' '
                << Csv(pattern.NotOpponent() & board.GetEmpty()) << '\n';
}

void DfpnCommands::CmdStrategy(HtpCommand& cmd)
{
    SetGuidance(cmd, true);
}

void DfpnCommands::SetGuidance(HtpCommand& cmd, bool strategy)
{
    if (cmd.NuArg() < 2)
        throw HtpFailure("expected COLOR PATH_LENGTH [PATH...] [ORDER...]");
    HexColor colorToMove = HtpUtil::ColorArg(cmd, 0);
    std::size_t pathLength = cmd.ArgMin<std::size_t>(1, 0);
    if (cmd.NuArg() < pathLength + 2)
        throw HtpFailure("path length exceeds supplied moves");
    HexState state(m_game.Board(), colorToMove);
    for (std::size_t i = 0; i < pathLength; ++i)
    {
        HexPoint move = HtpUtil::MoveArg(cmd, i + 2);
        if (!state.Position().Const().IsCell(move)
            || !state.Position().IsEmpty(move))
            throw HtpFailure() << "illegal path move: " << cmd.Arg(i + 2);
        state.PlayMove(move);
    }
    PointSequence order;
    bitset_t seen;
    for (std::size_t i = pathLength + 2; i < cmd.NuArg(); ++i)
    {
        HexPoint move = HtpUtil::MoveArg(cmd, i);
        if (!state.Position().Const().IsCell(move)
            || !state.Position().IsEmpty(move))
            throw HtpFailure() << "illegal ordered move: " << cmd.Arg(i);
        if (seen.test(move))
            throw HtpFailure() << "duplicate move: " << cmd.Arg(i);
        seen.set(move);
        order.push_back(move);
    }
    if (strategy)
        m_solver.SetStrategy(state, order);
    else
        m_solver.SetMoveOrder(state, order);
}

void DfpnCommands::Register(GtpEngine& engine, const std::string& command,
                            GtpCallback<DfpnCommands>::Method method)
{
    engine.Register(command, new GtpCallback<DfpnCommands>(this, method));
}

//----------------------------------------------------------------------------

void DfpnCommands::AddAnalyzeCommands(HtpCommand& cmd)
{
    cmd <<
        "param/DFPN Param/param_dfpn\n"
        "param/DFPN DB Param/param_dfpn_db\n"
        "none/DFPN Clear TT/dfpn-clear-tt\n"
        "string/DFPN Get Bounds/dfpn-get-bounds %m\n"
        "string/DFPN Get Children/dfpn-get-children %m\n"
        "string/DFPN Get State/dfpn-get-state %m\n"
        "pspairs/DFPN Get Work/dfpn-get-work %m\n"
        "var/DFPN Get PV/dfpn-get-pv %m\n"
        "string/DFPN Solve State/dfpn-solve-state %m\n"
        "plist/DFPN Find Winning/dfpn-solver-find-winning %m\n"
        "none/DFPN Claims/dfpn-claims %m\n"
        "none/DFPN Open DB/dfpn-open-db %r\n"
        "none/DFPN Close DB/dfpn-close-db\n"
        "none/DFPN Merge DB/dfpn-merge-db %r\n"
        "none/DFPN Dump DB/dfpn-dump-db\n"
        "none/DFPN Restore DB/dfpn-restore-db\n"
        "none/DFPN Dump TT/dfpn-dump-tt\n"
        "none/DFPN Restore TT/dfpn-restore-tt\n"
        "string/DFPN DB Stats/dfpn-db-stat\n"
        "string/DFPN Eval Info/dfpn-evaluation-info\n";
}

void DfpnCommands::CmdParamSolverDB(HtpCommand& cmd)
{
    SolverDBParameters& param = m_positions.Parameters();
    if (cmd.NuArg() == 0)
    {
        cmd << '\n'
            << "[bool] use_flipped_states " << param.m_useFlippedStates << '\n'
            << "[bool] use_proof_transpositions " 
            << param.m_useProofTranspositions << '\n'
            << "[string] max_stones " << param.m_maxStones << '\n'
            << "[string] trans_stones " << param.m_transStones << '\n';
    }
    else if (cmd.NuArg() == 2)
    {
        std::string name = cmd.Arg(0);
        if (name == "use_flipped_states")
            param.m_useFlippedStates = cmd.Arg<bool>(1);
        else if (name == "use_proof_transpositions")
            param.m_useProofTranspositions = cmd.Arg<bool>(1);
        else if (name == "max_stones")
            param.m_maxStones = cmd.ArgMin<int>(1, 0);
        else if (name == "trans_stones")
            param.m_transStones = cmd.ArgMin<int>(1, 0);
        else
            throw HtpFailure() << "unknown parameter: " << name;
    }
    else 
        throw HtpFailure("Expected 0 or 2 arguments");
}

void DfpnCommands::CmdParam(HtpCommand& cmd)
{
    if (cmd.NuArg() == 0)
    {
        cmd << '\n'
            << "[bool] use_guifx "
            << m_solver.UseGuiFx() << '\n'
            << "[bool] guifx_deep_bounds "
            << m_solver.GuiFxDeepBounds() << '\n'
            << "[bool] proof_sets "
            << m_solver.UseProofSets() << '\n'
            << "[bool] cache_pattern_semis "
            << m_solver.CachePatternSemis() << '\n'
            << "[bool] incremental_vcs "
            << m_solver.IncrementalVcs() << '\n'
            << "[string] proof_reuse "
            << m_solver.ProofReuseCapacity() << '\n'
            << "[string] strategy_probe "
            << m_solver.StrategyProbe() << '\n'
            << "[string] timelimit "
            << m_solver.Timelimit() << '\n'
            << "[string] tt_size "
            << m_ttSize << '\n'
            << "[string] widening_base "
            << m_solver.WideningBase() << '\n'
            << "[string] widening_factor "
            << m_solver.WideningFactor() << '\n'
            << "[string] epsilon "
            << m_solver.Epsilon() << '\n'
            << "[string] threads "
            << m_solver.Threads() << '\n'
            << "[string] thread_work "
            << m_solver.ThreadWork() << '\n'
            << "[string] db_bak_filename "
            << m_solver.DbBakFilename() << '\n'
            << "[string] db_bak_start "
            << '"' << m_solver.DbBakStart() << '"' << '\n'
            << "[string] db_bak_period "
            << m_solver.DbBakPeriod() << '\n'
            << "[string] tt_bak_filename "
            << m_solver.TtBakFilename() << '\n'
            << "[string] tt_bak_start "
            << '"' << m_solver.TtBakStart() << '"' << '\n'
            << "[string] tt_bak_period "
            << m_solver.TtBakPeriod() << '\n';
    }
    else if (cmd.NuArg() == 2)
    {
        std::string name = cmd.Arg(0);
        if (name == "use_guifx")
            m_solver.SetUseGuiFx(cmd.Arg<bool>(1));
        else if (name == "guifx_deep_bounds")
            m_solver.SetGuiFxDeepBounds(cmd.Arg<bool>(1));
        else if (name == "proof_sets")
            m_solver.SetUseProofSets(cmd.Arg<bool>(1));
        else if (name == "cache_pattern_semis")
            m_solver.SetCachePatternSemis(cmd.Arg<bool>(1));
        else if (name == "incremental_vcs")
            m_solver.SetIncrementalVcs(cmd.Arg<bool>(1));
        else if (name == "proof_reuse")
            m_solver.SetProofReuseCapacity(cmd.ArgMin<size_t>(1, 0));
        else if (name == "strategy_probe")
            m_solver.SetStrategyProbe(cmd.ArgMin<size_t>(1, 0));
        else if (name == "timelimit")
            m_solver.SetTimelimit(cmd.ArgMin<float>(1, 0.0));
	else if (name == "tt_size")
	{
	    int size = cmd.ArgMin<int>(1, 0);
	    m_ttSize = size;
	    if (size == 0)
		m_tt.reset(0);
	    else
		m_tt.reset(new DfpnHashTable(size));
	}
        else if (name == "widening_base")
            m_solver.SetWideningBase(cmd.ArgMin<int>(1, 0));
        else if (name == "widening_factor")
        {
            float value = cmd.Arg<float>(1);
            if (0.0f < value && value <= 1.0f)
                m_solver.SetWideningFactor(value);
            else
                throw GtpFailure() << "widening_factor must be in (0, 1]";
        }
        else if (name == "epsilon")
        {
            float value = cmd.Arg<float>(1);
            if (0.0f <= value)
                m_solver.SetEpsilon(value);
            else
                throw GtpFailure() << "epsilon cannot be negative";
        }
        else if (name == "threads")
            m_solver.SetThreads(cmd.ArgMinMax<int>(1, 1, DFPN_MAX_THREADS));
        else if (name == "thread_work")
            m_solver.SetThreadWork(cmd.ArgMin<size_t>(1, 1));
        else if (name == "db_bak_filename")
            m_solver.SetDbBakFilename(cmd.Arg(1));
        else if (name == "db_bak_start")
            m_solver.SetDbBakStart(time_from_string(cmd.Arg(1)));
        else if (name == "db_bak_period")
            m_solver.SetDbBakPeriod(duration_from_string(cmd.Arg(1)));
        else if (name == "tt_bak_filename")
            m_solver.SetTtBakFilename(cmd.Arg(1));
        else if (name == "tt_bak_start")
            m_solver.SetTtBakStart(time_from_string(cmd.Arg(1)));
        else if (name == "tt_bak_period")
            m_solver.SetTtBakPeriod(duration_from_string(cmd.Arg(1)));
        else
            throw GtpFailure() << "Unknown parameter: " << name;
    }
    else
        throw GtpFailure() << "Expected 0 or 2 arguments";
}

/** Solves the current state with dfpn using the current hashtable. */
void DfpnCommands::CmdSolveState(HtpCommand& cmd)
{
    cmd.CheckNuArgLessEqual(3);
    HexColor colorToMove = m_game.Board().WhoseTurn();
    if (cmd.NuArg() >= 1)
        colorToMove = HtpUtil::ColorArg(cmd, 0);
    // DfpnBounds::MAX_WORK cannot be used as an argument to ArgMinMax()
    // directly, because it is an integral constant class member that is not
    // defined anywhere and arguments to ArgMinMax() are passed by reference.
    // Older versions of GCC (including the current Cygwin GCC 4.3.4) generate
    // and error ("undefined reference to DfpnBounds::MAX_WORK"), probably in
    // accordance to the C++ standard. The best solution would be to change
    // GtpCommand::ArgMinMax() in Fuego to pass arguments by value.
    const DfpnBoundType maxWork = DfpnBounds::MAX_WORK;
    DfpnBoundType maxPhi = maxWork;
    DfpnBoundType maxDelta = maxWork;
    if (cmd.NuArg() >= 2)
        maxPhi = cmd.ArgMinMax<DfpnBoundType>(1, 0, maxWork);
    if (cmd.NuArg() >= 3)
        maxDelta = cmd.ArgMinMax<DfpnBoundType>(2, 0, maxWork);
    EnsureTT();
    DfpnBounds maxBounds(maxPhi, maxDelta);
    PointSequence pv;
    HexBoard& brd = m_env.SyncBoard(m_game.Board());
    HexColor winner 
        = m_solver.StartSearch(HexState(m_game.Board(), colorToMove), brd, 
                               m_positions, pv, maxBounds);
    cmd << winner;
}

/** Finds all winning moves in the current state with dfpn,
    using the current hashtable. */
void DfpnCommands::CmdFindWinning(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    HexColor colorToMove = HtpUtil::ColorArg(cmd, 0);
    EnsureTT();
    HexBoard& brd = m_env.SyncBoard(m_game.Board());
    brd.ComputeAll(colorToMove);
    bitset_t consider = (EndgameUtil::IsDeterminedState(brd, colorToMove) ?
                         brd.GetPosition().GetEmpty() :
                         EndgameUtil::MovesToConsider(brd, colorToMove));
    bitset_t winning;
    SgTimer timer;

    HexState state(m_game.Board(), colorToMove);
    for (BitsetIterator p(consider); p; ++p)
    {
        state.PlayMove(*p);
        HexBoard& brd = m_env.SyncBoard(state.Position());
        LogInfo() << "****** Trying " << *p << " ******\n" << brd << '\n';
        PointSequence pv;
        HexColor winner = m_solver.StartSearch(state, brd, m_positions, pv);
        if (winner == colorToMove)
            winning.set(*p);
        LogInfo() << "****** " << winner << " wins ******\n";
        state.UndoMove(*p);
    }
    LogInfo() << "Total Elapsed Time: " << timer.GetTime() << '\n';
    cmd << HexPointUtil::ToString(winning);
}

/** Adds claims from the sgf to the tt. */
void DfpnCommands::CmdClaims(HtpCommand& cmd)
{
    cmd.CheckNuArg(2);
    
    std::string filename = cmd.Arg(0);
    if (filename.size() < 5 || filename.substr(filename.size()-4) != ".sgf")
        throw HtpFailure() << "first argument must be .sgf";
    std::ifstream file(filename.c_str());
    if (!file)
        throw HtpFailure() << "cannot load file";

    SgGameReader sgreader(file, m_game.Board().Width());
    HexColor claimedWinner = HtpUtil::ColorArg(cmd, 1);
    const HexBoard& brd = m_env.SyncBoard(m_game.Board());
    if (brd.Height() != brd.Width())
        throw HtpFailure() << "non-square boards not supported";

    EnsureTT();
    try
    {
        size_t count = m_solver.AddClaimsToTt(sgreader, claimedWinner, brd, m_positions);
        sgreader.PrintWarnings(std::cerr);
        LogInfo() << count << " claim(s) added to tt.\n";
    }
    catch (const BenzeneException& e)
    {
        throw HtpFailure() << e.what();
    }
}

/** Clears the current dfpn hashtable. */
void DfpnCommands::CmdClearTT(HtpCommand& cmd)
{
    UNUSED(cmd);
    if (m_tt)
        m_tt->Clear();
    m_solver.ClearProofReuse();
}

/** Displays information about the current state from the
    hashtable. */
void DfpnCommands::CmdGetState(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    HexColor colorToMove = HtpUtil::ColorArg(cmd, 0);    
    HexState state(m_game.Board(), colorToMove);
    DfpnData data;
    if (m_positions.Get(state, data))
        cmd << data << '\n';
}

void DfpnCommands::CmdGetProof(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    HexColor colorToMove = HtpUtil::ColorArg(cmd, 0);
    HexState state(m_game.Board(), colorToMove);
    DfpnData data;
    if (!m_positions.Get(state, data)
        || !data.m_bounds.IsSolved() || !data.m_hasProof)
        return;
    HexColor winner = data.m_bounds.IsWinning() ? colorToMove : !colorToMove;
    cmd << winner << ' ' << HexPointUtil::ToString(
        data.m_proof & state.Position().Const().GetCells()) << '\n';
}

/** A transposition can have bounds without being a stored child. */
void DfpnCommands::CmdGetChildren(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    HexState state(m_game.Board(), HtpUtil::ColorArg(cmd, 0));
    DfpnData data;
    if (m_positions.Get(state, data))
        for (std::size_t i = 0; i < data.m_children.Size(); ++i)
            cmd << ' ' << data.m_children.FirstMove(i);
}

/** Displays bounds of every empty cell in current state.
    Bounds are obtained from the current hashtable. */
void DfpnCommands::CmdGetBounds(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    HexColor colorToMove = HtpUtil::ColorArg(cmd, 0);
    HexState state(m_game.Board(), colorToMove);
    for (BitsetIterator it(state.Position().GetEmpty()); it; ++it)
    {
        state.PlayMove(*it);
        DfpnData data;
        if (m_positions.Get(state, data))
        {
            cmd << ' ' << *it << ' ';
            if (data.m_bounds.IsWinning())
                cmd << 'L';
            else if (data.m_bounds.IsLosing())
                cmd << 'W';
            else 
                cmd << data.m_bounds.phi << ':' << data.m_bounds.delta;
        }
        state.UndoMove(*it);
    }
}

/** Displays work of every empty cell in current state.
    Bounds are obtained from the current hashtable. */
void DfpnCommands::CmdGetWork(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    HexColor colorToMove = HtpUtil::ColorArg(cmd, 0);
    HexState state(m_game.Board(), colorToMove);
    for (BitsetIterator it(state.Position().GetEmpty()); it; ++it)
    {
        state.PlayMove(*it);
        DfpnData data;
        if (m_positions.Get(state, data))
            cmd << ' ' << *it << ' ' << data.m_work;
        state.UndoMove(*it);
    }
}

/** Displays PV from current position. */
void DfpnCommands::CmdGetPV(HtpCommand& cmd)
{
    cmd.CheckNuArg(1);
    HexColor colorToMove = HtpUtil::ColorArg(cmd, 0);
    PointSequence pv;
    SolverDBUtil::GetVariation(HexState(m_game.Board(), colorToMove), 
                               m_positions, pv);
    cmd << HexPointUtil::ToString(pv);
}

/** Follow one prover move and all expanded replies, plus up to WIDTH
    unexplored replies. Rows list work, path length, path and choices. */
void DfpnCommands::CmdGetFrontier(HtpCommand& cmd)
{
    cmd.CheckNuArg(4);
    HexState state(m_game.Board(), HtpUtil::ColorArg(cmd, 0));
    const HexColor prover = HtpUtil::ColorArg(cmd, 1);
    const size_t width = cmd.ArgMin<size_t>(2, 0);
    size_t budget = cmd.ArgMin<size_t>(3, 1);
    std::set<SgHashCode> visited;
    PointSequence path;
    std::function<void(const DfpnData&)> visit = [&](const DfpnData& data)
    {
        if (!budget || data.m_bounds.IsSolved()
            || !visited.insert(state.Hash()).second)
            return;
        --budget;
        if (state.ToPlay() == prover)
        {
            if (!data.ClaimedWin() && data.m_children.Size() != 1)
            {
                cmd << data.m_work << ' ' << path.size();
                for (HexPoint p : path)
                    cmd << ' ' << p;
                for (size_t i = 0; i < data.m_children.Size(); ++i)
                {
                    const HexPoint p = data.m_children.FirstMove(i);
                    state.PlayMove(p);
                    DfpnData child;
                    if (!m_positions.Get(state, child) || !child.m_bounds.IsWinning())
                        cmd << ' ' << p;
                    state.UndoMove(p);
                }
                cmd << '\n';
            }
            const HexPoint p = data.ClaimedWin() ? data.m_reverser : data.m_bestMove;
            if (!data.m_children.Exists(p))
                return;
            state.PlayMove(p);
            DfpnData child;
            if (m_positions.Get(state, child))
            {
                path.push_back(p);
                visit(child);
                path.pop_back();
            }
            state.UndoMove(p);
            return;
        }
        size_t unseen = 0;
        for (size_t i = 0; i < data.m_children.Size() && budget; ++i)
        {
            const HexPoint p = data.m_children.FirstMove(i);
            state.PlayMove(p);
            DfpnData child;
            if (m_positions.Get(state, child) || unseen++ < width)
            {
                path.push_back(p);
                visit(child);
                path.pop_back();
            }
            state.UndoMove(p);
        }
    };
    DfpnData root;
    m_positions.Get(state, root);
    visit(root);
}

/** Export move hints without solved bounds. The optional work threshold
    filters parent moves by the difference in work between parent and child. */
void DfpnCommands::CmdGetStrategy(HtpCommand& cmd)
{
    cmd.CheckNuArgLessEqual(3);
    const HexColor colorToMove = HtpUtil::ColorArg(cmd, 0);
    HexState state(m_game.Board(), colorToMove);
    DfpnData root;
    if (!m_positions.Get(state, root))
        return;
    const HexColor winner = cmd.NuArg() >= 2 ? HtpUtil::ColorArg(cmd, 1)
        : (!root.m_bounds.IsSolved() || root.m_bounds.IsWinning()
           ? colorToMove : !colorToMove);
    const size_t minGap = cmd.NuArg() == 3 ? cmd.ArgMin<size_t>(2, 0) : 0;
    std::set<SgHashCode> visited;
    PointSequence path;
    std::function<void(HexPoint)> visit = [&](HexPoint lastMove)
    {
        DfpnData data;
        if (!m_positions.Get(state, data))
            return;
        const DfpnBounds bounds = data.GetBounds(lastMove);
        const bool winnerToPlay = state.ToPlay() == winner;
        if ((bounds.IsSolved()
             && !(winnerToPlay ? bounds.IsWinning() : bounds.IsLosing()))
            || !visited.insert(state.Hash()).second)
            return;
        if (winnerToPlay && bounds.IsSolved())
        {
            HexPoint choice = INVALID_POINT;
            // A terminal connection can specify an opening without children.
            if (state.Position().Const().IsCell(data.m_bestMove)
                && state.Position().IsEmpty(data.m_bestMove))
                choice = data.m_bestMove;
            if (choice == INVALID_POINT)
                return;
            state.PlayMove(choice);
            // Transpositions can skew work estimates. Apply the threshold
            // to hint export only and still visit descendants.
            DfpnData child;
            if (!minGap || (data.m_work >= minGap
                            && m_positions.Get(state, child)
                            && child.m_work <= data.m_work - minGap))
            {
                cmd << "dfpn-set-strategy " << (colorToMove == BLACK ? 'b' : 'w')
                    << ' ' << path.size();
                for (HexPoint move : path)
                    cmd << ' ' << move;
                cmd << ' ' << choice << '\n';
            }
            path.push_back(choice);
            visit(choice);
            path.pop_back();
            state.UndoMove(choice);
        }
        else
            for (std::size_t i = 0; i < data.m_children.Size(); ++i)
            {
                const HexPoint move = data.m_children.FirstMove(i);
                state.PlayMove(move);
                path.push_back(move);
                visit(move);
                path.pop_back();
                state.UndoMove(move);
            }
    };
    visit(INVALID_POINT);
}

/** Opens a database. 
    Usage: "db-open [filename]"
*/
void DfpnCommands::CmdOpenDB(HtpCommand& cmd)
{
    cmd.CheckNuArgLessEqual(3);
    std::string filename = cmd.Arg(0);
    try {
        m_db.reset(new DfpnDB(filename));
    }
    catch (BenzeneException& e) {
        m_db.reset(0);
        throw HtpFailure() << "Error opening db: '" << e.what() << "'\n";
    }
}

/** Closes an open database. */
void DfpnCommands::CmdCloseDB(HtpCommand& cmd)
{
    cmd.CheckNuArg(0);
    if (m_db.get() == 0)
        throw HtpFailure("No open database!\n");
    m_db.reset(0);
}

/** Merges a database into the current database.
 *    Usage: "db-merge [filename]"
 */
void DfpnCommands::CmdMergeDB(HtpCommand& cmd)
{
    cmd.CheckNuArgLessEqual(3);
    if (!m_db)
        throw HtpFailure("No open database!\n");
    std::string filename = cmd.Arg(0);
    boost::scoped_ptr<DfpnDB> other_db;
    try {
        other_db.reset(new DfpnDB(filename));
        m_db->Merge(*other_db);
    }
    catch (BenzeneException& e) {
        other_db.reset(0);
        throw HtpFailure() << "Error merging db: '" << e.what() << "'\n";
    }
}

/** Dumps db. */
void DfpnCommands::CmdDumpDB(HtpCommand& cmd)
{
    UNUSED(cmd);
    try {
        m_solver.DbDump(m_positions);
    }
    catch (BenzeneException& e) {
        throw HtpFailure() << e.what();
    }
}

/** Restores db. */
void DfpnCommands::CmdRestoreDB(HtpCommand& cmd)
{
    UNUSED(cmd);
    try {
        m_solver.DbRestore(m_positions);
    }
    catch (BenzeneException& e) {
        throw HtpFailure() << e.what();
    }
}

/** Dumps tt. */
void DfpnCommands::CmdDumpTT(HtpCommand& cmd)
{
    UNUSED(cmd);
    EnsureTT();
    try {
        m_solver.TtDump(m_positions);
    }
    catch (BenzeneException& e) {
        throw HtpFailure() << e.what();
    }
}

/** Restores tt. */
void DfpnCommands::CmdRestoreTT(HtpCommand& cmd)
{
    UNUSED(cmd);
    EnsureTT();
    try {
        m_solver.TtRestore(m_positions);
    }
    catch (BenzeneException& e) {
        throw HtpFailure() << e.what();
    }
}

/** Prints database statistics. */
void DfpnCommands::CmdDBStat(HtpCommand& cmd)
{
    cmd.CheckNuArg(0);
    if (m_db.get() == 0)
        throw HtpFailure("No open database!\n");
    cmd << m_db->BDBStatistics();
}

void DfpnCommands::CmdEvaluationInfo(HtpCommand& cmd)
{
    cmd.CheckNuArg(0);
    cmd << m_solver.EvaluationInfo();
}

//----------------------------------------------------------------------------
