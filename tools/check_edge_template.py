#!/usr/bin/env python3

import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import re
import subprocess
import threading
import time

import embed_edge_template as edge_templates
import katahex_order


RESULT_RE = re.compile(r"=999\s+(black|white|empty)")
SEED_RESULT_RE = re.compile(r"=900\s+(black|white|empty)")
ERROR_RE = re.compile(r"(?m)^\?")
PV_RE = re.compile(r"=998[ \t]*([^\r\n]*)")
WORK_RE = re.compile(r"=997[ \t]*([^\r\n]*)")
ACTIVE_PROCESSES = set()
ACTIVE_PROCESSES_LOCK = threading.Lock()
MAX_MOHEX_BOARD_SIZE = 19


def make_job(template, to_play, cell, mode):
    embedding = edge_templates.embed(template, to_play)
    fixed = ([('b', point) for point in embedding["red"]]
             + [('w', point) for point in embedding["blue"]])
    return {
        "template": embedding["id"],
        "size": embedding["size"],
        "fixed": fixed,
        "carrier": embedding["carrier"],
        "cell": cell,
        "mode": mode,
    }


def root_side(job):
    side = "b" if job["mode"] == "validity" else "w"
    if len(job.get("line", [])) % 2:
        side = "w" if side == "b" else "b"
    return side


def encode_position(job):
    tokens = []
    side = "b"
    for color, cell in list(job["fixed"]) + [("w", job["cell"])]:
        if color != side:
            tokens.append(":p")
            side = "w" if side == "b" else "b"
        tokens.append(cell)
        side = "w" if side == "b" else "b"
    desired = "b" if job["mode"] == "validity" else "w"
    if side != desired:
        tokens.append(":p")
    for move in job.get("line", []):
        tokens.append(move)
    return "{},{}".format(job["size"], "".join(tokens))


def hint_commands(job, side):
    orders = {}
    for line in job.get("hint_lines", []):
        for depth, move in enumerate(line):
            path = tuple(line[:depth])
            ordered = orders.setdefault(path, [])
            if move not in ordered:
                ordered.append(move)
    return [" ".join(["dfpn-set-order", side, str(len(path))]
                     + list(path) + moves)
            for path, moves in orders.items()]


def position_commands(job):
    commands = [
        "boardsize {}".format(job["size"]),
        "param_dfpn threads {}".format(job.get("solver_threads", 1)),
        "param_solver_vc disabled_pattern " + job["template"],
    ]
    commands.append("clear_board")
    commands.extend(
        "play {} {}".format(color, cell)
        for color, cell in job["fixed"]
    )
    commands.append("play w " + job["cell"])
    side = "b" if job["mode"] == "validity" else "w"
    for move in job.get("line", []):
        commands.append("play {} {}".format(side, move))
        side = "w" if side == "b" else "b"
    return commands, side


def guidance_commands(job, side):
    commands = []
    if job.get("root_order"):
        commands.append("dfpn-set-order {} 0 {}".format(
            side, " ".join(job["root_order"])))
    for order in job.get("tree_orders", []):
        if order["path"]:
            commands.append("dfpn-set-order {} {} {} {}".format(
                side, len(order["path"]), " ".join(order["path"]),
                " ".join(order["moves"])))
    commands.extend(hint_commands(job, side))
    return commands


def initial_solver_commands(job):
    commands, side = position_commands(job)
    commands.extend(guidance_commands(job, side))
    return commands


def solver_commands(job, timeout):
    commands = initial_solver_commands(job)
    commands.append("param_dfpn timelimit {}".format(timeout))
    commands.extend((
        "999 dfpn-solve-state " + root_side(job),
        "998 dfpn-get-pv " + root_side(job),
        "997 dfpn-get-work " + root_side(job),
        "quit",
    ))
    return commands


