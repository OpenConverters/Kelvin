"""One memory budget for the engine and the cross-reference workers (KELVIN_MEMORY_BUDGET_MB).

Each holder had its own family limit and nothing limited the sum: capacitor in the engine beside
another large family in the worker was the public server's OOM kill of 2026-12-25 (ABT #4093).
These tests drive the real call paths (_browse, _XrefWorker.call) with a fake engine and a stand-in
worker process, over empty shard files of a chosen size, so they need no catalogue. A family is
"in memory" here while its fake engine or its process is alive.

    python3 -m pytest mcp/test_memory_budget.py
"""

import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest
import server as S
from errors import KelvinError, Reason

FAKE_WORKER = """
import json, os, sys, time
for line in sys.stdin:
    request = json.loads(line)
    time.sleep(request.get("sleep", 0))
    print(json.dumps({"id": request["id"], "ok": True, "result": {"pid": os.getpid()}}), flush=True)
"""
MB = 1_000_000


class FakeEngine:
    alive = 0
    gates: dict[str, threading.Event] = {}
    entered: list[str] = []
    lock = threading.Lock()
    on_load = staticmethod(lambda: None)

    def __init__(self, *args):
        self.families = set()

    def __del__(self):
        if self.families:
            with FakeEngine.lock:
                FakeEngine.alive -= 1

    def browse(self, family, query):
        with FakeEngine.lock:
            if not self.families:
                FakeEngine.alive += 1
            FakeEngine.entered.append(family)
        self.families.add(family)
        FakeEngine.on_load()
        gate = FakeEngine.gates.get(family)
        if gate is not None:
            assert gate.wait(10), f"test gate for {family} never opened"
        return {"family": family}


@pytest.fixture()
def server(monkeypatch, tmp_path):
    """Two large families of 100 MB of shard and a small one, 1 byte in memory per shard byte."""
    for name, size in (("capacitor", 100), ("resistor", 100), ("mosfet", 1)):
        with open(tmp_path / f"{name}.kidx", "wb") as f:
            f.truncate(size * MB)                          # sparse: takes no disk
    monkeypatch.setenv("KELVIN_SHARD_DIR", str(tmp_path))
    started, both = [], []

    def start():
        started.append(subprocess.Popen([sys.executable, "-c", FAKE_WORKER], text=True, bufsize=1,
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE))
        both.append(FakeEngine.alive)                      # engines loaded beside a new worker
        return started[-1]

    def on_load():
        both.append(sum(p.poll() is None for p in started))

    FakeEngine.alive, FakeEngine.gates, FakeEngine.entered = 0, {}, []
    monkeypatch.setattr(FakeEngine, "on_load", staticmethod(on_load))
    monkeypatch.setattr(S.kelvin, "Engine", FakeEngine)
    for name, value in {"_engine": None, "_engine_families": [], "_engine_users": 0,
                        "_data_dir": lambda: "data", "_index_dir": lambda: "index",
                        "ENGINE_MAX_FAMILIES": 1, "ENGINE_BYTES_PER_SHARD_BYTE": 1.0,
                        "XREF_BYTES_PER_SHARD_BYTE": 1.0, "MEMORY_HOLD_SECONDS": 0.0,
                        "_xref_start": start, "_xref_source_fingerprint": lambda: "fixed",
                        "_xref_reaper_start": lambda: None}.items():
        monkeypatch.setattr(S, name, value)

    class Server:
        def __init__(self):
            self.started, self.both = started, both

        def budget(self, megabytes, **limits):
            monkeypatch.setattr(S, "_memory", S._Memory(megabytes and megabytes * MB))
            S._memory.register(S._ENGINE, S._engine_evict)
            self.worker = S._XrefWorker("test", 1, **limits)
            return self.worker

        def xref(self, family, **more):
            return self.worker.call({"op": "crossref", "family": family, **more})["pid"]

    yield Server()
    monkeypatch.setattr(S, "_engine", None)
    for proc in started:
        proc.kill()
        proc.wait()


def _thread(fn, *args, **kwargs):
    out = []

    def run():
        try:
            out.append(fn(*args, **kwargs))
        except Exception as error:                         # recorded for the assertions
            out.append(error)
    thread = threading.Thread(target=run, daemon=True)
    thread.start()
    return thread, out


def _until(predicate, seconds=5.0):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if predicate():
            return True
        time.sleep(0.01)
    return False


def _not_ready(call, *args, **kwargs):
    with pytest.raises(KelvinError) as caught:
        call(*args, **kwargs)
    return caught.value.reason is Reason.NOT_READY


