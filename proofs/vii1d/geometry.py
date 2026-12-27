"""Transfer VII1d proofs by embedding and local comparison."""
from functools import cache
from itertools import combinations

from embed_edge_template import NEIGHBORS, adjacent, expand_template, format_cell, parse_cell


def around(points):
    return {(x + a, y + b) for x, y in points for a, b in NEIGHBORS}


def projection(template, size, anchor, reflect):
    origin = parse_cell(template["red"][0])

    def translate(point):
        x, y = point
        dx, dy = x - origin[0], y - origin[1]
        return (anchor[0] + (-dx - dy if reflect else dx), size - template["height"] + y)

    return translate


def component(points, black):
    while True:
        expanded = points | (around(points) & black)
        if expanded == points:
            return points
        points = expanded


def verify_placement(board, donor, lift):
    """Preserve donor adjacencies, allowing connections through a shared goal."""
    carrier = set(map(parse_cell, board["carrier"]))
    root = carrier & set(map(parse_cell, board["red"]))
    move = parse_cell(lift["move"])
    if (move not in carrier - root or donor.get("candidate")
            or donor["id"] == board["id"]):
        raise ValueError("invalid placement or donor")
    friendly = root | {move}
    joined = component({min(root)}, friendly)
    if not root <= joined:
        raise ValueError("target source is not connected")
    private = carrier.copy()
    for pair in lift["bridges"]:
        guards = set(map(parse_cell, pair))
        if len(guards) != 2 or not guards <= (private - friendly) & around(joined):
            raise ValueError("bridge guards must be fresh liberties of the joined groups")
        before = joined
        for point in friendly - joined:
            group = component({point}, friendly)
            if guards <= around(group):
                joined = joined | group
        if before == joined:
            raise ValueError("no common fixed group at far side of bridge")
        private -= guards

    full, fixed = expand_template(donor)
    anchor = parse_cell(lift["anchor"])
    translate = projection(donor, board["size"], anchor, lift["reflect"])
    if (translate(parse_cell(donor["red"][0])) != anchor
            or not set(map(translate, fixed)) <= joined):
        raise ValueError("template source is not wired")
    mapping = {p: translate(p) for p in full - fixed}
    for original, actual in lift["remap"].items():
        p = parse_cell(original)
        if p not in mapping:
            raise ValueError("replacement is not a donor vacancy")
        mapping[p] = parse_cell(actual)
    image = set(mapping.values())
    if len(image) != len(mapping) or not image <= private:
        raise ValueError("template moves must be distinct and disjoint from attacks and bridges")
    # Bridge-linked groups share the same source contacts.
    top = around(joined) | joined
    bottom = {p for p in carrier if p[1] == board["size"]}
    source_ports = around(fixed)
    for point, actual in mapping.items():
        if point in source_ports and actual not in top:
            raise ValueError("lost source port")
        if point[1] == donor["height"] and actual not in bottom:
            raise ValueError("lost South port")
        contacts = around({actual})
        if actual in top:
            contacts |= top
        if actual in bottom:
            contacts |= bottom
        if any(mapping[p] not in contacts for p in around({point}) & mapping.keys()):
            raise ValueError("lost playable edge")
    return {format_cell(p) for p in (image - friendly) | (carrier - private)}


def intrusion_coverage(board, catalog, donors, replies):
    """A Black response covers any White intrusion outside its support."""
    free = set(board['carrier']) - set(board['red'])
    covered = set()
    for reply in replies:
        if reply['donor'] not in donors:
            raise ValueError('unproved donor ' + reply['donor'])
        donor = catalog[reply['donor'].lower()]
        move = reply['move']
        support = verify_placement(board, donor, reply)
        covered.update(free - {move, *support})
    return covered


def bits(value):
    while value:
        bit = value & -value
        value ^= bit
        yield bit


def minimal(masks):
    """Keep the inclusion-minimal sets, shortest first."""
    result = []
    for mask in sorted(set(masks), key=lambda x: (x.bit_count(), x)):
        if not any(other & ~mask == 0 for other in result):
            result.append(mask)
    return tuple(result)


