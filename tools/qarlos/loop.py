#!/usr/bin/env python3
"""The self-improvement loop: Qarlos finds, Minion fixes, Qarlos confirms.

    audit  ->  file  ->  fix  ->  RE-TEST THE SAME CASE  ->  resolve or reopen

The re-test is what makes this a loop rather than two tools in a trenchcoat. After Minion
changes something, retest.py rebuilds the engine and the shards, runs the ticket's own case
(the same original, target makers and candidate) and asks the judge about that one claim.
The ticket is resolved only when the answer is "gone"; a re-test that could not look says
"not verified" and leaves it open. "Minion says it fixed it" never closes a ticket.

WHAT IT WILL NOT DO ON ITS OWN
  * commit — unless --commit is passed (Minion leaves the tree dirty for review by default)
  * touch a schema — Minion reverts and stops if it does
  * run forever without a bound — --iterations caps the rounds, --max-fixes the repairs

  loop.py --iterations 1                 # one round, report only, nothing filed
  loop.py --iterations 1 --file          # file tickets, run Minion, re-test
  loop.py --iterations 10 --file --commit --interval 3600
"""
import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import qarlos  # noqa: E402
import retest  # noqa: E402
from retest import log  # noqa: E402

QARLOS = HERE / "qarlos.py"
MINION = HERE / "minion.py"
STATE = Path.home() / ".qarlos"


class AuditFailed(RuntimeError):
    """The audit did not run to its end. Not the same thing as an audit without findings."""


def audit(args, out_json):
    """Run qarlos.py and read ITS result. The file of an earlier run is removed first: a crash
    used to hand Minion the previous round's findings, or read as "nothing found"."""
    out_json = Path(out_json)
    out_json.unlink(missing_ok=True)
    p = subprocess.run([sys.executable, str(QARLOS), "--json", str(out_json)] + args, text=True)
    if p.returncode != 0:
        raise AuditFailed(f"qarlos exited {p.returncode}")
    try:
        return json.loads(out_json.read_text())
    except (OSError, ValueError) as e:
        raise AuditFailed(f"qarlos left no readable result: {e}") from e


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iterations", type=int, default=1)
    ap.add_argument("--interval", type=int, default=0, help="seconds between rounds")
    ap.add_argument("--per-family", type=int, default=2)
    ap.add_argument("--families", default="")
    ap.add_argument("--max-fixes", type=int, default=3, help="Minion runs per round")
    ap.add_argument("--file", action="store_true", help="file ABT tickets")
    ap.add_argument("--commit", action="store_true", help="let Minion commit its fixes")
    ap.add_argument("--model", default="")
    a = ap.parse_args()
    STATE.mkdir(parents=True, exist_ok=True)

    failed = 0
    for it in range(1, a.iterations + 1):
        log(f"═══ round {it}/{a.iterations} ═══")
        base = ["--per-family", str(a.per_family)]
        if a.families:
            base += ["--families", a.families]
        if a.model:
            base += ["--model", a.model]
        if a.file:
            base += ["--file"]

        try:
            res = audit(base, STATE / f"round{it}.json")
        except AuditFailed as e:
            log(f"round {it}: AUDIT FAILED, no result: {e}")
            failed += 1
            if a.interval and it < a.iterations:
                time.sleep(a.interval)
            continue
        found = [f for f in res.get("findings", []) if f.get("abt")]
        log(f"round {it}: {res.get('clean',0)} clean, {res.get('claimed',0)} claimed, "
            f"{res.get('refuted',0)} refuted by self-check, {res.get('errors',0)} errors, "
            f"{len(found)} filed")

        if not found:
            if a.interval and it < a.iterations:
                time.sleep(a.interval)
            continue

        for f in found[:a.max_fixes]:
            tid = f["abt"]
            log(f"── Minion on ABT #{tid}: {f['title'][:90]}")
            cmd = [sys.executable, str(MINION), str(tid)]
            if a.commit:
                cmd.append("--commit")
            rc = subprocess.run(cmd, text=True).returncode
            if rc != 0:
                log(f"   Minion could not close #{tid} (rc={rc}) — left open")
                continue

            # Only Outcome.GONE resolves; retest.record is the one place that does it.
            claim = f["claim"]
            retest.record(tid, claim, retest.retest(claim, a.model or qarlos.DEFAULT_MODEL))

        if a.interval and it < a.iterations:
            log(f"sleeping {a.interval}s")
            time.sleep(a.interval)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
