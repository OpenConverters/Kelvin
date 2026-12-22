#!/usr/bin/env python3
"""Drain the Minion backlog: every reported ticket the auditor filed gets its fix.

loop.py only runs Minion on the findings ITS round just filed; anything beyond
--max-fixes, and anything filed by a manual or report-only run, stays 'reported'
on the board forever. This walks the board instead. Same closing discipline as
the loop (retest.py): a ticket is resolved only when its population query returns
zero AND the judge, shown the ticket's own case again, says the defect is gone.
"Minion says it fixed it" never closes a ticket.

The round state JSONs are overwritten hourly, so the durable record is the
ticket body itself: the parts, the claim and the population query are parsed from
`abt view`. A ticket that cannot be parsed is "not verified" and left for a human.

  drain.py                      # list what would run, touch nothing
  drain.py --go                 # run Minion WITHOUT commit (tree left for review)
  drain.py --go --commit        # the cron mode
  drain.py --go --commit --max 6 --only 485,504 --include 494

Serialize with the hourly loop via the same lock the cron uses:
  flock /home/alf/.qarlos/loop.lock python3 tools/qarlos/drain.py --go --commit
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import retest  # noqa: E402
from loop import MINION, STATE  # noqa: E402
from retest import abt, log  # noqa: E402

PRIORITY = {"critical": 0, "high": 1, "medium": 2, "low": 3}


def board():
    """Reported tickets filed by the auditor: [(id, priority, to, title)]."""
    rows = []
    for line in abt("list").splitlines():
        m = re.match(r"#\s*(\d+)\s+(\w+)\s+(\w+)\s+(\S+)\s+(\S+)\s+(.*)", line)
        if m and m.group(2) == "reported" and m.group(4) == "qarlos":
            rows.append((int(m.group(1)), m.group(3), m.group(5), m.group(6)))
    return rows


def ticket_body(tid):
    return abt("view", str(tid))


def parse_claim(body):
    """The claim retest.py needs, from the ticket body qarlos.file_abt wrote.

    Raises ValueError naming what cannot be read: a re-test on half a claim is not one. That
    includes a population query that does not parse, which used to skip the population gate."""
    body = body.split("\n  Comments (", 1)[0]

    def one(pattern, what):
        m = re.search(pattern, body, re.M | re.S)
        if not m:
            raise ValueError(f"the ticket body states no {what}")
        return m.group(1).strip()

    head = one(r"^\s*(ORIGINAL   [^\n]+)", "ORIGINAL")
    m = re.fullmatch(r"ORIGINAL   (.+?) \((.+)\), family (\w+), category \w+", head)
    if not m:
        raise ValueError(f"unreadable line: {head}")
    q = re.search(r"--query\s+'(.*?)'\s*$", body, re.S | re.M)
    if q:
        # abt view may wrap a long body, so the JSON can span indented lines.
        query = json.loads("".join(ln.strip() for ln in q.group(1).splitlines()))
    elif "population query:" in body:
        raise ValueError("the ticket names a population query that cannot be read")
    else:
        query = None
    return {
        "original": m.group(1), "manufacturer": m.group(2), "family": m.group(3),
        "title": one(r"^\s*Issue #\d+: ([^\n]+)", "title"),
        "defect_in": one(r"^\s*DEFECT IS IN: (\w+)", "DEFECT IS IN"),
        "candidate": one(r"^\s*CANDIDATE  ([^\n]+)", "CANDIDATE"),
        "targets": [t.strip() for t in one(r"^\s*TARGETS    ([^\n]+)", "TARGETS").split(", ")],
        "what_is_wrong": one(r"^\s*WHAT THE TOOL SAID\n(.*?)^\s*EVIDENCE$", "WHAT THE TOOL SAID"),
        "evidence": one(r"^\s*EVIDENCE\n(.*?)^\s*WHAT IT SHOULD HAVE SAID$", "EVIDENCE"),
        "expected": one(r"^\s*WHAT IT SHOULD HAVE SAID\n(.*?)^\s*VERIFICATION$",
                        "WHAT IT SHOULD HAVE SAID"),
        "population_query": query,
    }


def drain_one(tid, to, title, do_commit):
    body = ticket_body(tid)
    log(f"── Minion on ABT #{tid} [{to}]: {title[:90]}")

    cmd = [sys.executable, str(MINION), str(tid)]
    if do_commit:
        cmd.append("--commit")
    rc = subprocess.run(cmd, text=True).returncode
    if rc == 4:
        # Minion committed and then found that a CLEAN checkout of HEAD fails its own
        # gates — the working tree was hiding a missing half (lessons: verify-from-clean-
        # head). Draining further would pile commits onto a broken main, and every
        # subsequent Minion would inherit a red baseline and be unable to tell its own
        # breakage from the inherited one.
        log(f"   Minion left main RED after #{tid} — halting the drain")
        return "head_broken"
    if rc == 5:
        # Quota or transport, not a verdict on the ticket. Continuing would burn the rest
        # of the queue writing false "could not fix" notes — which is exactly what the
        # 2026-08-02 nightly did to 11 tickets after the weekly limit hit at 15:28.
        log(f"   Minion CANNOT RUN (infrastructure/quota) — halting, #{tid} untouched")
        return "cannot_run"
    if rc != 0:
        log(f"   Minion could not close #{tid} (rc={rc}) — left open")
        return "minion_failed"

    try:
        claim = parse_claim(body)
    except ValueError as e:
        claim, result = {}, retest.unverified(retest.Why.CLAIM_UNREADABLE, e)
    else:
        result = retest.retest(claim)
    return retest.record(tid, claim, result).name.lower()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--go", action="store_true", help="actually run (default: list only)")
    ap.add_argument("--commit", action="store_true", help="let Minion commit its fixes")
    ap.add_argument("--max", type=int, default=0, help="cap tickets this run (0 = all)")
    ap.add_argument("--only", default="", help="comma-separated ticket ids to restrict to")
    ap.add_argument("--include", default="", help="extra ticket ids to add (e.g. 494)")
    a = ap.parse_args()
    STATE.mkdir(parents=True, exist_ok=True)

    rows = board()
    if a.include:
        have = {t for t, *_ in rows}
        for tid in (int(x) for x in a.include.split(",") if x.strip()):
            if tid in have:
                continue
            m = re.search(rf"#\s*{tid}\s+reported\s+(\w+)\s+\S+\s+(\S+)\s+(.*)", abt("list"))
            if m:
                rows.append((tid, m.group(1), m.group(2), m.group(3)))
            else:
                log(f"--include {tid}: not a reported ticket on the board — skipped")
    if a.only:
        keep = {int(x) for x in a.only.split(",") if x.strip()}
        rows = [r for r in rows if r[0] in keep]
    rows.sort(key=lambda r: (PRIORITY.get(r[1], 9), r[0]))
    if a.max:
        rows = rows[:a.max]

    log(f"backlog: {len(rows)} ticket(s)"
        + ("" if a.go else " — dry list, pass --go to run"))
    for tid, pri, to, title in rows:
        log(f"  #{tid} [{pri}/{to}] {title[:100]}")
    if not a.go:
        return 0

    tally = {}
    for tid, pri, to, title in rows:
        outcome = drain_one(tid, to, title, a.commit)
        tally[outcome] = tally.get(outcome, 0) + 1
        if outcome == "cannot_run":
            log("HALTED: the model is unavailable. Nothing is wrong with the queue; "
                "re-run when capacity returns.")
            break
        if outcome == "head_broken":
            # Everything after this would build on a red baseline and could not tell its
            # own breakage from the inherited one.
            log("HALTED: main does not pass its own gates from a clean checkout. "
                "Repair it before draining further.")
            break
    log("drain complete: " + " | ".join(f"{k} {v}" for k, v in sorted(tally.items())))
    if tally.get("cannot_run"):
        return 3
    return 2 if tally.get("head_broken") else 0


if __name__ == "__main__":
    sys.exit(main())
