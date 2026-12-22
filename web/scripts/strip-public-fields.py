#!/usr/bin/env python3
"""Build the PUBLIC variant of a TAS catalog for kelvin.openconverters.com (ABT #456, #3943).

The master TAS data keeps full attribution. The publicly served copy must not
redistribute vendor marketing prose or index the exact source endpoints:

  stripped   every `description` and `matchcodeDescription` key, at ANY depth of the record
             (verbatim vendor prose). Until ABT #3943 they were removed only beside a
             partNumber, which left the text on 34,145 magnetics that state no partNumber.
  coarsened  provenance[]: sourceName + sourceUrl removed — the coarse kind
             stays in provenance[].source, retrievedDate/fields/derivation stay.

  kept       manufacturerInfo.datasheetUrl (a link TO the vendor is attribution,
             not redistribution), all parametric facts, all derived data. MAS's
             `functionalDescription` is structured data under another key and stays.

Unmodified lines are copied byte-identical so diffs stay reviewable. A line that is not a JSON
object is an error, never copied through.

Usage:
  strip-public-fields.py SRC.ndjson DST.ndjson
  strip-public-fields.py --check-master FILE...   refuse a file that is missing or that carries
                                                  nothing to strip: it is a stripped copy, and
                                                  the fabrication guard and the strip both need
                                                  the master (ABT #1631)
  strip-public-fields.py --verify FILE...         refuse any file that is missing, empty or still
                                                  carries a field the strip removes, anywhere
"""
import json
import os
import sys

PROSE_KEYS = ("description", "matchcodeDescription")
SOURCE_KEYS = ("sourceName", "sourceUrl")
# Every spelling of a removable key contains one of these bytes: the plain key, or an escape.
TOKENS = tuple(f'"{k}"'.encode() for k in PROSE_KEYS + SOURCE_KEYS) + (b"\\u",)


def strip(doc):
    changed = False

    def drop(node, keys):
        nonlocal changed
        for key in keys:
            if key in node:
                del node[key]
                changed = True

    def walk(node):
        if isinstance(node, dict):
            drop(node, PROSE_KEYS)
            prov = node.get("provenance")
            if isinstance(prov, list):
                for entry in prov:
                    if isinstance(entry, dict):
                        drop(entry, SOURCE_KEYS)
            for v in node.values():
                walk(v)
        elif isinstance(node, list):
            for v in node:
                walk(v)

    walk(doc)
    return changed


def leftovers(node, path="$"):
    """Yield the path of every key a public record must not carry, wherever it sits."""
    if isinstance(node, dict):
        for k, v in node.items():
            if k in PROSE_KEYS or k in SOURCE_KEYS:
                yield f"{path}.{k}"
            yield from leftovers(v, f"{path}.{k}")
    elif isinstance(node, list):
        for i, v in enumerate(node):
            yield from leftovers(v, f"{path}[{i}]")


def parse(raw, where):
    try:
        doc = json.loads(raw)
    except ValueError as e:
        sys.exit(f"REFUSING: {where} is not valid JSON ({e})")
    if not isinstance(doc, dict):
        sys.exit(f"REFUSING: {where} is not a JSON object")
    return doc


def strip_file(src, dst):
    n = modified = 0
    tmp = f"{dst}.tmp-{os.getpid()}"
    try:
        with open(src, "rb") as fin, open(tmp, "wb") as fout:
            for raw in fin:
                n += 1
                doc = parse(raw, f"{src}:{n}")
                if strip(doc):
                    modified += 1
                    fout.write((json.dumps(doc, ensure_ascii=False) + "\n").encode())
                else:
                    fout.write(raw)
        os.replace(tmp, dst)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)
    print(f"{src}: {n} records, {modified} stripped -> {dst}")


def suspects(path):
    """(line number, leftover paths) of every record that carries a removable field."""
    with open(path, "rb") as fh:
        for i, raw in enumerate(fh, 1):
            if any(t in raw for t in TOKENS):
                found = list(leftovers(parse(raw, f"{path}:{i}")))
                if found:
                    yield i, found


def need_files(paths):
    if not paths:
        sys.exit("REFUSING: no files to check")
    missing = [p for p in paths if not os.path.isfile(p)]
    if missing:
        sys.exit("REFUSING: missing: " + ", ".join(missing))


def check_master(paths):
    need_files(paths)
    bad = [p for p in paths if next(suspects(p), None) is None]
    if bad:
        sys.exit("REFUSING: these files carry no vendor description and no named source, so they "
                 "are already-stripped public copies, not the TAS master (ABT #1631). Point "
                 "TAS_DATA / MAGNETICS_DATA at the master:\n  " + "\n  ".join(bad))
    print(f"master check: {len(paths)} file(s) carry their attribution")


def verify(paths):
    need_files(paths)
    bad = []
    for p in paths:
        if os.path.getsize(p) == 0:
            bad.append(f"{p}: empty")
            continue
        hits, first = 0, None
        for i, found in suspects(p):
            hits += 1
            first = first or f"{p}:{i}: {found[0]}"
        if hits:
            bad.append(f"{first} (and {hits - 1} more records)")
    if bad:
        sys.exit("REFUSING: public data set is not stripped:\n  " + "\n  ".join(bad))
    print(f"public strip guard: {len(paths)} file(s) clean")


def main():
    args = sys.argv[1:]
    if args[:1] == ["--check-master"]:
        check_master(args[1:])
    elif args[:1] == ["--verify"]:
        verify(args[1:])
    elif len(args) == 2 and not args[0].startswith("--"):
        strip_file(*args)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
