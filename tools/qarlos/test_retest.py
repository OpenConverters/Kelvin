"""Only a re-test that LOOKED and found the defect gone may resolve a ticket (ABT #3946).

    python3 -m pytest tools/qarlos/test_retest.py

No real board and no model: `abt` and `claude` are throw-away scripts, set for every test."""
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).parent))

import drain
import loop
import qarlos
import retest
import sweep
from retest import Outcome, Why

HERE = Path(__file__).resolve().parent

CLAIM = {
    "family": "resistor", "original": "EXBV8V510JV", "manufacturer": "Panasonic",
    "targets": ["YAGEO", "Bourns"], "candidate": "CR1206-JW-510ELF",
    "title": "An array is offered a discrete", "defect_in": "extraction",
    "what_is_wrong": "graded drop_in", "evidence": "family = Chip Resistor Array",
    "expected": "major_review", "population_query": None}
CASE = {
    "seed": 1, "family": "resistor", "category": "resistor",
    "original": {"mpn": "EXBV8V510JV", "manufacturer": "Panasonic"}, "targets": ["YAGEO", "Bourns"],
    "ranked": [{"_key": "YAGEO␟TC164", "mpn": "TC164", "rank": 1, "penalty": 0},
               {"_key": "Bourns␟CR1206-JW-510ELF", "mpn": "CR1206-JW-510ELF", "rank": 97, "penalty": 6}],
    "pinned": {"candidateIsOriginal": False, "candidatesFound": ["Bourns␟CR1206-JW-510ELF"]}}
QUERY = {"file": "x.ndjson", "all": [{"path": "a", "op": "exists", "value": True}]}
STAMP = {"sources": "s", "engine": "e", "shards": "d"}


class World:
    """The outside: what the board was told, what the judge says."""

    def __init__(self, tmp):
        self.tmp, self.calls, self.asked = tmp, tmp / "abt.jsonl", tmp / "asked.txt"
        self.judge('{"status": "gone", "evidence": "graded major_review"}')

    def judge(self, reply, rc=0):
        (self.tmp / "reply").write_text(reply)
        (self.tmp / "rc").write_text(str(rc))

    def board(self):
        lines = self.calls.read_text().splitlines() if self.calls.exists() else []
        return [json.loads(ln) for ln in lines]

    def verbs(self):
        return [c[0] for c in self.board()]


@pytest.fixture(autouse=True)
def world(tmp_path, monkeypatch):
    def script(name, code):
        p = tmp_path / name
        p.write_text(f"#!{sys.executable}\nimport json, sys, pathlib\nd = pathlib.Path({str(tmp_path)!r})\n{code}")
        p.chmod(0o755)
        return str(p)

    monkeypatch.setattr(qarlos, "ABT", script("abt", (
        "with (d / 'abt.jsonl').open('a') as f: f.write(json.dumps(sys.argv[1:]) + '\\n')\n"
        "v = d / 'view.txt'\nprint(v.read_text() if sys.argv[1] == 'view' else 'Created issue #7')\n")))
    monkeypatch.setattr(qarlos, "CLAUDE", script("claude", (
        "(d / 'asked.txt').write_text(sys.stdin.read())\n"
        "print((d / 'reply').read_text())\nsys.exit(int((d / 'rc').read_text()))\n")))
    monkeypatch.setattr(qarlos, "STATE", tmp_path)
    monkeypatch.setattr(qarlos, "SEEN", tmp_path / "reported.json")
    monkeypatch.setattr(loop, "STATE", tmp_path)
    monkeypatch.setattr(retest, "rebuild", lambda: dict(STAMP))
    monkeypatch.setattr(retest, "engine_stamp", lambda: dict(STAMP))
    monkeypatch.setattr(retest, "probe", lambda claim: json.loads(json.dumps(CASE)))
    return World(tmp_path)


def run(claim=CLAIM):
    result = retest.retest(claim)
    retest.record(7, claim, result)
    return result


def raiser(exc):
    def f(*_a, **_k):
        raise exc
    return f


# ── the outcome ─────────────────────────────────────────────────────────────

def test_gone_resolves(world):
    assert run().outcome is Outcome.GONE
    assert world.board()[-1] == ["resolve", "7"]


def test_the_judge_is_asked_about_this_claim_with_the_candidate_first(world):
    run()
    asked = world.asked.read_text()
    assert "graded drop_in" in asked and '"rank": 97' in asked
    assert asked.index('"mpn": "CR1206-JW-510ELF"') < asked.index('"mpn": "TC164"')