class Patch:
    """Project occupied private paths onto the patch boundary and goal edges."""

    def __init__(self, board, cells):
        size = board["size"]
        fixed = set(map(parse_cell, board["red"]))
        hostile = set(map(parse_cell, board["blue"]))
        self.cells = sorted(set(map(parse_cell, cells)))
        private = set(self.cells)
        if not private <= set(map(parse_cell, board["carrier"])) - fixed:
            raise ValueError("patch must consist of carrier vacancies")

        def neighbors(p):
            return set(adjacent(p, size))

        def border(group):
            return set().union(*(neighbors(p) for p in group))

        north = {p for p in fixed if p[1] == 1}
        while border(north) & (fixed - north):
            north |= border(north) & fixed
        if north != fixed:
            raise ValueError("requires a North-connected template source")
        contacts = border(fixed)
        ports = sorted(border(private) - private - fixed - hostile)
        self.count = len(ports) + 2
        self.north = 1 << len(ports)
        self.south = self.north << 1

        def goals(p):
            return ((self.north if p in contacts or p[1] == 1 else 0)
                    | (self.south if p[1] == size else 0))

        self.top = self.north | sum(1 << i for i, p in enumerate(ports)
                                    if goals(p) & self.north)
        self.bottom = self.south | sum(1 << i for i, p in enumerate(ports)
                                       if goals(p) & self.south)
        self.adj = {}
        self.ports = {}
        for i, p in enumerate(self.cells):
            near = neighbors(p)
            self.adj[1 << i] = sum(1 << j for j, q in enumerate(self.cells) if q in near)
            self.ports[1 << i] = goals(p) | sum(1 << j for j, q in enumerate(ports)
                                                if q in near)

        # Store only nonshared boundary edges in the upper triangle.
        self.complete = (1 << (self.count * (self.count - 1) // 2)) - 1
        self.common = self.clique(self.top) | self.clique(self.bottom)
        for i, p in enumerate(ports):
            for j, q in enumerate(ports[:i]):
                if p in neighbors(q):
                    self.common |= 1 << (i * (i - 1) // 2 + j)

    @staticmethod
    def clique(vertices):
        result = 0
        for bit in bits(vertices):
            i = bit.bit_length() - 1
            result |= (vertices & (bit - 1)) << (i * (i - 1) // 2)
        return result

    def project(self, owned):
        """Contract Black components without passing through free ports."""
        top, bottom, edges = self.top, self.bottom, 0
        while owned:
            pending = owned & -owned
            ports = 0
            while pending:
                bit = pending & -pending
                pending ^= bit
                owned ^= bit
                ports |= self.ports[bit]
                pending |= self.adj[bit] & owned
            if ports & self.north and ports & self.south:
                return self.complete & ~self.common
            if ports & self.north:
                top |= ports
            elif ports & self.south:
                bottom |= ports
            else:
                edges |= self.clique(ports)
        return (edges | self.clique(top) | self.clique(bottom)) & ~self.common

    def projections(self):
        return [self.project(mask) for mask in range(1 << len(self.cells))]

    def obligations(self, projections, donor, target):
        """An attack realizes a target edge while blocking its donor counterpart.
        Combine each minimal Black path in the target with each minimal White cut
        in the donor.
        """
        width = len(self.cells)
        all_cells = (1 << width) - 1
        left = all_cells ^ (1 << self.cells.index(parse_cell(target)))
        right = all_cells ^ (1 << self.cells.index(parse_cell(donor)))
        paths = {e: [] for e in bits(projections[left])}
        cuts = {e: [] for e in paths}
        for mask in range(1 << width):
            if mask & ~left == 0:
                new = projections[mask]
                for bit in bits(mask):
                    new &= ~projections[mask ^ bit]
                    if not new:
                        break
                for edge in bits(new):
                    paths[edge].append(mask)
            if mask & ~right == 0:
                available = right ^ mask
                lost = projections[left] & ~projections[available]
                for bit in bits(mask):
                    lost &= projections[available | bit]
                    if not lost:
                        break
                for edge in bits(lost):
                    cuts[edge].append(mask << width)
        return minimal(a | b for edge in paths for a in paths[edge] for b in cuts[edge])


def pair_cover(attacks):
    """Does every attack contain both members of some disjoint response pair?"""
    @cache
    def visit(used, remaining):
        if not remaining:
            return True
        first = min((a & ~used for a in remaining), key=int.bit_count)
        for x, y in combinations(bits(first), 2):
            pair = x | y
            if visit(used | pair, tuple(a for a in remaining if pair & ~a)):
                return True
        return False

    result = visit(0, attacks)
    visit.cache_clear()
    return result


def adaptive_cover(attacks):
    @cache
    def defend(remaining):
        if not remaining:
            return True
        if remaining[0].bit_count() < 2:
            return False
        free = 0
        for attack in remaining:
            free |= attack
        for move in bits(free):
            pending = minimal(a & ~move for a in remaining)
            # A singleton threat forces the reply.
            replies = pending[0] if pending[0].bit_count() == 1 else free ^ move
            if not any(defend(tuple(a for a in pending if not a & reply))
                       for reply in bits(replies)):
                return False
        return True

    result = defend(attacks)
    defend.cache_clear()
    return result


def deletion_coverage(board, wins, comparisons):
    """Mirror moves outside the patch. Inside, defend against every attempt to
    connect two boundary points in the target while separating them in the donor.
    """
    covered = set(wins)
    for record in comparisons:
        patch = Patch(board, record["cells"])
        projections = patch.projections()
        for donor, target in record["minimality"]:
            attacks = patch.obligations(projections, donor, target)
            if donor not in covered or not (pair_cover(attacks) or adaptive_cover(attacks)):
                raise ValueError(f"unproved comparison {donor} -> {target}")
            covered.add(target)
    return covered