def test_the_engine_stops_an_idle_worker_before_it_loads(server):
    server.budget(150)
    server.xref("resistor")
    S._browse("capacitor", {})
    assert server.started[0].poll() is not None, "the idle worker kept resistor in memory"
    assert server.both == [0, 0] and S._memory.held() == {"engine": 100 * MB}


def test_a_worker_drops_the_idle_engine_before_it_loads(server):
    server.budget(150)
    S._browse("capacitor", {})
    server.xref("resistor")
    assert FakeEngine.alive == 0 and S._engine_families == []
    assert server.both == [0, 0] and S._memory.held() == {"test": 100 * MB}
    S._browse("capacitor", {})                             # and the engine opens again after it
    assert server.both == [0, 0, 0]


def test_families_that_fit_together_stay(server):
    server.budget(150)
    server.xref("mosfet")
    S._browse("capacitor", {})
    assert server.started[0].poll() is None and server.both == [0, 1]


def test_without_a_budget_nothing_is_evicted(server):
    server.budget(None)
    server.xref("resistor")
    S._browse("capacitor", {})
    assert server.started[0].poll() is None and server.both == [0, 1]


def test_a_worker_in_use_is_never_stopped_and_the_engine_call_is_not_ready(server, monkeypatch):
    monkeypatch.setattr(S, "ENGINE_SWAP_WAIT_SECONDS", 0.3)
    server.budget(150)
    server.xref("resistor")
    slow, answer = _thread(server.xref, "resistor", sleep=1.0)
    time.sleep(0.2)
    assert _not_ready(S._browse, "capacitor", {})
    slow.join(5)
    assert answer == [server.started[0].pid] and FakeEngine.entered == []
    assert S._memory.held() == {"test": 100 * MB}
    S._browse("capacitor", {})                             # the retry finds the worker idle
    assert server.both == [0, 0]


def test_an_engine_in_use_is_never_dropped_and_the_worker_call_is_not_ready(server):
    server.budget(150, queue_seconds=0.3)
    FakeEngine.gates["capacitor"] = threading.Event()
    slow, answer = _thread(S._browse, "capacitor", {})
    assert _until(lambda: FakeEngine.entered == ["capacitor"])
    assert _not_ready(server.xref, "resistor")
    assert server.started == [] and FakeEngine.alive == 1
    FakeEngine.gates["capacitor"].set()
    slow.join(5)
    assert answer == [{"family": "capacitor"}]
    assert server.xref("resistor") and server.both == [0, 0]


def test_a_steady_stream_on_one_holder_does_not_starve_the_other(server):
    """Overlapping engine calls keep the engine in use at every moment; the waiter still gets in."""
    server.budget(150)
    S._browse("capacitor", {})
    over = threading.Event()
    failed = []

    def crawl():
        while not over.is_set():
            try:
                with S._engine_session("capacitor"):
                    time.sleep(0.05)
            except Exception as error:                     # noqa: BLE001
                failed.append(error)

    crawlers = [threading.Thread(target=crawl, daemon=True) for _ in range(4)]
    for c in crawlers:
        c.start()
    t0 = time.monotonic()
    assert server.xref("resistor")
    assert time.monotonic() - t0 < 5
    over.set()
    for c in crawlers:
        c.join(10)
    assert not failed


def test_both_sides_at_once_neither_deadlock_nor_pass_the_budget(server):
    """Callers of two large families on both holders, all at once: every call is answered."""
    server.budget(150)
    peak, over = [], threading.Event()

    def watch():
        while not over.is_set():
            peak.append(sum(S._memory.held().values()))
            time.sleep(0.001)

    watcher = threading.Thread(target=watch, daemon=True)
    watcher.start()
    calls = []
    for i in range(6):
        family = ("capacitor", "resistor")[i % 2]
        calls.append(_thread(S._browse, family, {}))
        calls.append(_thread(server.xref, family))
    for thread, _ in calls:
        thread.join(30)
    over.set()
    watcher.join(5)
    assert all(not t.is_alive() for t, _ in calls), "a call never came back"
    assert not [out for _, out in calls if isinstance(out[0], Exception)]
    assert max(peak) == 100 * MB and set(server.both) == {0}


