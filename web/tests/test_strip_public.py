"""The public strip and the shard build's data guards (ABT #3943, #1631).

    python3 web/tests/test_strip_public.py        # or pytest

The two magnetics are TAS records copied verbatim (fixtures/magnetics_no_partnumber.ndjson).
"""
import json
import os
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
SCRIPTS = HERE.parent / "scripts"
STRIP = SCRIPTS / "strip-public-fields.py"
FIXTURE = HERE / "fixtures" / "magnetics_no_partnumber.ndjson"
CATALOGUES = ("mosfets diodes capacitors resistors controllers igbts bjts varistors analog_ics "
              "timing_devices connectors magnetics").split()


def run(*args, env=None):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True,
                          env={**os.environ, **(env or {})})


def keys(node):
    if isinstance(node, dict):
        for k, v in node.items():
            yield k
            yield from keys(v)
    elif isinstance(node, list):
        for v in node:
            yield from keys(v)


def without(node, dropped):
    if isinstance(node, dict):
        return {k: without(v, dropped) for k, v in node.items() if k not in dropped}
    if isinstance(node, list):
        return [without(v, dropped) for v in node]
    return node


def test_description_without_part_number_is_stripped_and_nothing_else():
    with tempfile.TemporaryDirectory() as d:
        out = pathlib.Path(d, "magnetics.ndjson")
        assert run(sys.executable, STRIP, FIXTURE, out).returncode == 0
        before = [json.loads(x) for x in FIXTURE.read_text().splitlines()]
        after = [json.loads(x) for x in out.read_text().splitlines()]
        assert before and any("description" in set(keys(r)) for r in before)
        dropped = {"description", "matchcodeDescription", "sourceName", "sourceUrl"}
        for b, a in zip(before, after, strict=True):
            assert not dropped & set(keys(a))
            assert a == without(b, dropped)
        assert run(sys.executable, STRIP, "--verify", out).returncode == 0


def test_verify_fails_closed():
    with tempfile.TemporaryDirectory() as d:
        bad = pathlib.Path(d, "bad.ndjson")
        for text in (FIXTURE.read_text(),
                     '{"a": {"deep": [{"matchcodeDescription": null}]}}\n',
                     '{"a": {"sourceUrl": "x"}}\n',
                     '{"a": {"descr\\u0069ption": "escaped key"}}\n',
                     '{"description": broken\n', ""):
            bad.write_text(text)
            r = run(sys.executable, STRIP, "--verify", bad)
            assert r.returncode != 0 and "REFUSING" in r.stderr, text
        assert run(sys.executable, STRIP, "--verify", pathlib.Path(d, "absent")).returncode != 0
        assert run(sys.executable, STRIP, "--verify").returncode != 0


def test_unreadable_line_is_fatal_and_leaves_no_output():
    with tempfile.TemporaryDirectory() as d:
        src, out = pathlib.Path(d, "in.ndjson"), pathlib.Path(d, "out.ndjson")
        src.write_text(FIXTURE.read_text() + "{not json\n")
        assert run(sys.executable, STRIP, src, out).returncode != 0
        assert [p.name for p in pathlib.Path(d).iterdir()] == ["in.ndjson"]


def build(d, stripped=(), missing=()):
    """Run build-kelvin-shards.sh from a copy, with an indexer that records that it was reached."""
    d = pathlib.Path(d)
    (d / "web/scripts").mkdir(parents=True)
    for f in ("build-kelvin-shards.sh", "strip-public-fields.py"):
        (d / "web/scripts" / f).write_bytes((SCRIPTS / f).read_bytes())
    master = d / "tas/data"
    master.mkdir(parents=True)
    for name in CATALOGUES:
        if name in missing:
            continue
        path = master / f"{name}.ndjson"
        path.write_text(FIXTURE.read_text())
        if name in stripped:
            assert run(sys.executable, STRIP, path, path).returncode == 0
    # left over from an earlier build: must never be indexed in place of a missing master
    (d / "public").mkdir()
    for name in CATALOGUES:
        (d / "public" / f"{name}.ndjson").write_text("{}\n")
    (d / "guard.py").write_text("print('guard ran')\n")
    index = d / "kelvin-index"
    index.write_text(f"#!/bin/sh\ntouch {d}/indexed\nexit 9\n")
    index.chmod(0o755)
    r = run("bash", d / "web/scripts/build-kelvin-shards.sh", env={
        "KELVIN_INDEX": str(index), "TAS_DATA": str(master), "MAGNETICS_DATA": str(master),
        "PUBLIC_DATA": str(d / "public"), "FAB_GUARD": str(d / "guard.py")})
    return r, (d / "indexed").exists()


def test_build_refuses_a_stripped_or_missing_master():
    for kw, word in (({"stripped": ["resistors"]}, "resistors.ndjson"),
                     ({"stripped": ["magnetics"]}, "magnetics.ndjson"),
                     ({"missing": ["varistors"]}, "varistors.ndjson")):
        with tempfile.TemporaryDirectory() as d:
            r, indexed = build(d, **kw)
            assert r.returncode == 1 and not indexed, r.stderr
            assert "REFUSING" in r.stderr and word in r.stderr
            assert "guard ran" not in r.stdout
    with tempfile.TemporaryDirectory() as d:   # the good case does reach the indexer
        r, indexed = build(d)
        assert indexed and r.returncode == 9, r.stderr
        for name in CATALOGUES:
            text = pathlib.Path(d, "public", f"{name}.ndjson").read_text()
            assert '"description"' not in text and len(text) > 100


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            fn()
            print("ok", name)
