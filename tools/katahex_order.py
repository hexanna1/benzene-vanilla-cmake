#!/usr/bin/env python3

import json
from pathlib import Path
import subprocess


FNV1A_OFFSET_BASIS = 14695981039346656037
FNV1A_PRIME = 1099511628211


def fnv1a64(data):
    value = FNV1A_OFFSET_BASIS
    for byte in data:
        value ^= byte
        value = (value * FNV1A_PRIME) & 0xffffffffffffffff
    return value


def job_key(job):
    key = job["template"] + ":" + job["cell"]
    if job.get("line"):
        key += ":" + ":".join(job["line"])
    return key


def encode_position(job):
    tokens = []
    side = "b"
    moves = list(job["fixed"]) + [("w", job["cell"])]
    for color, cell in moves:
        if color != side:
            tokens.append(":p")
            side = opposite(side)
        tokens.append(cell)
        side = opposite(side)
    desired = "b" if job["mode"] == "validity" else "w"
    if side != desired:
        tokens.append(":p")
        side = opposite(side)
    for move in job.get("line", []):
        tokens.append(move)
        side = opposite(side)
    return "{},{}".format(job["size"], "".join(tokens))


def opposite(side):
    return "w" if side == "b" else "b"


def adjacent(first, second):
    ax, ay = ord(first[0]) - ord("a"), int(first[1:])
    bx, by = ord(second[0]) - ord("a"), int(second[1:])
    return (bx - ax, by - ay) in {
        (-1, 0), (1, 0), (0, -1), (0, 1), (-1, 1), (1, -1)}


def prover_order(items):
    """Demote broad policy plateaus that behave like waiting-move regions."""
    if len(items) < 4 or items[0]["prior"] <= 0:
        return items
    cutoff = items[0]["prior"] * 0.2
    candidates = [item for item in items if item["prior"] >= cutoff]
    if len(candidates) < 4:
        return items
    remaining = {item["cell"] for item in candidates}
    component_size = {}
    while remaining:
        start = remaining.pop()
        component = {start}
        frontier = [start]
        while frontier:
            cell = frontier.pop()
            neighbors = {other for other in remaining
                         if adjacent(cell, other)}
            remaining.difference_update(neighbors)
            component.update(neighbors)
            frontier.extend(neighbors)
        for cell in component:
            component_size[cell] = len(component)
    if len(set(component_size.values())) == 1:
        return items
    preferred = sorted(
        candidates,
        key=lambda item: (component_size[item["cell"]], item["rank"]))
    candidate_cells = set(component_size)
    return preferred + [item for item in items
                        if item["cell"] not in candidate_cells]


def command(engine, config, model, size, top_n, workers):
    return [
        str(engine), "batchrawnn",
        "-config", str(config),
        "-model", str(model),
        "-board-size", str(size),
        "-top-n", str(top_n),
        "-workers", str(workers),
    ]


def tree_command(engine, config, model, size, visits, workers,
                 threads_per_search, min_node_visits, max_depth):
    return [
        str(engine), "batchsearchtree",
        "-config", str(config),
        "-model", str(model),
        "-board-size", str(size),
        "-visits", str(visits),
        "-workers", str(workers),
        "-threads-per-search", str(threads_per_search),
        "-min-node-visits", str(min_node_visits),
        "-max-depth", str(max_depth),
    ]


def parse_payload(payload, job):
    error = str(payload.get("error") or "").strip()
    if error:
        raise RuntimeError(error)
    red_winrate = payload.get("r")
    moves = payload.get("m")
    if not isinstance(red_winrate, int) or not isinstance(moves, list):
        raise RuntimeError("invalid KataHex batchrawnn response")
    occupied = ({cell for _, cell in job["fixed"]}
                | {job["cell"]} | set(job.get("line", [])))
    allowed = set(job["carrier"]) - occupied
    suggestions = []
    for global_rank, row in enumerate(moves, 1):
        if not isinstance(row, list) or len(row) < 2:
            raise RuntimeError("invalid KataHex policy row")
        cell = str(row[0]).lower()
        prior = row[1]
        if cell not in allowed:
            continue
        if not isinstance(prior, int):
            raise RuntimeError("invalid KataHex policy probability")
        suggestions.append({
            "cell": cell,
            "rank": len(suggestions) + 1,
            "global_rank": global_rank,
            "prior": prior / 1_000_000,
            "root_winrate": red_winrate / 1_000_000,
        })
    return suggestions


