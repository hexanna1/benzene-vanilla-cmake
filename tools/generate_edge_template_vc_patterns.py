#!/usr/bin/env python3

import argparse
from pathlib import Path

import embed_edge_template as edge_templates


DEFAULT_OUTPUT = (Path(__file__).resolve().parents[1]
                  / "share" / "edge-template-vc-patterns.txt")


def trim_padding(rows):
    while rows and all(symbol == "." for symbol in rows[0]):
        rows.pop(0)
    while rows and all(symbol == "." for symbol in rows[-1]):
        rows.pop()
    while rows and all(row[0] == "." for row in rows):
        for row in rows:
            row.pop(0)
    while rows and all(row[-1] == "." for row in rows):
        for row in rows:
            row.pop()
    return rows


def render_template(template):
    carrier, red = edge_templates.expand_template(template)
    endpoint = edge_templates.parse_cell(template["red"][0])
    rows = []
    for row in range(1, template["height"] + 1):
        symbols = []
        for col in range(1, template["width"] + 1):
            point = col, row
            if point == endpoint:
                symbol = "E"
            elif point in red:
                symbol = "B"
            elif point in carrier:
                symbol = "*"
            else:
                symbol = "."
            symbols.append(symbol)
        rows.append(symbols)
    rows = [" ".join(symbols) for symbols in trim_padding(rows)]
    aliases = template.get("aliases", [])
    heading = (["# aliases: " + ", ".join(aliases)] if aliases else [])
    return "\n".join((*heading,
        "name " + template["id"],
        "type complete",
        "height -1",
        *rows,
        "",
    ))


def render_catalog(path):
    _, catalog = edge_templates.load_catalog(path)
    templates = {template["id"].lower(): template
                 for template in catalog.values()}
    header = (
        "# Generated from edge_templates.json.\n"
        "# Every entry is a certified edge-connection theorem.\n\n"
    )
    return header + "\n".join(
        render_template(template) for template in templates.values()
        if not template.get("candidate"))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--catalog", type=Path,
                        default=edge_templates.DEFAULT_CATALOG)
    parser.add_argument("--check", type=Path, metavar="FILE")
    args = parser.parse_args()
    rendered = render_catalog(args.catalog)
    if args.check:
        if args.check.read_text(encoding="utf-8") != rendered:
            parser.error(str(args.check) + " is not current")
        return
    print(rendered, end="")


if __name__ == "__main__":
    main()