def test_a_finding_filed_before_is_still_judged(world):
    qarlos.SEEN.write_text(json.dumps([qarlos.signature(CASE, CLAIM)]))
    world.judge('{"status": "present", "evidence": "still drop_in"}')
    assert run().outcome is Outcome.PRESENT
    assert world.board()[-1] == ["update", "7", "--status", "reported"]
    assert "resolve" not in world.verbs()


def case_with(**kw):
    return lambda claim: {**CASE, **kw}


@pytest.mark.parametrize("why, patch", [
    (Why.REBUILD_FAILED, ("rebuild", raiser(retest.RebuildError("cmake")))),
    (Why.PROBE_FAILED, ("probe", raiser(RuntimeError("exited 1")))),
    (Why.PROBE_FAILED, ("probe", raiser(subprocess.TimeoutExpired("node", 1)))),
    (Why.PROBE_FAILED, ("probe", case_with(error="unsupported shard format version"))),
    (Why.WRONG_CASE, ("probe", case_with(original={"mpn": "RC0603JR-0733RL", "manufacturer": "YAGEO"}))),
    (Why.CANDIDATE_NOT_RANKED, ("probe", case_with(pinned={"candidatesFound": []}))),
    (Why.ENGINE_OLD, ("engine_stamp", lambda: {**STAMP, "engine": "another"})),
    (Why.ENGINE_OLD, ("engine_stamp", raiser(FileNotFoundError("kelvin.js")))),
])
def test_what_stops_the_retest_leaves_the_ticket_open(world, monkeypatch, why, patch):
    monkeypatch.setattr(retest, *patch)
    result = run()
    assert (result.outcome, result.why) == (Outcome.NOT_VERIFIED, why)
    assert world.verbs() == ["comment"]


@pytest.mark.parametrize("reply, rc, why", [
    ("hit your weekly limit", 1, Why.JUDGE_ERROR),
    ('{"status": "gone", "evidence": "x"}', 1, Why.JUDGE_ERROR),
    ("I think it is gone.", 0, Why.JUDGE_ERROR),
    ('{"status": "gone"', 0, Why.JUDGE_ERROR),
    ("{}", 0, Why.JUDGE_ERROR),
    ('{"ok": true}', 0, Why.JUDGE_ERROR),
    ('{"status": "gone", "evidence": ""}', 0, Why.JUDGE_ERROR),
    ('{"status": "cannot_tell", "evidence": "no family field"}', 0, Why.JUDGE_UNSURE),
])
def test_no_clear_answer_leaves_the_ticket_open(world, reply, rc, why):
    world.judge(reply, rc)
    result = run()
    assert (result.outcome, result.why) == (Outcome.NOT_VERIFIED, why)
    assert world.verbs() == ["comment"]


def test_a_claim_without_its_parts_is_not_verified(world):
    assert run({**CLAIM, "original": None}).why is Why.CLAIM_UNREADABLE
    assert world.verbs() == ["comment"]


# ── population ──────────────────────────────────────────────────────────────

@pytest.mark.parametrize("content, outcome, why", [
    ('{"a": 1}\n', Outcome.PRESENT, Why.POPULATION_SURVIVES),
    ('{"b": 1}\n', Outcome.GONE, Why.JUDGED),
    (None, Outcome.NOT_VERIFIED, Why.POPULATION_QUERY_FAILED),
    ("", Outcome.NOT_VERIFIED, Why.POPULATION_QUERY_FAILED),
    ("version https://git-lfs.github.com/spec/v1\noid sha256:0\nsize 9\n",
     Outcome.NOT_VERIFIED, Why.POPULATION_QUERY_FAILED),
])
def test_population_gate(world, monkeypatch, content, outcome, why):
    if content is not None:
        (world.tmp / "x.ndjson").write_text(content)
    real = sweep.run
    monkeypatch.setattr(sweep, "run", lambda q, limit: real(q, limit, world.tmp))
    result = run({**CLAIM, "defect_in": "catalogue", "population_query": QUERY})
    assert (result.outcome, result.why) == (outcome, why)
    assert ("resolve" in world.verbs()) == (outcome is Outcome.GONE)


def test_a_catalogue_defect_without_a_query_is_not_verified(world):
    assert run({**CLAIM, "defect_in": "catalogue"}).why is Why.NO_POPULATION_QUERY


def test_any_array_element_can_carry_the_defect():
    q = [{"path": "e.[].r", "op": "<", "value": 0.01}]
    assert sweep.match({"e": [{"r": 5}, {"r": 0.001}]}, q)
    assert not sweep.match({"e": [{"r": 5}, {}]}, q)
    assert sweep.match({"e": []}, [{"path": "e.[].r", "op": "exists", "value": False}])
    assert not sweep.match({"e": [{}, {"r": 1}]}, [{"path": "e.[].r", "op": "exists", "value": False}])


