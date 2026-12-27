//----------------------------------------------------------------------------
/** @file DfpnCommands.hpp */
//----------------------------------------------------------------------------

#ifndef DFPNCOMMANDS_HPP
#define DFPNCOMMANDS_HPP

#include "Game.hpp"
#include "HexBoard.hpp"
#include "HexHtpEngine.hpp"
#include "HexEnvironment.hpp"
#include "SolverDB.hpp"
#include "DfpnSolver.hpp"

_BEGIN_BENZENE_NAMESPACE_

//----------------------------------------------------------------------------

/** Commands for building/inspecting virtual connections. */
class DfpnCommands
{
public:
    DfpnCommands(Game& game, HexEnvironment& env, DfpnSolver& solver,
                 boost::scoped_ptr<DfpnHashTable>& hashTable,
                 boost::scoped_ptr<DfpnDB>& db,
                 DfpnStates& positions);

    void Register(GtpEngine& engine);

    void AddAnalyzeCommands(HtpCommand& cmd);

    void EnsureTT();

private:
    Game& m_game;

    HexEnvironment& m_env;

    DfpnSolver& m_solver;

    boost::scoped_ptr<DfpnHashTable>& m_tt;

    int m_ttSize;

    boost::scoped_ptr<DfpnDB>& m_db;
    
    DfpnStates& m_positions;

    void Register(GtpEngine& engine, const std::string& command,
                  GtpCallback<DfpnCommands>::Method method);

    void CmdParam(HtpCommand& cmd);
    void CmdParamSolverDB(HtpCommand& cmd);
    void CmdSolveState(HtpCommand& cmd);
    void CmdLocalConnect(HtpCommand& cmd);
    void CmdLocalPatterns(HtpCommand& cmd);
    void CmdProveDecomposition(HtpCommand& cmd);
    void CmdProveWiredDecomposition(HtpCommand& cmd);
    void CmdEdgeCaptures(HtpCommand& cmd);
    void CmdEdgeCuts(HtpCommand& cmd);
    void CmdEdgeSettlements(HtpCommand& cmd);
    void CmdTryCut(HtpCommand& cmd);
    void CmdProvePortConnection(HtpCommand& cmd);
    void CmdSolvePorts(HtpCommand& cmd);
    void CmdPortMoves(HtpCommand& cmd);
    void ProveWiring(HtpCommand& cmd, bool ports);
    void CmdPromoteChild(HtpCommand& cmd);
    void CmdEdgePairs(HtpCommand& cmd);
    void CmdDeferPair(HtpCommand& cmd);
    void CmdFindWinning(HtpCommand& cmd);
    void CmdMoveOrder(HtpCommand& cmd);
    void CmdStrategy(HtpCommand& cmd);
    void SetGuidance(HtpCommand& cmd, bool strategy);
    void CmdClaims(HtpCommand& cmd);
    void CmdClearTT(HtpCommand& cmd);
    void CmdGetState(HtpCommand& cmd);
    void CmdGetProof(HtpCommand& cmd);
    void CmdGetChildren(HtpCommand& cmd);
    void CmdGetBounds(HtpCommand& cmd);
    void CmdGetWork(HtpCommand& cmd);
    void CmdGetPV(HtpCommand& cmd);
    void CmdGetFrontier(HtpCommand& cmd);
    void CmdGetStrategy(HtpCommand& cmd);
    void CmdOpenDB(HtpCommand& cmd);
    void CmdCloseDB(HtpCommand& cmd);
    void CmdMergeDB(HtpCommand& cmd);
    void CmdDumpDB(HtpCommand& cmd);
    void CmdRestoreDB(HtpCommand& cmd);
    void CmdDumpTT(HtpCommand& cmd);
    void CmdRestoreTT(HtpCommand& cmd);
    void CmdDBStat(HtpCommand& cmd);
    void CmdEvaluationInfo(HtpCommand& cmd);
};

//----------------------------------------------------------------------------

_END_BENZENE_NAMESPACE_

#endif // DFPNCOMMANDS_HPP
