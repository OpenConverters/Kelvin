"""The idle reaper for the Node cross-reference workers (server._XrefWorker.reap_if_idle).

A worker's WASM memory only grows: every family it has cross-referenced stays loaded (~2.6 GB for
all twelve), so a worker that has served nothing for KELVIN_XREF_IDLE_SECONDS (10 minutes) is
stopped and the next request starts a new one through the same path as the first start. These
tests drive a stand-in worker process that speaks the same line protocol, so they need no shards.

    python3 -m pytest mcp/test_xref_reaper.py
"""

import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest
import server as S

# Answers one JSON request per line, after sleeping `sleep` seconds, with its own pid.
FAKE_WORKER = """
import json, os, sys, time
for line in sys.stdin:
    request = json.loads(line)
    time.sleep(request.get("sleep", 0))
    print(json.dumps({"id": request["id"], "ok": True, "result": {"pid": os.getpid()}}), flush=True)
"""


@pytest.fixture()
def worker(monkeypatch):
    started = []

    def start():
        proc = subprocess.Popen([sys.executable, "-c", FAKE_WORKER], stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, text=True, bufsize=1)
        started.append(proc)
        return proc

    monkeypatch.setattr(S, "_xref_start", start)
    monkeypatch.setattr(S, "_xref_source_fingerprint", lambda: "fixed")
    monkeypatch.setattr(S, "_xref_reaper_start", lambda: None)   # the tests reap by hand
    w = S._XrefWorker("test")
    yield w, started
    for proc in started:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


def test_idle_worker_is_stopped_and_the_next_request_starts_a_new_one(worker):
    w, started = worker
    first = w.call({})["pid"]
    assert not w.reap_if_idle(60.0), "a worker used just now must not be stopped"
    time.sleep(0.3)
    assert w.reap_if_idle(0.2)
    assert w.proc is None and started[0].poll() is not None, "the process must have ended"
    assert not w.reap_if_idle(0.2), "nothing left to stop"
    second = w.call({})["pid"]
    assert second != first and len(started) == 2


def test_a_request_in_flight_is_never_stopped(worker):
    w, started = worker
    w.call({})
    time.sleep(0.2)
    answer = {}
    slow = threading.Thread(target=lambda: answer.update(w.call({"sleep": 1.0})))
    slow.start()
    time.sleep(0.2)                      # the request is now inside the worker
    reaped = [w.reap_if_idle(1e-6) for _ in range(20)]
    slow.join()
    assert not any(reaped), "the reaper stopped a worker while a request was in flight"
    assert answer.get("pid") == started[0].pid and started[0].poll() is None
    assert len(started) == 1


def test_idle_timeout_comes_from_the_environment(monkeypatch):
    monkeypatch.delenv("KELVIN_XREF_IDLE_SECONDS", raising=False)
    assert S._xref_idle_seconds() == 600.0
    monkeypatch.setenv("KELVIN_XREF_IDLE_SECONDS", "2.5")
    assert S._xref_idle_seconds() == 2.5
    for bad in ("0", "-1", "soon"):
        monkeypatch.setenv("KELVIN_XREF_IDLE_SECONDS", bad)
        with pytest.raises(ValueError):
            S._xref_idle_seconds()


def _limited(worker, limit):
    w, started = worker
    w.max_families = limit
    return w, started


def test_one_family_per_worker_replaces_the_process_for_another_family(worker):
    w, started = _limited(worker, 1)
    first = w.call({"op": "crossref", "family": "capacitor"})["pid"]
    assert w.call({"op": "crossref", "family": "capacitor"})["pid"] == first, \
        "the same family must reuse the worker"
    second = w.call({"op": "crossref", "family": "resistor"})["pid"]
    assert second != first and started[0].poll() is not None, \
        "a new family must get a fresh process and the old one must end"
    assert w.families == {"resistor"}


def test_two_families_per_worker_keeps_two_then_replaces(worker):
    w, started = _limited(worker, 2)
    a = w.call({"op": "crossref", "family": "capacitor"})["pid"]
    assert w.call({"op": "crossref", "family": "resistor"})["pid"] == a
    assert w.call({"op": "crossref", "family": "connector"})["pid"] != a
    assert len(started) == 2


def test_a_bom_counts_as_every_family(worker):
    w, started = _limited(worker, 1)
    a = w.call({"op": "crossref", "family": "capacitor"})["pid"]
    b = w.call({"op": "bom"})["pid"]
    assert b != a, "a BOM opens every family: it must not share a limited worker"
    c = w.call({"op": "crossref", "family": "capacitor"})["pid"]
    assert c != b, "after a BOM the worker holds everything, over any limit"


def test_no_limit_keeps_one_worker_for_every_family(worker):
    w, started = worker
    pids = {w.call({"op": "crossref", "family": f})["pid"]
            for f in ("capacitor", "resistor", "connector")}
    assert len(pids) == 1 and len(started) == 1


def test_reaping_forgets_the_families(worker):
    w, started = _limited(worker, 1)
    w.call({"op": "crossref", "family": "capacitor"})
    time.sleep(0.3)
    assert w.reap_if_idle(0.2) and w.families == set()


def test_max_families_comes_from_the_environment(monkeypatch):
    monkeypatch.delenv("KELVIN_XREF_MAX_FAMILIES", raising=False)
    assert S._xref_max_families() is None
    monkeypatch.setenv("KELVIN_XREF_MAX_FAMILIES", "1")
    assert S._xref_max_families() == 1
    for bad in ("0", "-1", "1.5", "one"):
        monkeypatch.setenv("KELVIN_XREF_MAX_FAMILIES", bad)
        with pytest.raises(ValueError):
            S._xref_max_families()
