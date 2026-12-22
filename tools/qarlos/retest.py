#!/usr/bin/env python3
"""The re-test that decides whether a fixed ticket may be closed (ABT #3946).

One rule: ONLY Outcome.GONE resolves a ticket. Whatever stops the re-test from looking (a
crash, a judge that did not answer, a failed query, an engine that is not the fixed one) is
NOT_VERIFIED, says why, and leaves the ticket open.

The re-test this replaces closed seven tickets without looking at their defect:
  * it re-ran the audit with the ticket's seed and one family, which draws ANOTHER original;
  * filing had marked the finding as seen, and the audit drops seen findings from its result;
  * a crashed audit read as "no findings", and a failed population query as "zero records";
  * it copied build-wasm/kelvin.js without building it, so the old engine was judged.

So the case is pinned by part, not by seed, and the judge is asked about THIS claim instead
of being asked to find it again: an open audit that does not repeat a finding proves nothing.
"""
import hashlib
import json
import subprocess
import sys
from dataclasses import dataclass
from datetime import datetime, timezone
from enum import Enum
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import qarlos  # noqa: E402
import sweep  # noqa: E402

KELVIN = HERE.parent.parent
SHARD_BUILD = KELVIN / "web" / "scripts" / "build-kelvin-shards.sh"
ENGINE_BUILT = KELVIN / "build-wasm" / "kelvin.js"
ENGINE_USED = KELVIN / "web" / "public" / "kelvin.js"
MANIFEST = KELVIN / "web" / "public" / "kelvin" / "manifest.json"


class Outcome(Enum):
    GONE = "gone"
    PRESENT = "present"
    NOT_VERIFIED = "not verified"


class Why(Enum):
    JUDGED = "the judge answered on this claim"
    POPULATION_SURVIVES = "records still match the population query"
    CLAIM_UNREADABLE = "the ticket does not state its case in a readable form"
    NO_POPULATION_QUERY = "a catalogue defect without a population query"
    POPULATION_QUERY_FAILED = "the population query could not be run"
    REBUILD_FAILED = "rebuilding the engine or the shards failed"
    ENGINE_OLD = "the engine or the shards are not the ones built from the current sources"
    PROBE_FAILED = "the cross-reference of the original case could not be run"
    WRONG_CASE = "the probe returned another case than the ticket's"
    CANDIDATE_NOT_RANKED = "the ticket's candidate is not in the scored pool any more"
    JUDGE_ERROR = "the judge did not give a usable answer"
    JUDGE_UNSURE = "the judge could not tell"


@dataclass(frozen=True)
class Result:
    outcome: Outcome
    why: Why
    detail: str = ""


def unverified(why, detail=""):
    return Result(Outcome.NOT_VERIFIED, why, str(detail)[-1500:])


def log(msg):
    print(f"[{datetime.now(timezone.utc).strftime('%H:%M:%S')}] {msg}", flush=True)


# ── the engine under test ───────────────────────────────────────────────────

class RebuildError(RuntimeError):
    pass


def _sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def source_stamp():
    h = hashlib.sha256()
    for p in sorted([*(KELVIN / "src").rglob("*"), *(KELVIN / "web" / "src").glob("*.js"),
                     KELVIN / "CMakeLists.txt"]):
        if p.is_file():
            h.update(f"{p.relative_to(KELVIN)} {_sha(p)}\n".encode())
    return h.hexdigest()


def engine_stamp():
    """Identity of the sources, the engine the probe loads, and the shards it reads."""
    return {"sources": source_stamp(), "engine": _sha(ENGINE_USED), "shards": _sha(MANIFEST)}


def rebuild():
    """Build both engines and the shards; return the stamp of what was built.

    Both engines: kelvin-index writes the shards, kelvin.js ranks them. Raises RebuildError."""
    log("rebuilding Kelvin, kelvin.js and the shards so the re-test reads the FIXED code and data")
    try:
        sources = source_stamp()
        for cmd in (["cmake", "--build", "build", "-j3"],
                    ["cmake", "--build", "build-wasm", "--target", "kelvin.js", "-j3"],
                    ["bash", str(SHARD_BUILD)]):
            p = subprocess.run(cmd, cwd=str(KELVIN), capture_output=True, text=True, timeout=7200)
            if p.returncode != 0:
                raise RebuildError(f"{' '.join(cmd)}: {(p.stderr or p.stdout)[-1200:]}")
        ENGINE_USED.write_bytes(ENGINE_BUILT.read_bytes())
        stamp = engine_stamp()
    except (OSError, subprocess.TimeoutExpired) as e:
        raise RebuildError(str(e)) from e
    if stamp["sources"] != sources:
        raise RebuildError("the sources changed while they were being built")
    return stamp


# ── the claim ───────────────────────────────────────────────────────────────

RETEST_SYSTEM = """You re-check ONE defect that was reported in a component cross-reference tool, after a fix. You get the original claim and the tool's CURRENT output for the same original part. Decide whether the claimed defect is still there.

Judge the claimed defect only, not other problems you may notice, and work only from the data given: the raw records, the rows Kelvin extracted from them, and the verdicts, notes and ranks.
  - "present": the current output still shows the defect, also when the wording or the numbers changed but the cause is the same.
  - "gone": the current data shows the specific thing that was wrong is now right. Quote the values that show it.
  - "cannot_tell": the data does not contain what is needed to decide. Not seeing the defect is not proof that it is gone. When in doubt, answer this.

Reply with STRICT JSON, no prose outside it:
{"status": "present|gone|cannot_tell", "evidence": "<the current values that decide it>"}"""


