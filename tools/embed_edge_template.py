#!/usr/bin/env python3

import argparse
import heapq
import json
from pathlib import Path


NEIGHBORS = ((1, 0), (-1, 0), (0, 1), (0, -1), (1, -1), (-1, 1))
ROOT = Path(__file__).resolve().parents[1]
DEFAULT_CATALOG = ROOT / "share" / "edge_templates.json"


def parse_cell(cell):
    split = 0
    while split < len(cell) and cell[split].isalpha():
        split += 1
    if split == 0 or split == len(cell):
        raise ValueError("invalid cell: " + cell)
    col = 0
    for char in cell[:split].lower():
        col = col * 26 + ord(char) - ord("a") + 1
    return col, int(cell[split:])


def format_cell(point):
    col, row = point
    letters = ""
    while col:
        col, rem = divmod(col - 1, 26)
        letters = chr(ord("a") + rem) + letters
    return letters + str(row)


def on_segment(point, start, end):
    cross = ((end[0] - start[0]) * (point[1] - start[1])
             - (end[1] - start[1]) * (point[0] - start[0]))
    return (cross == 0
            and min(start[0], end[0]) <= point[0] <= max(start[0], end[0])
            and min(start[1], end[1]) <= point[1] <= max(start[1], end[1]))


def inside_polygon(point, polygon):
    if len(polygon) == 1:
        return point == polygon[0]
    inside = False
    previous = polygon[-1]
    for current in polygon:
        if on_segment(point, previous, current):
            return True
        if ((current[1] > point[1]) != (previous[1] > point[1])):
            crossing = ((previous[0] - current[0])
                        * (point[1] - current[1])
                        / (previous[1] - current[1]) + current[0])
            if point[0] < crossing:
                inside = not inside
        previous = current
    return inside


def adjacent(point, size):
    for dc, dr in NEIGHBORS:
        other = point[0] + dc, point[1] + dr
        if 1 <= other[0] <= size and 1 <= other[1] <= size:
            yield other


def expand_template(template):
    width = template["width"]
    height = template["height"]
    polygon = [parse_cell(cell) for cell in template["carrier_polygon"]]
    if width < 1 or height < 1:
        raise ValueError(template["id"] + ": dimensions must be positive")
    if not all(1 <= col <= width and 1 <= row <= height
               for col, row in polygon):
        raise ValueError(template["id"] + ": polygon point outside dimensions")
    carrier = {
        (col, row)
        for col in range(1, width + 1)
        for row in range(1, height + 1)
        if inside_polygon((col, row), polygon)
    }
    excluded = {parse_cell(cell) for cell in template["excluded"]}
    if not excluded <= carrier:
        raise ValueError(template["id"] + ": excluded cell outside carrier")
    carrier -= excluded
    red = {parse_cell(cell) for cell in template["red"]}
    if not red <= carrier:
        raise ValueError(template["id"] + ": red stone outside carrier")
    return carrier, red


def connected_between(stones, size, first_edge, second_edge):
    starts = [point for point in stones if first_edge(point, size)]
    seen = set(starts)
    stack = list(starts)
    while stack:
        point = stack.pop()
        if second_edge(point, size):
            return True
        for other in adjacent(point, size):
            if other in stones and other not in seen:
                seen.add(other)
                stack.append(other)
    return False


def connector_path(carrier, source, boundary, size):
    source_frontier = set(source)
    for stone in source:
        source_frontier.update(adjacent(stone, size))

    def permitted(point):
        if point in source:
            return True
        if point in carrier:
            return False
        touched = set(adjacent(point, size)) & carrier
        return touched <= source_frontier

    queue = []
    best = {}
    previous = {}
    for stone in sorted(source):
        cost = (0, 0)
        best[stone] = cost
        heapq.heappush(queue, (cost, stone))
    target = None
    while queue:
        cost, point = heapq.heappop(queue)
        if best.get(point) != cost:
            continue
        if point[1] == 1:
            target = point
            break
        for other in adjacent(point, size):
            if not permitted(other):
                continue
            next_cost = (cost[0] + (other in boundary), cost[1] + 1)
            if next_cost < best.get(other, (10**9, 10**9)):
                best[other] = next_cost
                previous[other] = point
                heapq.heappush(queue, (next_cost, other))
    if target is None:
        raise ValueError("no connector path from the template stone to north")
    path = {target}
    while target not in source:
        target = previous[target]
        path.add(target)
    return path