def run_batch(engine, config, model, size, top_n, workers, positions):
    if not positions:
        return []
    process = subprocess.run(
        command(engine, config, model, size, top_n, workers),
        input="".join(position + "\n" for position in positions),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    lines = [line for line in process.stdout.splitlines() if line.strip()]
    if len(lines) != len(positions):
        detail = process.stderr.strip().splitlines()
        suffix = ": " + detail[-1] if detail else ""
        raise RuntimeError(
            "KataHex returned {} results for {} positions{}".format(
                len(lines), len(positions), suffix))
    payloads = []
    for position, line in zip(positions, lines):
        payload = json.loads(line)
        if payload.get("position") != position:
            raise RuntimeError("KataHex returned results out of order")
        error = str(payload.get("error") or "").strip()
        if error:
            raise RuntimeError(error)
        payloads.append(payload)
    if process.returncode:
        detail = process.stderr.strip()
        raise RuntimeError(detail or "KataHex batchrawnn failed")
    return payloads


def suggest_many(engine, config, model, jobs, workers):
    results = {}
    jobs_by_size = {}
    for job in jobs:
        jobs_by_size.setdefault(job["size"], []).append(job)
    for size, group in jobs_by_size.items():
        positions = [encode_position(job) for job in group]
        payloads = run_batch(
            engine, config, model, size, size * size + 1, workers, positions)
        for job, payload in zip(group, payloads):
            key = job_key(job)
            results[key] = parse_payload(payload, job)
    return results


class RawNNStream:
    """One resident KataHex process serving successive raw-NN batches."""

    def __init__(self, engine, config, model, size, workers):
        self.size = size
        self.process = subprocess.Popen(
            command(engine, config, model, size, size * size + 1, workers)
            + ["-stream"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )

    def suggest(self, jobs):
        positions = [encode_position(job) for job in jobs]
        self.process.stdin.write("".join(position + "\n"
                                         for position in positions) + "\n")
        self.process.stdin.flush()
        results = {}
        for job, position in zip(jobs, positions):
            line = self.process.stdout.readline()
            if not line:
                detail = self.process.stderr.read().strip()
                raise RuntimeError(detail or "KataHex raw-NN stream stopped")
            payload = json.loads(line)
            if payload.get("position") != position:
                raise RuntimeError("KataHex returned results out of order")
            results[job_key(job)] = parse_payload(payload, job)
        return results

    def close(self):
        if self.process.poll() is None:
            self.process.stdin.close()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        detail = self.process.stderr.read().strip()
        if self.process.returncode:
            raise RuntimeError(detail or "KataHex raw-NN stream failed")


def tree_cache_key(request, engine, config, model, visits,
                   min_node_visits, max_depth):
    files = []
    for path in (engine, config, model):
        stat = Path(path).stat()
        files.append([stat.st_size, stat.st_mtime_ns])
    value = {
        "request": request,
        "files": files,
        "visits": visits,
        "min_node_visits": min_node_visits,
        "max_depth": max_depth,
    }
    encoded = json.dumps(value, sort_keys=True, separators=(",", ":"))
    return "{:016x}".format(fnv1a64(encoded.encode("utf-8")))


def search_tree_many(engine, config, model, jobs, visits, search_threads,
                     min_node_visits, max_depth, cache_dir):
    results = {}
    cache_dir = Path(cache_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    jobs_by_size = {}
    for job in jobs:
        jobs_by_size.setdefault(job["size"], []).append(job)
    for size, group in jobs_by_size.items():
        requests = []
        for job in group:
            occupied = ({cell for _, cell in job["fixed"]}
                        | {job["cell"]} | set(job.get("line", [])))
            requests.append({
                "position": encode_position(job),
                "allowed": [cell for cell in job["carrier"]
                            if cell not in occupied],
            })
        payloads = [None] * len(group)
        missing = []
        for index, request in enumerate(requests):
            digest = tree_cache_key(
                request, engine, config, model, visits,
                min_node_visits, max_depth)
            path = cache_dir / (digest + ".json")
            if path.is_file():
                payloads[index] = json.loads(path.read_text(encoding="utf-8"))
            else:
                missing.append((index, path))
        workers = min(max(1, len(missing)), search_threads)
        threads_per_search = max(1, search_threads // workers)
        if missing:
            process = subprocess.run(
                tree_command(engine, config, model, size, visits, workers,
                             threads_per_search,
                             min_node_visits, max_depth),
                input="".join(json.dumps(requests[index]) + "\n"
                              for index, _ in missing),
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            lines = [line for line in process.stdout.splitlines()
                     if line.strip()]
            if len(lines) != len(missing):
                detail = process.stderr.strip().splitlines()
                suffix = ": " + detail[-1] if detail else ""
                raise RuntimeError(
                    "KataHex returned {} trees for {} positions{}".format(
                        len(lines), len(missing), suffix))
            if process.returncode:
                raise RuntimeError(process.stderr.strip()
                                   or "KataHex batchsearchtree failed")
            for (index, path), line in zip(missing, lines):
                payload = json.loads(line)
                if payload.get("position") != requests[index]["position"]:
                    raise RuntimeError("KataHex returned trees out of order")
                error = str(payload.get("error") or "").strip()
                if error:
                    raise RuntimeError(error)
                payloads[index] = payload
                temporary = path.with_name(path.name + ".tmp")
                temporary.write_text(
                    json.dumps(payload, separators=(",", ":")) + "\n",
                    encoding="utf-8")
                temporary.replace(path)
        for job, request, payload in zip(group, requests, payloads):
            if payload.get("position") != request["position"]:
                raise RuntimeError("cached KataHex tree has wrong position")
            error = str(payload.get("error") or "").strip()
            if error:
                raise RuntimeError(error)
            nodes = payload.get("nodes")
            if not isinstance(nodes, list) or not nodes:
                raise RuntimeError("invalid KataHex search tree")
            allowed = set(job["carrier"])
            clean = []
            for node in nodes:
                path = [str(move).lower() for move in node.get("path", [])]
                moves = [str(item["move"]).lower()
                         for item in node.get("moves", [])]
                if any(move not in allowed for move in path + moves):
                    raise RuntimeError("KataHex tree escaped the carrier")
                clean.append({
                    "path": path,
                    "moves": moves,
                    "to_play": str(node["toPlay"]),
                    "visits": int(node["visits"]),
                    "red_winrate": float(node["redWinrate"]),
                })
            results[job_key(job)] = clean
    return results