def probe(claim):
    """The one pinned case. Raises on anything but a clean single case."""
    p = subprocess.run([qarlos.NODE, str(qarlos.PROBE), "--max-results", "6",
                        *qarlos.pinned_args(claim)],
                       capture_output=True, text=True, timeout=1800)
    if p.returncode != 0:
        raise RuntimeError(f"probe exited {p.returncode}: {p.stderr[-1000:]}")
    lines = [ln for ln in p.stdout.splitlines() if ln.strip()]
    if len(lines) != 1:
        raise RuntimeError(f"probe returned {len(lines)} cases, expected 1")
    return json.loads(lines[0])


CLAIM_KEYS = ("family", "original", "manufacturer", "targets", "candidate", "defect_in",
              "what_is_wrong", "evidence", "expected")


def retest(claim, model=qarlos.DEFAULT_MODEL, timeout=900):
    """Is this claim's defect gone? Always a Result, never an assumption."""
    lacking = [k for k in CLAIM_KEYS if not claim.get(k)]
    if lacking:
        return unverified(Why.CLAIM_UNREADABLE, f"missing: {', '.join(lacking)}")

    # A catalogue defect is judged on its POPULATION first: repairing the one sampled record
    # must not close a ticket that covers thousands of siblings.
    query = claim.get("population_query")
    if claim["defect_in"] == "catalogue" and not query:
        return unverified(Why.NO_POPULATION_QUERY)
    if query:
        try:
            left = sweep.run(query, limit=5)["population"]
        except (Exception, SystemExit) as e:  # noqa: BLE001
            return unverified(Why.POPULATION_QUERY_FAILED, f"{type(e).__name__}: {e}")
        if left:
            return Result(Outcome.PRESENT, Why.POPULATION_SURVIVES,
                          f"{left} records still match\n  python3 tools/qarlos/sweep.py --query "
                          f"'{json.dumps(query, ensure_ascii=False)}'")

    # Always, catalogue fixes included: the shards are built from the catalogue.
    try:
        stamp = rebuild()
    except RebuildError as e:
        return unverified(Why.REBUILD_FAILED, e)

    try:
        case = probe(claim)
    except (RuntimeError, OSError, ValueError, subprocess.TimeoutExpired) as e:
        return unverified(Why.PROBE_FAILED, e)
    if "error" in case:
        return unverified(Why.PROBE_FAILED, case["error"])
    original, pinned = case.get("original") or {}, case.get("pinned") or {}
    if ((case.get("family"), original.get("mpn"), original.get("manufacturer"))
            != (claim["family"], claim["original"], claim["manufacturer"])):
        return unverified(Why.WRONG_CASE, f"{original.get('mpn')} ({original.get('manufacturer')})")
    found = pinned.get("candidatesFound") or []
    if not found and not pinned.get("candidateIsOriginal"):
        # It may have been excluded on purpose, or pushed out by the pool limit: a person decides.
        return unverified(Why.CANDIDATE_NOT_RANKED, claim["candidate"])

    ranked = case["ranked"]
    ordered = ([c for c in ranked if c["_key"] in found]
               + [c for c in ranked if c["_key"] not in found])
    payload = {"claim": {k: claim.get(k) for k in ("title", *CLAIM_KEYS)},
               "current_case": qarlos.compact({**case, "ranked": ordered}, len(ordered))}
    try:
        answer = qarlos.ask(RETEST_SYSTEM, "Is this defect still there?\n\n```json\n"
                            + json.dumps(payload, ensure_ascii=False, indent=1)
                            + "\n```\n\nReply with the strict JSON described.", model, timeout)
    except (qarlos.JudgeError, OSError) as e:
        return unverified(Why.JUDGE_ERROR, e)
    status, evidence = answer.get("status"), str(answer.get("evidence") or "").strip()
    if status == "present":
        return Result(Outcome.PRESENT, Why.JUDGED, evidence)
    if status == "cannot_tell":
        return unverified(Why.JUDGE_UNSURE, evidence)
    if status != "gone" or not evidence:
        return unverified(Why.JUDGE_ERROR, f"status {status!r}, evidence {evidence!r}")

    # Several sessions share the tree: "gone" counts only for the engine and shards built above.
    try:
        now = engine_stamp()
    except OSError as e:
        return unverified(Why.ENGINE_OLD, e)
    if now != stamp:
        return unverified(Why.ENGINE_OLD,
                          "changed since the build: " + ", ".join(k for k in now if now[k] != stamp[k]))
    return Result(Outcome.GONE, Why.JUDGED, evidence)


# ── the ticket ──────────────────────────────────────────────────────────────

def abt(*args):
    p = subprocess.run([qarlos.ABT, *args], capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError(f"abt {args[0]} failed: {(p.stderr or p.stdout)[:300]}")
    return p.stdout


def record(tid, claim, result):
    """Write the outcome on the ticket. The only place that resolves one."""
    case = (f"{claim['original']} ({claim['manufacturer']}) against {claim['candidate']}"
            if claim else "not readable from the ticket")
    log(f"   #{tid}: {result.outcome.value} ({result.why.value})")
    if result.outcome is Outcome.GONE:
        abt("comment", str(tid), "--body",
            f"Re-test: the defect is gone. Same case, {case}, rebuilt engine and shards.\n\n"
            f"{result.detail}")
        abt("resolve", str(tid))
    elif result.outcome is Outcome.PRESENT:
        abt("comment", str(tid), "--body",
            f"Re-test: the defect is STILL present ({result.why.value}). Case: {case}.\n\n"
            f"{result.detail}\n\nReopening.")
        abt("update", str(tid), "--status", "reported")
    else:
        abt("comment", str(tid), "--body",
            f"Re-test: NOT VERIFIED, {result.why.value}. This says nothing about the fix; the "
            f"ticket stays open for a check by hand. Case: {case}.\n\n{result.detail}")
    return result.outcome