def test_alternating_callers_take_turns_instead_of_loading_per_call(server, monkeypatch):
    monkeypatch.setattr(S, "MEMORY_HOLD_SECONDS", 1.0)
    server.budget(150)
    S._browse("capacitor", {})
    server.xref("resistor")                                # nothing recent was pushed out: at once
    t0 = time.monotonic()
    waiting, _ = _thread(S._browse, "capacitor", {})
    first = server.started[0].pid
    while time.monotonic() - t0 < 0.6:
        assert server.xref("resistor") == first, "the worker lost its family within its turn"
    waiting.join(10)
    assert time.monotonic() - t0 >= 0.8 and len(server.started) == 1
    assert FakeEngine.entered == ["capacitor", "capacitor"]


def test_a_worker_that_does_not_start_or_dies_gives_its_memory_back(server, monkeypatch):
    server.budget(150)
    server.xref("resistor")
    server.started[0].kill()
    server.started[0].wait()
    server.xref("mosfet")                                  # a new process, counted as mosfet alone
    assert S._memory.held() == {"test": MB}

    def broken():
        raise KelvinError(Reason.WORKER_ERROR, "did not start")
    monkeypatch.setattr(S, "_xref_start", broken)
    with pytest.raises(KelvinError):
        server.xref("resistor")
    assert S._memory.held() == {}


def test_a_second_family_that_does_not_fit_replaces_the_first(server, monkeypatch):
    """Family limits above one: growing past the budget replaces the holder's own families."""
    monkeypatch.setattr(S, "ENGINE_MAX_FAMILIES", None)
    server.budget(150)
    S._browse("capacitor", {})
    S._browse("mosfet", {})
    assert S._engine_families == ["capacitor", "mosfet"]
    S._browse("resistor", {})
    assert S._engine_families == ["resistor"] and FakeEngine.alive == 1
    assert S._memory.held() == {"engine": 100 * MB}


def test_a_family_larger_than_the_budget_is_a_configuration_error(server):
    server.budget(50)
    for call in (lambda: S._browse("capacitor", {}), lambda: server.xref("capacitor"),
                 lambda: server.worker.call({"op": "bom"})):
        with pytest.raises(KelvinError) as caught:
            call()
        assert caught.value.reason is Reason.CONFIGURATION
    assert S._memory.held() == {} and server.started == []


def test_the_curves_count_for_a_worker_only(server, tmp_path):
    server.budget(150)
    with open(tmp_path / "capacitor.curves.kidx", "wb") as f:
        f.truncate(40 * MB)
    assert S._xref_bytes({"capacitor"}) == 140 * MB and S._engine_bytes(["capacitor"]) == 100 * MB
    assert S._xref_bytes({"*"}) == 241 * MB


def test_the_budget_comes_from_the_environment(monkeypatch):
    monkeypatch.delenv("KELVIN_MEMORY_BUDGET_MB", raising=False)
    assert S._memory_budget() is None
    monkeypatch.setenv("KELVIN_MEMORY_BUDGET_MB", "3000")
    assert S._memory_budget() == 3_000_000_000
    for bad in ("0", "-1", "3.5", "3G"):
        monkeypatch.setenv("KELVIN_MEMORY_BUDGET_MB", bad)
        with pytest.raises(ValueError):
            S._memory_budget()


# Shard bytes of the live v35 release (2026-12-29), .kidx and .curves.kidx.
V35_CAPACITOR = (330_950_199, 131_640_184)
V35_RESISTOR = (525_153_523, 0)


def test_the_unit_file_budget_refuses_the_sum_that_was_killed():
    unit = (Path(__file__).parent.parent / "web/scripts/kelvin-mcp-public.service").read_text()
    lines = unit.splitlines()
    budget = next(int(l.rsplit("=", 1)[1]) for l in lines if "KELVIN_MEMORY_BUDGET_MB=" in l
                  and not l.startswith("#"))
    cap = next(l.split("=")[1] for l in lines if l.startswith("MemoryMax="))
    assert cap == "4G"
    # By the server's own estimates (Alf 2026-12-29; before: 1880 < budget < 3120, the measured
    # sizes of the kill of 2026-12-25). The largest family alone must fit, or every call for it is
    # refused; capacitor and resistor together, the kill of 2026-12-29, must not.
    engine = lambda shard: shard[0] * S.ENGINE_BYTES_PER_SHARD_BYTE / 1e6
    worker = lambda shard: sum(shard) * S.XREF_BYTES_PER_SHARD_BYTE / 1e6
    assert budget >= engine(V35_RESISTOR), "resistor alone must fit"
    assert budget < engine(V35_CAPACITOR) + worker(V35_RESISTOR)
    assert budget < engine(V35_RESISTOR) + worker(V35_CAPACITOR)