def solve_with_seeds(job, engine, timeout, seed_timeout):
    """Solve selected descendants before their parent in one DFPN table."""
    started = time.monotonic()
    process = subprocess.Popen(
        [str(engine), "--quiet", "--use-logfile=false"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    with ACTIVE_PROCESSES_LOCK:
        ACTIVE_PROCESSES.add(process)
    stdout = ""
    detail = ""
    winner = "error"
    seed_results = []
    parent_seconds = None
    try:
        for command in initial_solver_commands(job):
            send_gtp(process, command)
        parent_side = root_side(job)
        for index, line in enumerate(job["seed_lines"]):
            seed_started = time.monotonic()
            side = parent_side
            for move in line:
                send_gtp(process, "play {} {}".format(side, move))
                side = "w" if side == "b" else "b"
            send_gtp(process, "param_dfpn timelimit {}".format(seed_timeout))
            response = send_gtp(
                process, "900 dfpn-solve-state " + side)
            match = SEED_RESULT_RE.search(response)
            if not match:
                raise RuntimeError("invalid seeded solve response: " + response)
            expected_winners = job.get("seed_expected", [])
            expected = (expected_winners[index]
                        if index < len(expected_winners) else None)
            if expected and match.group(1) != expected:
                raise RuntimeError(
                    "seed {} returned {}, expected {}".format(
                        ":".join(line), match.group(1), expected))
            seed_results.append({
                "line": line,
                "winner": match.group(1),
                "seconds": round(time.monotonic() - seed_started, 6),
            })
            for _ in line:
                send_gtp(process, "undo")
        send_gtp(process, "param_dfpn timelimit {}".format(timeout))
        parent_started = time.monotonic()
        solve_response = send_gtp(
            process, "999 dfpn-solve-state " + parent_side)
        parent_seconds = time.monotonic() - parent_started
        stdout = solve_response + "\n"
        match = RESULT_RE.search(solve_response)
        if not match:
            raise RuntimeError("invalid MoHex solve response: "
                               + solve_response)
        winner = match.group(1)
        pv_response = send_gtp(
            process, "998 dfpn-get-pv " + parent_side)
        work_response = send_gtp(
            process, "997 dfpn-get-work " + parent_side)
        stdout += pv_response + "\n" + work_response
        send_gtp(process, "quit")
        try:
            process.wait(timeout=60)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            detail = "engine required forced cleanup after valid responses"
        stderr = process.stderr.read()
        if process.returncode and not detail:
            detail = "engine exited with status {}".format(
                process.returncode)
            output = stderr.strip() or stdout.strip()
            if output:
                detail += "\n" + output
            winner = "error"
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        process.kill()
        process.wait()
        stderr = process.stderr.read()
        detail = str(error)
        if stderr.strip():
            detail += "\n" + stderr.strip()
        winner = "error"
    finally:
        with ACTIVE_PROCESSES_LOCK:
            ACTIVE_PROCESSES.discard(process)
    result = {
        "template": job["template"],
        "cell": job["cell"],
        "winner": winner,
        "seconds": round(time.monotonic() - started, 6),
        "detail": detail,
        "seed_results": seed_results,
    }
    if parent_seconds is not None:
        result["parent_seconds"] = round(parent_seconds, 6)
    if job.get("line"):
        result["line"] = job["line"]
    pv_match = PV_RE.search(stdout)
    if pv_match:
        result["pv"] = pv_match.group(1).strip().split()
    work_match = WORK_RE.search(stdout)
    if work_match:
        tokens = work_match.group(1).strip().split()
        if len(tokens) % 2 == 0:
            result["root_work"] = {
                tokens[i]: int(tokens[i + 1])
                for i in range(0, len(tokens), 2)
            }
    return result


def read_gtp_response(process):
    lines = []
    while True:
        line = process.stdout.readline()
        if line == "":
            raise RuntimeError("MoHex closed its output")
        if not line.strip():
            return "\n".join(lines)
        lines.append(line.rstrip("\r\n"))


def send_gtp(process, command):
    process.stdin.write(command + "\n")
    process.stdin.flush()
    response = read_gtp_response(process)
    if response.startswith("?"):
        raise RuntimeError(response)
    return response


def solve_with_refresh(job, engine, timeout, refresh_seconds, kata):
    """Resume one DFPN search while filling missing PV orders with KataHex."""
    started = time.monotonic()
    solver_elapsed = 0.0
    refreshes = 0
    refreshed_positions = 0
    known_orders = {(): list(job.get("root_order", []))}
    known_orders.update(
        (tuple(order["path"]), list(order["moves"]))
        for order in job.get("tree_orders", []))
    broadened_opponent = set()
    process = subprocess.Popen(
        [str(engine), "--quiet", "--use-logfile=false"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    with ACTIVE_PROCESSES_LOCK:
        ACTIVE_PROCESSES.add(process)
    stdout = ""
    stderr = ""
    detail = ""
    winner = "error"
    pv = []
    work = {}
    raw_stream = None
    try:
        for command in initial_solver_commands(job):
            send_gtp(process, command)
        while solver_elapsed < timeout:
            slice_seconds = min(refresh_seconds, timeout - solver_elapsed)
            send_gtp(process, "param_dfpn timelimit {}".format(slice_seconds))
            slice_started = time.monotonic()
            solve_response = send_gtp(
                process, "999 dfpn-solve-state " + root_side(job))
            solver_elapsed += time.monotonic() - slice_started
            stdout = solve_response + "\n"
            match = RESULT_RE.search(solve_response)
            if not match:
                raise RuntimeError("invalid MoHex solve response: "
                                   + solve_response)
            winner = match.group(1)
            pv_response = send_gtp(
                process, "998 dfpn-get-pv " + root_side(job))
            work_response = send_gtp(
                process, "997 dfpn-get-work " + root_side(job))
            stdout += pv_response + "\n" + work_response
            pv_match = PV_RE.search(pv_response)
            pv = pv_match.group(1).strip().split() if pv_match else []
            work_match = WORK_RE.search(work_response)
            if work_match:
                tokens = work_match.group(1).strip().split()
                if len(tokens) % 2 == 0:
                    work = {tokens[i]: int(tokens[i + 1])
                            for i in range(0, len(tokens), 2)}
            if winner != "empty" or solver_elapsed >= timeout:
                break
            missing = []
            for depth in range(1, len(pv) + 1):
                path = tuple(pv[:depth])
                if path not in known_orders:
                    missing.append(path)
            if kata.get("visits") and missing:
                missing = [missing[-1]]
            batches = [missing]
            batch_count = 1 if kata.get("visits") else 2
            for batch_index in range(batch_count):
                paths = batches[batch_index]
                if paths:
                    query_jobs = [
                        dict(job, line=list(job.get("line", [])) + list(path))
                        for path in paths
                    ]
                    if kata.get("visits"):
                        trees = katahex_order.search_tree_many(
                            kata["engine"], kata["config"],
                            kata["model"], query_jobs, kata["visits"],
                            kata["search_threads"],
                            kata["min_node_visits"], kata["max_depth"],
                            kata["tree_cache"])
                        for path, query_job in zip(paths, query_jobs):
                            for node in trees[job_key(query_job)]:
                                absolute = path + tuple(node["path"])
                                moves = node["moves"]
                                if absolute in known_orders or not moves:
                                    continue
                                known_orders[absolute] = moves
                                send_gtp(
                                    process,
                                    "dfpn-set-order {} {} {} {}".format(
                                        root_side(job), len(absolute),
                                        " ".join(absolute), " ".join(moves)))
                                refreshed_positions += 1
                    else:
                        if raw_stream is None:
                            raw_stream = katahex_order.RawNNStream(
                                kata["engine"], kata["config"],
                                kata["model"], job["size"],
                                kata["workers"])
                        rankings = raw_stream.suggest(query_jobs)
                        for path, query_job in zip(paths, query_jobs):
                            items = rankings[job_key(query_job)]
                            side = root_side(job)
                            if len(path) % 2:
                                side = "w" if side == "b" else "b"
                            claimed_side = (
                                "b" if job["mode"] == "validity" else "w")
                            if side == claimed_side:
                                items = katahex_order.prover_order(items)
                            moves = [item["cell"] for item in items]
                            known_orders[path] = moves
                            if moves:
                                send_gtp(
                                    process,
                                    "dfpn-set-order {} {} {} {}".format(
                                        root_side(job), len(path),
                                        " ".join(path), " ".join(moves)))
                                refreshed_positions += 1
                if batch_index == 0:
                    child_paths = []
                    for depth in range(0, len(pv) + 1):
                        path = tuple(pv[:depth])
                        side = root_side(job)
                        if depth % 2:
                            side = "w" if side == "b" else "b"
                        claimed_side = (
                            "b" if job["mode"] == "validity" else "w")
                        if (side == claimed_side or path in broadened_opponent
                                or path not in known_orders):
                            continue
                        broadened_opponent.add(path)
                        child_paths.extend(
                            path + (move,) for move in known_orders[path]
                            if path + (move,) not in known_orders)
                    batches.append(child_paths)
            refreshes += 1
        send_gtp(process, "quit")
        try:
            process.wait(timeout=60)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            detail = "engine required forced cleanup after valid responses"
        stderr = process.stderr.read()
        if process.returncode and not detail:
            detail = "engine exited with status {}".format(
                process.returncode)
            output = stderr.strip() or stdout.strip()
            if output:
                detail += "\n" + output
            winner = "error"
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        process.kill()
        process.wait()
        stderr = process.stderr.read()
        detail = str(error)
        if stderr.strip():
            detail += "\n" + stderr.strip()
        winner = "error"
    finally:
        if raw_stream is not None:
            try:
                raw_stream.close()
            except RuntimeError as error:
                if not detail:
                    detail = str(error)
                    winner = "error"
        with ACTIVE_PROCESSES_LOCK:
            ACTIVE_PROCESSES.discard(process)
    result = {
        "template": job["template"],
        "cell": job["cell"],
        "winner": winner,
        "seconds": round(time.monotonic() - started, 6),
        "solver_seconds": round(solver_elapsed, 6),
        "kata_refreshes": refreshes,
        "kata_refresh_positions": refreshed_positions,
        "detail": detail,
        "pv": pv,
        "root_work": work,
    }
    if job.get("line"):
        result["line"] = job["line"]
    return result


def solve(job, engine, timeout):
    commands = solver_commands(job, timeout)
    started = time.monotonic()
    process = None
    stdout = ""
    stderr = ""
    try:
        process = subprocess.Popen(
            [str(engine), "--quiet", "--use-logfile=false"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        with ACTIVE_PROCESSES_LOCK:
            ACTIVE_PROCESSES.add(process)
        try:
            stdout, stderr = process.communicate(
                "\n".join(commands) + "\n", timeout=timeout + 10)
        except subprocess.TimeoutExpired:
            process.kill()
            stdout, stderr = process.communicate()
            stderr = (stderr + "\nexternal process timeout").strip()
    except OSError as error:
        stderr = str(error)
    finally:
        if process is not None:
            with ACTIVE_PROCESSES_LOCK:
                ACTIVE_PROCESSES.discard(process)
    elapsed = time.monotonic() - started
    match = RESULT_RE.search(stdout)
    if process is None or match is None or ERROR_RE.search(stdout):
        detail = stderr.strip() or stdout.strip()
        if process is not None and process.returncode:
            prefix = "engine exited with status {}".format(process.returncode)
            detail = prefix + (("\n" + detail) if detail else "")
        winner = "error"
    else:
        detail = ("engine required forced cleanup after valid responses"
                  if process.returncode else "")
        winner = match.group(1)
    result = {
        "template": job["template"],
        "cell": job["cell"],
        "winner": winner,
        "seconds": round(elapsed, 6),
        "detail": detail,
    }
    if job.get("line"):
        result["line"] = job["line"]
    pv_match = PV_RE.search(stdout)
    if pv_match:
        result["pv"] = pv_match.group(1).strip().split()
    work_match = WORK_RE.search(stdout)
    if work_match:
        tokens = work_match.group(1).strip().split()
        if len(tokens) % 2 == 0:
            result["root_work"] = {
                tokens[i]: int(tokens[i + 1])
                for i in range(0, len(tokens), 2)
            }
    return result


def job_key(job):
    key = job["template"] + ":" + job["cell"]
    if job.get("line"):
        key += ":" + ":".join(job["line"])
    return key


def run_identity(jobs, inputs):
    stable_jobs = [
        {key: value for key, value in job.items()
         if key != "solver_threads"}
        for job in jobs
    ]
    return {
        "jobs": stable_jobs,
        "inputs": {
            name: {
                "size": path.stat().st_size,
                "modified_ns": path.stat().st_mtime_ns,
            }
            for name, path in inputs.items()
        },
    }


def save_state(path, state):
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(json.dumps(state, indent=2) + "\n", encoding="utf-8")
    temporary.replace(path)


def stop_workers():
    with ACTIVE_PROCESSES_LOCK:
        processes = list(ACTIVE_PROCESSES)
    for process in processes:
        process.terminate()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("templates", nargs="*")
    parser.add_argument("--mode", choices=("validity", "minimality"))
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--recipe", type=Path,
                        help="load a complete move-order reproduction recipe")
    parser.add_argument("--catalog", type=Path,
                        default=edge_templates.DEFAULT_CATALOG)
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    parser.add_argument("--solver-threads", type=int, default=0,
                        help="DFPN threads per position; 0 divides available CPUs")
    parser.add_argument("--timeout", type=float, default=15.0)
    parser.add_argument("--state", type=Path)
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--only", action="append", metavar="TEMPLATE:CELL",
                        help="run only a selected intrusion; may be repeated")
    parser.add_argument("--exclude", action="append", metavar="TEMPLATE:CELL",
                        help="skip a selected intrusion; may be repeated")
    parser.add_argument(
        "--line", action="append", metavar="TEMPLATE:CELL:MOVE[:MOVE...]",
        help="certify a proposed continuation; may be repeated")
    parser.add_argument(
        "--hint-line", action="append",
        metavar="TEMPLATE:CELL:MOVE[:MOVE...]",
        help="prefer a continuation from the current position")
    parser.add_argument(
        "--seed-line", action="append",
        metavar="TEMPLATE:CELL:MOVE[:MOVE...]",
        help="solve a descendant before its parent, retaining the DFPN table")
    parser.add_argument(
        "--seed-timeout", type=float, default=90.0, metavar="SECONDS",
        help="time limit for each seeded descendant")
    parser.add_argument("--kata-engine", type=Path)
    parser.add_argument("--kata-config", type=Path)
    parser.add_argument("--kata-model", type=Path)
    parser.add_argument("--kata-workers", type=int,
                        default=os.cpu_count() or 1)
    parser.add_argument(
        "--kata-refresh", type=float, default=0.0, metavar="SECONDS",
                        help="resume DFPN in slices and order unseen PV positions with raw NN")
    parser.add_argument("--kata-visits", type=int, default=0,
                        help="use a searched Kata tree to order moves")
    parser.add_argument(
        "--kata-preflight", type=float, default=5.0, metavar="SECONDS",
        help="try pure DFPN before initializing KataHex")
    parser.add_argument("--kata-search-threads", type=int,
                        default=os.cpu_count() or 1)
    parser.add_argument("--kata-min-node-visits", type=int, default=2)
    parser.add_argument("--kata-max-depth", type=int, default=64)
    parser.add_argument(
        "--kata-tree-cache", type=Path,
        default=Path.home() / ".cache" / "mohex" / "katahex-trees")
    args = parser.parse_args()
    recipe = None
    if args.recipe:
        try:
            recipe = json.loads(args.recipe.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as error:
            parser.error(str(error))
        if recipe.get("version") != 1:
            parser.error("unsupported recipe version")
        for field in ("template", "cell", "mode", "winner", "position",
                      "seed_lines", "hint_lines", "move_orders"):
            if field not in recipe:
                parser.error("recipe is missing " + field)
        if (not isinstance(recipe["template"], str)
                or not isinstance(recipe["cell"], str)
                or not isinstance(recipe["position"], str)
                or not recipe["template"] or not recipe["cell"]):
            parser.error("recipe template, cell, and position must be strings")
        if recipe["mode"] not in ("validity", "minimality"):
            parser.error("invalid recipe mode")
        if not isinstance(recipe["seed_lines"], list):
            parser.error("recipe seed_lines must be a list")
        for item in recipe["seed_lines"]:
            if (not isinstance(item, dict)
                    or not isinstance(item.get("line"), list)
                    or not all(isinstance(move, str) for move in item["line"])
                    or item.get("winner") not in ("black", "white")):
                parser.error("invalid recipe seed line")
        if (not isinstance(recipe["hint_lines"], list)
                or not all(isinstance(line, list)
                           and all(isinstance(move, str) for move in line)
                           for line in recipe["hint_lines"])):
            parser.error("invalid recipe hint line")
        if not isinstance(recipe["move_orders"], list):
            parser.error("recipe move_orders must be a list")
        if args.mode and recipe["mode"] != args.mode:
            parser.error("recipe mode does not match --mode")
        expected = "black" if recipe["mode"] == "validity" else "white"
        if recipe["winner"] != expected:
            parser.error("recipe winner does not match its mode")
        if args.templates and (len(args.templates) != 1 or
                args.templates[0].lower() != recipe["template"].lower()):
            parser.error("recipe requires template " + recipe["template"])
        if (args.only or args.exclude or args.line or args.hint_line
                or args.seed_line
                or args.kata_engine):
            parser.error("recipe cannot be combined with manual lines or live KataHex")
        target = recipe["template"] + ":" + recipe["cell"]
        args.templates = [recipe["template"]]
        args.mode = recipe["mode"]
        args.only = [target]
        args.hint_line = [target + ":" + ":".join(line)
                          for line in recipe["hint_lines"]]
        args.seed_line = [target + ":" + ":".join(item["line"])
                          for item in recipe["seed_lines"]]
    elif not args.templates or not args.mode:
        parser.error("templates and --mode are required without --recipe")
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.solver_threads < 0 or args.solver_threads > 64:
        parser.error("--solver-threads must be between 0 and 64")
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    if args.seed_timeout <= 0:
        parser.error("--seed-timeout must be positive")
    kata_paths = (args.kata_engine, args.kata_config, args.kata_model)
    if any(kata_paths) and not all(kata_paths):
        parser.error("--kata-engine, --kata-config, and --kata-model"
                     " must be used together")
    for path in kata_paths:
        if path and not path.is_file():
            parser.error("KataHex input file does not exist: " + str(path))
    if args.kata_workers < 1:
        parser.error("--kata-workers must be positive")
    if args.kata_refresh < 0:
        parser.error("--kata-refresh cannot be negative")
    if args.kata_refresh and not all(kata_paths):
        parser.error("--kata-refresh requires KataHex inputs")
    if args.kata_refresh and args.jobs != 1:
        parser.error("--kata-refresh currently requires --jobs 1")
    if args.kata_visits < 0:
        parser.error("--kata-visits cannot be negative")
    if args.kata_visits and not all(kata_paths):
        parser.error("--kata-visits requires KataHex inputs")
    if args.kata_preflight < 0:
        parser.error("--kata-preflight cannot be negative")
    if args.kata_search_threads < 1:
        parser.error("--kata-search-threads must be positive")
    if args.kata_min_node_visits < 1:
        parser.error("--kata-min-node-visits must be positive")
    if args.kata_max_depth < 0:
        parser.error("--kata-max-depth cannot be negative")
    if not args.engine.is_file():
        parser.error("engine does not exist: " + str(args.engine))

    to_play, catalog = edge_templates.load_catalog(args.catalog)
    if to_play != "blue":
        parser.error("the checker requires a blue-to-play template catalog")
    jobs = []
    template_ids = []
    for name in args.templates:
        try:
            template = catalog[name.lower()]
        except KeyError:
            parser.error("unknown template: " + name)
        embedding = edge_templates.embed(template, to_play)
        if embedding["size"] > MAX_MOHEX_BOARD_SIZE:
            parser.error("template {} requires board size {}; MoHex supports"
                         " at most {}".format(
                             embedding["id"], embedding["size"],
                             MAX_MOHEX_BOARD_SIZE))
        template_ids.append(embedding["id"])
        red = set(embedding["red"])
        jobs.extend(
            make_job(template, to_play, cell, args.mode)
            for cell in embedding["carrier"]
            if cell not in red
        )
    if args.only:
        selected = {value.lower() for value in args.only}
        available = {job_key(job).lower() for job in jobs}
        missing = selected - available
        if missing:
            parser.error("unknown selected intrusion: " + sorted(missing)[0])
        jobs = [job for job in jobs if job_key(job).lower() in selected]
    if args.exclude:
        excluded = {value.lower() for value in args.exclude}
        available = {job_key(job).lower() for job in jobs}
        missing = excluded - available
        if missing:
            parser.error("unknown excluded intrusion: " + sorted(missing)[0])
        jobs = [job for job in jobs if job_key(job).lower() not in excluded]
    if args.line:
        continuations = []
        for value in args.line:
            parts = value.lower().split(":")
            if len(parts) < 3 or not all(parts):
                parser.error(
                    "line must be TEMPLATE:CELL:MOVE[:MOVE...]: " + value)
            key = ":".join(parts[:2])
            continuations.append((key, parts[2:]))
        available = {(job["template"] + ":" + job["cell"]).lower(): job
                     for job in jobs}
        missing = {key for key, _ in continuations} - set(available)
        if missing:
            parser.error("unknown line position: " + sorted(missing)[0])
        selected_jobs = []
        for key, line in continuations:
            job = available[key]
            occupied = ({cell for _, cell in job["fixed"]}
                        | {job["cell"]} | set(job.get("line", [])))
            for move in line:
                if move not in set(job["carrier"]) - occupied:
                    parser.error("line move is not an empty carrier cell: " + move)
                occupied.add(move)
            selected_jobs.append(dict(job, line=line))
        jobs = selected_jobs
    if args.hint_line:
        available = {(job["template"] + ":" + job["cell"]).lower(): job
                     for job in jobs}
        for value in args.hint_line:
            parts = value.lower().split(":")
            if len(parts) < 3 or not all(parts):
                parser.error(
                    "hint line must be TEMPLATE:CELL:MOVE[:MOVE...]: "
                    + value)
            key = ":".join(parts[:2])
            if key not in available:
                parser.error("unknown hint position: " + key)
            job = available[key]
            line = parts[2:]
            occupied = ({cell for _, cell in job["fixed"]}
                        | {job["cell"]} | set(job.get("line", [])))
            for move in line:
                if move not in set(job["carrier"]) - occupied:
                    parser.error("hint move is not an empty carrier cell: "
                                 + move)
                occupied.add(move)
            job.setdefault("hint_lines", []).append(line)
    if args.seed_line:
        available = {(job["template"] + ":" + job["cell"]).lower(): job
                     for job in jobs}
        for value in args.seed_line:
            parts = value.lower().split(":")
            if len(parts) < 3 or not all(parts):
                parser.error(
                    "seed line must be TEMPLATE:CELL:MOVE[:MOVE...]: "
                    + value)
            key = ":".join(parts[:2])
            if key not in available:
                parser.error("unknown seed position: " + key)
            job = available[key]
            line = parts[2:]
            occupied = ({cell for _, cell in job["fixed"]}
                        | {job["cell"]} | set(job.get("line", [])))
            for move in line:
                if move not in set(job["carrier"]) - occupied:
                    parser.error("seed move is not an empty carrier cell: "
                                 + move)
                occupied.add(move)
            job.setdefault("seed_lines", []).append(line)
    if recipe:
        job = jobs[0]
        if encode_position(job) != recipe["position"]:
            parser.error("recipe position does not match the template catalog")
        carrier = set(job["carrier"])
        occupied = ({cell for _, cell in job["fixed"]} | {job["cell"]})
        orders = []
        seen_paths = set()
        for item in recipe["move_orders"]:
            if not isinstance(item, dict):
                parser.error("recipe move orders must be objects")
            path = item.get("path")
            moves = item.get("moves")
            if (not isinstance(path, list) or not isinstance(moves, list)
                    or not all(isinstance(move, str) for move in path + moves)):
                parser.error("recipe move orders must contain path and moves lists")
            if tuple(path) in seen_paths:
                parser.error("recipe contains a duplicate move-order path")
            seen_paths.add(tuple(path))
            used = set(occupied)
            for move in path:
                if move not in carrier - used:
                    parser.error("illegal recipe path move: " + move)
                used.add(move)
            ordered = set()
            for move in moves:
                if move not in carrier - used or move in ordered:
                    parser.error("illegal recipe ordered move: " + move)
                ordered.add(move)
            orders.append({"path": path, "moves": moves})
        roots = [item for item in orders if not item["path"]]
        if len(roots) != 1:
            parser.error("recipe must contain exactly one root move order")
        job["root_order"] = roots[0]["moves"]
        job["tree_orders"] = [item for item in orders if item["path"]]
        job["seed_expected"] = [item.get("winner")
                                for item in recipe["seed_lines"]]
    solver_threads = args.solver_threads or min(
        64, max(1, (os.cpu_count() or 1) // args.jobs))
    for job in jobs:
        job["solver_threads"] = solver_threads

    state = {
        "version": 2,
        "mode": args.mode,
        "templates": template_ids,
        "run": run_identity(jobs, {
            "engine": args.engine,
            "catalog": args.catalog,
            "vc_patterns": edge_templates.ROOT / "share" / "vc-patterns.txt",
            "edge_patterns": (edge_templates.ROOT / "share"
                              / "edge-template-vc-patterns.txt"),
            "checker": Path(__file__),
            "embedding": Path(edge_templates.__file__),
        }),
        "results": {},
    }
    if args.state and args.state.exists():
        saved = json.loads(args.state.read_text(encoding="utf-8"))
        for field in ("version", "mode", "templates", "run"):
            if saved.get(field) != state[field]:
                parser.error("state file does not match this run: " + field)
        state = saved

    results_by_key = state["results"]
    pending = [
        job for job in jobs
        if results_by_key.get(job_key(job), {}).get("winner")
        not in ("black", "white")
    ]
    run_started = time.monotonic()
    kata_seconds = 0.0
    preflight_solver_seconds = 0.0
    suggestions = {}
    search_trees = {}
    initial_cached = len(jobs) - len(pending)
    if (args.kata_engine and args.kata_visits
            and args.kata_preflight and pending):
        preflight_started = time.monotonic()
        with concurrent.futures.ThreadPoolExecutor(
                max_workers=args.jobs) as pool:
            attempts = {}
            for job in pending:
                attempts[pool.submit(
                    solve, job, args.engine,
                    min(args.timeout, args.kata_preflight))] = job
            for future in concurrent.futures.as_completed(attempts):
                result = future.result()
                if result["winner"] in ("black", "white"):
                    results_by_key[job_key(result)] = result
        preflight_solver_seconds = time.monotonic() - preflight_started
        pending = [job for job in pending
                   if job_key(job) not in results_by_key]
        if not args.json:
            print("preflight: {} solved, {} need searched Kata trees".format(
                len(jobs) - initial_cached - len(pending), len(pending)),
                flush=True)
    if args.kata_engine:
        kata_started = time.monotonic()
        try:
            if args.kata_visits:
                search_trees = katahex_order.search_tree_many(
                    args.kata_engine, args.kata_config, args.kata_model,
                    pending, args.kata_visits, args.kata_search_threads,
                    args.kata_min_node_visits, args.kata_max_depth,
                    args.kata_tree_cache)
            else:
                suggestions = katahex_order.suggest_many(
                    args.kata_engine, args.kata_config, args.kata_model,
                    pending, args.kata_workers)
            if not args.json and not args.kata_visits:
                for job in pending:
                    items = suggestions[job_key(job)]
                    confidence = items[0]["root_winrate"] if items else 0.0
                    print("[kata-order] {} {}: {:.1%}; {} legal moves ranked".format(
                        job["template"], job["cell"], confidence,
                        len(items)),
                        flush=True)
            if not args.json and args.kata_visits:
                for job in pending:
                    nodes = search_trees[job_key(job)]
                    print("[kata-order] {} {}: {:.1%}; {} searched nodes".format(
                        job["template"], job["cell"],
                        nodes[0]["red_winrate"], len(nodes)), flush=True)
        except (OSError, RuntimeError, ValueError,
                json.JSONDecodeError) as error:
            parser.error(str(error))
        kata_seconds += time.monotonic() - kata_started
    ready = len(jobs) - len(pending)
    preflight_solved = ready - initial_cached
    if args.state:
        save_state(args.state, state)
    if not args.json:
        print("{}: {} pending, {} cached, {} preflight, {} workers".format(
            args.mode, len(pending), initial_cached, preflight_solved,
            args.jobs), flush=True)

    started = time.monotonic()
    completed = ready
    pool = concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs)
    futures = {}
    for job in pending:
        if args.kata_engine:
            if args.kata_visits:
                nodes = search_trees[job_key(job)]
                root = nodes[0]
                descendants = [node for node in nodes[1:] if node["moves"]]
                guided_job = dict(
                    job, root_order=root["moves"], tree_orders=descendants)
                kata_info = nodes
            else:
                items = suggestions[job_key(job)]
                if root_side(job) == (
                        "b" if job["mode"] == "validity" else "w"):
                    items = katahex_order.prover_order(items)
                guided_job = dict(
                    job, root_order=[item["cell"] for item in items])
                kata_info = items
            if args.kata_refresh:
                kata = {
                    "engine": args.kata_engine,
                    "config": args.kata_config,
                    "model": args.kata_model,
                    "workers": args.kata_workers,
                    "visits": args.kata_visits,
                    "search_threads": args.kata_search_threads,
                    "min_node_visits": args.kata_min_node_visits,
                    "max_depth": args.kata_max_depth,
                    "tree_cache": args.kata_tree_cache,
                }
                future = pool.submit(
                    solve_with_refresh, guided_job, args.engine, args.timeout,
                    args.kata_refresh, kata)
            else:
                solver = solve_with_seeds if guided_job.get("seed_lines") else solve
                solver_args = ((guided_job, args.engine, args.timeout,
                                args.seed_timeout)
                               if guided_job.get("seed_lines") else
                               (guided_job, args.engine, args.timeout))
                future = pool.submit(solver, *solver_args)
            futures[future] = (job, kata_info)
        else:
            solver = solve_with_seeds if job.get("seed_lines") else solve
            solver_args = ((job, args.engine, args.timeout, args.seed_timeout)
                           if job.get("seed_lines") else
                           (job, args.engine, args.timeout))
            future = pool.submit(solver, *solver_args)
            futures[future] = (job, [])
    interrupted = False
    try:
        for future in concurrent.futures.as_completed(futures):
            result = future.result()
            _, kata_items = futures[future]
            if kata_items:
                if args.kata_visits:
                    result["kata_root_winrate"] = kata_items[0]["red_winrate"]
                    result["kata_tree_nodes"] = len(kata_items)
                    result["kata_tree_orders"] = sum(
                        bool(node["moves"]) for node in kata_items)
                else:
                    result["kata_root_winrate"] = kata_items[0]["root_winrate"]
                    result["kata_order"] = [item["cell"] for item in kata_items]
            results_by_key[job_key(result)] = result
            completed += 1
            if args.state:
                save_state(args.state, state)
            if not args.json:
                print("[{}/{}] {} {}: {} ({:.3f}s)".format(
                    completed, len(jobs), result["template"],
                    result["cell"], result["winner"], result["seconds"]),
                    flush=True)
    except KeyboardInterrupt:
        interrupted = True
        stop_workers()
        for future in futures:
            future.cancel()
    finally:
        pool.shutdown(wait=True)
    solver_seconds = preflight_solver_seconds + time.monotonic() - started
    elapsed = time.monotonic() - run_started
    results = [
        results_by_key[job_key(job)]
        for job in jobs
        if job_key(job) in results_by_key
    ]

    report = {
        "mode": args.mode,
        "jobs": args.jobs,
        "solver_threads": solver_threads,
        "timeout": args.timeout,
        "seconds": round(elapsed, 6),
        "kata_seconds": round(kata_seconds, 6),
        "solver_seconds": round(solver_seconds, 6),
        "cached": initial_cached,
        "preflight_solved": preflight_solved,
        "interrupted": interrupted,
        "results": results,
    }
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print("{}: {}/{} cells recorded in {:.3f}s with {} workers"
              " ({} cached)".format(
                  args.mode, len(results), len(jobs), elapsed, args.jobs,
                  initial_cached))
        expected = "black" if args.mode == "validity" else "white"
        for template in dict.fromkeys(result["template"] for result in results):
            group = [result for result in results
                     if result["template"] == template]
            counts = {
                winner: sum(result["winner"] == winner for result in group)
                for winner in ("white", "black", "empty", "error")
            }
            print("{}: {}".format(
                template,
                " ".join("{}={}".format(key, value)
                         for key, value in counts.items() if value),
            ))
            for result in group:
                if result["winner"] != expected:
                    print("  {}: {} ({:.3f}s)".format(
                        result["cell"], result["winner"], result["seconds"]))
                    if result.get("detail"):
                        print("    {}".format(
                            result["detail"].replace("\n", "\n    ")))
    if interrupted:
        return 130
    expected = "black" if args.mode == "validity" else "white"
    if len(results) != len(jobs) or any(
            result["winner"] != expected for result in results):
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
