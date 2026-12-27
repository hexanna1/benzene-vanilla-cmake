#!/usr/bin/env python3
"""Verify VII1d intrusions and deletions with fresh MoHex processes."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import gzip
import json
from pathlib import Path
import subprocess
import tempfile

import donors
import embed_edge_template as edge
from geometry import deletion_coverage, intrusion_coverage


HERE = Path(__file__).resolve().parent
GROUPS = {
    'validity': ('central', 'west', 'pairs', 'bottom', 'direct'),
    'minimality': ('easy', 'k20'),
}
SEARCH = {
    'param_dfpn', 'param_solver_vc', 'dfpn-set-order', 'dfpn-set-strategy',
    'dfpn-promote-child', 'dfpn-defer-pair', 'dfpn-prove-decomposition',
    'dfpn-prove-port-connection', 'dfpn-prove-wired-decomposition',
}


def read(name):
    return json.loads((HERE / name).read_text())


class Carrier:

    def __init__(self):
        self.board = edge.embed(donors.catalog['vii1d'], donors.player)
        self.free = set(self.board['carrier']) - set(self.board['red'])
        self.offset = edge.compact_row_offset(self.board)
        size = self.board['size']
        self.shape = f'boardsize {size} {size - self.offset}'
        self.fixed = set()
        self.cells = {}
        for color, key in [('b', 'red'), ('w', 'blue')]:
            for name in self.board[key]:
                col, row = edge.parse_cell(name)
                if row > self.offset:
                    self.fixed.add((color, edge.format_cell((col, row - self.offset))))
        for name in self.free:
            col, row = edge.parse_cell(name)
            self.cells['w', edge.format_cell((col, row - self.offset))] = name

    def root(self, moves, mode, turn):
        # With two White stones and Black to play, either stone can be
        # the deletion and the other the opening move.
        if mode == 'validity' and turn != 'b':
            return ()
        count = 2 if mode == 'minimality' and turn == 'b' else 1
        if len(moves) != len(self.fixed) + count:
            return ()
        stones = set(moves)
        extra = stones - self.fixed
        if self.fixed <= stones and len(extra) == count and extra <= self.cells.keys():
            return tuple(self.cells[p] for p in extra)
        return ()


def replay(engine, carrier, mode, group):
    """Only numbered root queries count toward coverage."""
    moves = []
    queries = {}
    script = bytearray()
    with gzip.open(HERE / (group + '.gtp.gz'), 'rt', encoding='ascii') as stream:
        for line in stream:
            command, _, args = line.rstrip().partition(' ')
            if command == 'boardsize':
                if line.strip() != carrier.shape:
                    raise ValueError('board differs from the checked embedding')
                moves.clear()
            elif command == 'clear_board':
                moves.clear()
            elif command == 'play':
                moves.append(tuple(args.split()))
            elif command == 'undo':
                moves.pop()
            elif command == 'dfpn-solve-state':
                cells = carrier.root(moves, mode, args)
                if cells:
                    number = str(len(queries) + 1)
                    queries[number] = cells
                    line = number + ' ' + line
            elif command not in SEARCH:
                raise ValueError('unexpected proof command ' + command)
            script.extend(line.encode('ascii'))
    script.extend(b'quit\n')
    result = subprocess.run([engine, '--quiet', '--seed=1', '--use-logfile=false'],
                            input=script, capture_output=True, check=True)
    winner = 'black' if mode == 'validity' else 'white'
    wins = set()
    for line in result.stdout.decode().splitlines():
        if line.startswith('?'):
            raise RuntimeError(f'{group}: {line}')
        if line.startswith('='):
            number, _, answer = line[1:].partition(' ')
            if number:
                cells = queries.pop(number)
                if answer.strip() != winner:
                    raise RuntimeError(f'{group} {cells}: {answer}')
                wins.update(cells)
    if queries:
        raise RuntimeError(f'No answer for {group} roots {list(queries.values())}')
    print(group, len(wins), 'cells', flush=True)
    return wins


def verify(args, mode):
    carrier = Carrier()
    validity = mode == 'validity'
    names = donors.names if validity else ()
    if validity and not args.assume_donors:
        donors.prove(args.engine)
    with tempfile.TemporaryDirectory() as tmp:
        binary = donors.stage(args.engine, tmp, names, patterns=validity)
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            tasks = [pool.submit(replay, binary, carrier, mode, group) for group in GROUPS[mode]]
            direct = set().union(*(task.result() for task in tasks))
    if validity:
        lifted = intrusion_coverage(carrier.board, donors.catalog, names, read('lifts.json')['replies'])
        proved = direct | lifted
    else:
        proved = deletion_coverage(carrier.board, direct, read('patches.json'))
    if proved != carrier.free:
        raise RuntimeError(f'{mode} incomplete at {sorted(carrier.free - proved)}')
    print('VII1d', mode, len(proved), 'of', len(carrier.free), 'proved', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--engine', type=Path, default=donors.ROOT / 'build-25x9/src/mohex/mohex')
    parser.add_argument('--mode', choices=GROUPS, help='default is both checks')
    parser.add_argument('--jobs', type=int, default=1, help='concurrent single-threaded engines')
    parser.add_argument('--assume-donors', action='store_true',
                        help='use the installed donor theorems without rechecking them')
    args = parser.parse_args()
    for mode in ([args.mode] if args.mode else GROUPS):
        verify(args, mode)


if __name__ == '__main__':
    main()