def south_component(red, blue, size):
    empty = {
        (col, row)
        for col in range(1, size + 1)
        for row in range(1, size + 1)
        if (col, row) not in red and (col, row) not in blue
    }
    seen = {point for point in empty if point[1] == size}
    stack = list(seen)
    while stack:
        point = stack.pop()
        for other in adjacent(point, size):
            if other in empty and other not in seen:
                seen.add(other)
                stack.append(other)
    return seen


def embed(template, to_play="blue"):
    carrier, source = expand_template(template)
    size = max(template["width"], template["height"])
    offset = size - template["height"]
    translate = lambda point: (point[0], point[1] + offset)
    carrier = {translate(point) for point in carrier}
    source = {translate(point) for point in source}
    boundary = {
        other
        for point in carrier
        for other in adjacent(point, size)
        if other not in carrier
    }
    boundary.update(
        (col, size)
        for col in range(1, size + 1)
        if (col, size) not in carrier
    )
    connector = connector_path(carrier, source, boundary, size)
    red = source | connector
    blue = boundary - red
    expected_empty = carrier - source
    actual_empty = south_component(red, blue, size)
    if actual_empty != expected_empty:
        raise ValueError(template["id"] + ": boundary does not isolate the carrier")
    west = lambda point, board_size: point[0] == 1
    east = lambda point, board_size: point[0] == board_size
    if connected_between(blue, size, west, east):
        raise ValueError(template["id"] + ": blue boundary already wins")
    return {
        "id": template["id"],
        "size": size,
        "to_play": to_play,
        "carrier": sorted(map(format_cell, carrier), key=parse_cell),
        "red": sorted(map(format_cell, red), key=parse_cell),
        "blue": sorted(map(format_cell, blue), key=parse_cell),
        "connector": sorted(map(format_cell, connector), key=parse_cell),
        "gates": sorted(map(format_cell, connector & boundary), key=parse_cell),
    }


def hexworld_url(embedding):
    tokens = []
    side = "red"
    for color in ("red", "blue"):
        for cell in embedding[color]:
            if side != color:
                tokens.append(":p")
                side = "blue" if side == "red" else "red"
            tokens.append(cell)
            side = "blue" if side == "red" else "red"
    while side != embedding["to_play"]:
        tokens.append(":p")
        side = "blue" if side == "red" else "red"
    return "https://hexworld.org/board/#{}c1,{}".format(
        embedding["size"], "".join(tokens))


def htp(embedding):
    lines = ["boardsize {}".format(embedding["size"]), "clear_board"]
    lines.extend("play b " + cell for cell in embedding["red"])
    lines.extend("play w " + cell for cell in embedding["blue"])
    return "\n".join(lines)


def load_catalog(path):
    with path.open(encoding="utf-8") as stream:
        data = json.load(stream)
    catalog = {}
    for template in data["templates"]:
        for name in (template["id"], *template.get("aliases", [])):
            key = name.lower()
            if key in catalog:
                raise ValueError("duplicate template name: " + name)
            catalog[key] = template
    return data["to_play"], catalog


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("template", nargs="?")
    parser.add_argument("--catalog", type=Path, default=DEFAULT_CATALOG)
    parser.add_argument("--format", choices=("hexworld", "htp", "json"), default="hexworld")
    parser.add_argument("--list", action="store_true")
    args = parser.parse_args()
    to_play, catalog = load_catalog(args.catalog)
    if args.list:
        print("\n".join(dict.fromkeys(
            template["id"] for template in catalog.values())))
        return
    if not args.template:
        parser.error("template is required unless --list is used")
    try:
        template = catalog[args.template.lower()]
    except KeyError:
        parser.error("unknown template: " + args.template)
    embedding = embed(template, to_play)
    if args.format == "hexworld":
        print(hexworld_url(embedding))
    elif args.format == "htp":
        print(htp(embedding))
    else:
        print(json.dumps(embedding, indent=2))


if __name__ == "__main__":
    main()
