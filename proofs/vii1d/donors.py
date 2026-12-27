"""Verify donor templates in order of increasing carrier size."""

import gzip
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import check_edge_template as checker
import embed_edge_template as edge
from generate_edge_template_vc_patterns import render_template


names = (
    'I', 'II', 'III1a', 'III1b',
    'IV1a', 'IV1b', 'IV1c', 'IV1d', 'IV1e', 'IV1f', 'IV1g', 'IV1h',
    'V1a', 'V1b', 'V1c', 'V1d', 'V1e', 'V1f', 'V1g', 'V1h', 'V1i',
    'V1j', 'V1k', 'V2m', 'VI1a', 'VI1b', 'VI1c',
)
player, catalog = edge.load_catalog(edge.DEFAULT_CATALOG)


def stage(engine, directory, names, *, patterns=True):
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    binary = directory / 'mohex'
    shutil.copy2(engine, binary)
    shutil.copy2(ROOT / 'share/ice-patterns.txt', directory / 'ice-patterns.txt')
    ordinary = directory / 'vc-patterns.txt'
    if patterns:
        shutil.copy2(ROOT / 'share/vc-patterns.txt', ordinary)
    else:
        ordinary.write_text('# disabled\n')
    (directory / 'local-connection-patterns.txt').write_text('# disabled\n')
    entries = (render_template(catalog[name.lower()]) for name in names)
    (directory / 'edge-template-vc-patterns.txt').write_text('# enabled\n' + '\n'.join(entries))
    return binary


def intrusions(board):
    return [p for p in board['carrier'] if p not in board['red']]


def sweep(binary, board, hints):
    name = board['id']
    cells = intrusions(board)
    if not cells:
        red = set(map(edge.parse_cell, board['red']))
        if not edge.connected_between(red, board['size'], lambda p, n: p[1] == 1,
                                      lambda p, n: p[1] == n):
            raise RuntimeError(f'{name} does not span the board')
        return
    job = checker.make_job(catalog[name.lower()], player, cells[0], 'validity', embedding=board)
    job.update(crop_rows=edge.compact_row_offset(board), proof_reuse=2048)
    fixed, _ = checker.position_commands(job)
    commands = ['param_dfpn tt_size 262144', 'param_solver_vc use_local_patterns 0',
                'param_solver_vc use_pattern_semis 1', 'param_dfpn strategy_probe 180',
                'param_dfpn timelimit 120', *fixed[:-1]]
    for number, cell in enumerate(cells, 1):
        commands.append('play w ' + checker.engine_cell(job, cell))
        for path in hints.get(name + ' ' + cell, []):
            moves = path.split()
            commands.append(f"dfpn-set-strategy b {len(moves) - 1} {' '.join(moves)}")
        commands.extend([f'{number} dfpn-solve-state b', 'undo'])
    commands.append('quit')
    result = subprocess.run([binary, '--seed=1', '--use-logfile=false'],
                            input='\n'.join(commands) + '\n', text=True,
                            capture_output=True, check=True)
    answers = {}
    for line in result.stdout.splitlines():
        if line.startswith('?'):
            raise RuntimeError(f'{name} {line}')
        if line.startswith('='):
            number, _, answer = line[1:].partition(' ')
            if number:
                answers[number] = answer.strip()
    missing = [p for i, p in enumerate(cells, 1) if answers.get(str(i)) != 'black']
    if missing:
        raise RuntimeError(f"{name} unresolved after White at {' '.join(missing)}")


def prove(engine):
    """Enable each pattern only after proving all its intrusions."""
    with gzip.open(Path(__file__).with_name('donors.json.gz'), 'rt') as stream:
        hints = json.load(stream)
    boards = [edge.embed(catalog[name.lower()], player) for name in names]
    proved = []
    with tempfile.TemporaryDirectory() as tmp:
        for board in sorted(boards, key=lambda b: len(intrusions(b))):
            binary = stage(engine, tmp, proved, patterns=False)
            sweep(binary, board, hints)
            proved.append(board['id'])
            print(board['id'], 'passed', len(intrusions(board)), 'intrusions', flush=True)