# ── the engine ──────────────────────────────────────────────────────────────

REBUILD, ENGINE_STAMP = retest.rebuild, retest.engine_stamp   # before the fixture stubs them


@pytest.fixture
def tree(world, monkeypatch):
    k = world.tmp / "kelvin"
    for f in ("src/a.cpp", "web/src/crossref.js", "CMakeLists.txt", "build-wasm/kelvin.js",
              "web/public/kelvin.js", "web/public/kelvin/manifest.json"):
        (k / f).parent.mkdir(parents=True, exist_ok=True)
        (k / f).write_text("old " + f)
    monkeypatch.setattr(retest, "KELVIN", k)
    monkeypatch.setattr(retest, "ENGINE_BUILT", k / "build-wasm/kelvin.js")
    monkeypatch.setattr(retest, "ENGINE_USED", k / "web/public/kelvin.js")
    monkeypatch.setattr(retest, "MANIFEST", k / "web/public/kelvin/manifest.json")
    monkeypatch.setattr(retest, "engine_stamp", ENGINE_STAMP)
    return k


def fake_build(monkeypatch, on_cmd):
    ran = []

    def go(cmd, **_k):
        ran.append(cmd)
        return subprocess.CompletedProcess(cmd, on_cmd(cmd) or 0, "", "boom")
    monkeypatch.setattr(retest.subprocess, "run", go)
    return ran


def test_rebuild_compiles_the_engine_the_probe_loads(tree, monkeypatch):
    def on(cmd):
        if "build-wasm" in cmd:
            retest.ENGINE_BUILT.write_text("fixed engine")
    fake_build(monkeypatch, on)
    stamp = REBUILD()
    assert retest.ENGINE_USED.read_text() == "fixed engine"
    assert stamp == retest.engine_stamp()
    (tree / "src/a.cpp").write_text("edited by another session")
    assert stamp != retest.engine_stamp()


@pytest.mark.parametrize("failing", ["build", "build-wasm", "bash"])
def test_any_failed_build_step_is_a_failed_rebuild(tree, monkeypatch, failing):
    fake_build(monkeypatch, lambda cmd: int(failing in cmd))
    with pytest.raises(retest.RebuildError):
        REBUILD()


def test_sources_edited_during_the_build_fail_it(tree, monkeypatch):
    fake_build(monkeypatch, lambda cmd: (tree / "src/a.cpp").write_text("new") and 0)
    with pytest.raises(retest.RebuildError):
        REBUILD()


# ── loop and drain ──────────────────────────────────────────────────────────

def test_a_crashed_audit_does_not_reuse_the_last_file(world, monkeypatch):
    out = world.tmp / "round1.json"
    out.write_text('{"findings": [{"abt": 1}]}')
    crash = world.tmp / "crash.py"
    crash.write_text("raise SystemExit(1)")
    monkeypatch.setattr(loop, "QARLOS", crash)
    with pytest.raises(loop.AuditFailed):
        loop.audit([], out)
    crash.write_text(f"open({str(out)!r}, 'w').write('{{}}'); raise SystemExit(1)")
    with pytest.raises(loop.AuditFailed):
        loop.audit([], out)
    crash.write_text("")            # exits 0 and writes nothing
    with pytest.raises(loop.AuditFailed):
        loop.audit([], out)


@pytest.mark.parametrize("reply, resolved", [
    ('{"status": "gone", "evidence": "major_review"}', True), ("no answer", False)])
def test_loop_resolves_only_on_gone(world, monkeypatch, reply, resolved):
    world.judge(reply)
    monkeypatch.setattr(loop, "audit", lambda *a: {"findings": [{"abt": 7, "title": "t", "claim": CLAIM}]})
    ok = world.tmp / "minion.py"
    ok.write_text("")
    monkeypatch.setattr(loop, "MINION", ok)
    monkeypatch.setattr(sys, "argv", ["loop.py", "--file"])
    assert loop.main() == 0
    assert ("resolve" in world.verbs()) == resolved


def ticket(world, finding=CLAIM, pop=None):
    """A ticket body as qarlos files it, wrapped the way `abt view` prints it."""
    f = {**finding, "_population": pop}
    qarlos.file_abt(CASE, f, 1, dry=False, verdict={"verdict": "confirmed"})
    body = world.board()[-1][world.board()[-1].index("--body") + 1]
    world.calls.unlink()
    text = "  Issue #7: Crossref: An array is offered a discrete\n  Description:\n" + "\n".join(
        "    " + ln for ln in body.splitlines())
    (world.tmp / "view.txt").write_text(text)
    return text


def test_drain_reads_back_the_claim_that_was_filed(world):
    text = ticket(world)
    assert drain.parse_claim(text) == {**CLAIM, "title": "Crossref: An array is offered a discrete"}
    assert "--original-mpn EXBV8V510JV" in text and "--candidate CR1206-JW-510ELF" in text


def test_drain_reads_the_population_query_or_refuses(world):
    pop = {"population": 3, "scanned": 9, "file": "x.ndjson", "samples": []}
    text = ticket(world, {**CLAIM, "defect_in": "catalogue", "population_query": QUERY}, pop)
    assert drain.parse_claim(text)["population_query"] == QUERY
    with pytest.raises(ValueError):
        drain.parse_claim(text.replace('"op"', 'op'))


@pytest.mark.parametrize("damage, outcome", [(None, "gone"), ("ORIGINAL", "not_verified")])
def test_drain_resolves_only_on_gone(world, monkeypatch, damage, outcome):
    text = ticket(world)
    if damage:
        (world.tmp / "view.txt").write_text(text.replace(damage, "?"))
    ok = world.tmp / "minion.py"
    ok.write_text("")
    monkeypatch.setattr(drain, "MINION", ok)
    assert drain.drain_one(7, "kelvin", "t", False) == outcome
    assert ("resolve" in world.verbs()) == (outcome == "gone")


# ── the audit's own self-check ──────────────────────────────────────────────

def test_a_verifier_that_did_not_run_is_not_a_refutation(world):
    world.judge("rate limit", 1)
    assert qarlos.verify(CASE, CLAIM, "", 60)["verdict"] == "error"
    world.judge('{"verdict": "refuted", "reason": "no"}')
    assert qarlos.verify(CASE, CLAIM, "", 60)["verdict"] == "refuted"


# ── the probe, on a fake engine ─────────────────────────────────────────────

ENGINE = """
const rows = [['ORIG-1','A'],['ORIG-10','A'],['X-1','B'],['X-10','B'],['Y-1','B'],['TWICE','A'],['TWICE','A']].map(([mpn, manufacturer], i) =>
  ({ mpn, manufacturer, lineno: i, resistance: 100, curvesOmitted: false }))
export default async () => ({
  load_shard: () => '{}',
  browse: (family, q) => {
    q = JSON.parse(q); const f = q.filters ?? {}
    const hit = rows.filter((r) => (!f.mpn || r.mpn.includes(f.mpn)) && (!f.manufacturer || f.manufacturer.includes(r.manufacturer)))
    return JSON.stringify({ rows: hit, total: hit.length, facets: { manufacturer: { values: [['A', 2], ['B', 3]] } } })
  },
  cross_reference_rows: (cat, fam, orig, cands, lines, opt) => {
    const c = JSON.parse(cands).slice(0, JSON.parse(opt).max_results)
    return JSON.stringify({ candidates: c.map((x, i) => ({ _key: x._key, mpn: x.mpn, penalty: i })),
                            rowCurves: Object.fromEntries(c.map((x) => [x._key, {}])) })
  },
})
"""


@pytest.fixture
def pinned(world):
    (world.tmp / "engine.mjs").write_text(ENGINE)
    (world.tmp / "resistor.kidx").write_text("")

    def go(*extra, mpn="ORIG-1", targets='["B"]'):
        return subprocess.run(
            [qarlos.NODE, str(HERE / "probe.mjs"), "--engine", str(world.tmp / "engine.mjs"),
             "--shards", str(world.tmp), "--families", "resistor", "--original-mpn", mpn,
             "--original-mfr", "A", "--targets", targets, "--max-results", "1", *extra],
            capture_output=True, text=True, env={**os.environ, "NODE_NO_WARNINGS": "1"})
    return go


def test_probe_returns_the_pinned_case_and_the_candidate_at_its_rank(pinned):
    for seed in ("1", "2"):
        p = pinned("--candidate", "X-10 (identically on both)", "--seed", seed)
        case = json.loads(p.stdout)          # exactly one line
        assert case["original"]["mpn"] == "ORIG-1"
        assert case["pinned"]["candidatesFound"] == ["B␟X-10"]      # not X-1
        assert [(c["mpn"], c["rank"]) for c in case["ranked"]] == [("X-1", 1), ("X-10", 2)]


def test_probe_says_when_the_candidate_is_not_there(pinned):
    assert json.loads(pinned("--candidate", "Z-9").stdout)["pinned"]["candidatesFound"] == []


@pytest.mark.parametrize("kw", [{"mpn": "NOPE"}, {"mpn": "TWICE"}, {"targets": '["Nobody"]'}, {"targets": "[]"}])
def test_probe_refuses_a_case_it_cannot_pin(pinned, kw):
    p = pinned(**kw)
    assert p.returncode != 0 and not p.stdout
