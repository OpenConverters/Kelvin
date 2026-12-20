"""The family-limit swap never holds two engines at once (the public server's OOM, 2026-12-19/20).

With KELVIN_ENGINE_MAX_FAMILIES=1, a call for a second family used to build a new engine while a
call on the first was still running, so both engines' families were resident (resistor +
capacitor > the 3 GB cap). These tests drive the real call path (_browse) with a fake engine that
counts how many engines are alive and whose browse() blocks until released, so they need no
catalogue.

    python3 -m pytest mcp/test_engine_swap.py
"""

import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest
import server as S
from errors import KelvinError, Reason


class FakeEngine:
    alive = 0
    most_alive = 0
    made = 0
    gates: dict[str, threading.Event] = {}
    entered: list[str] = []
    lock = threading.Lock()

    def __init__(self, *args):
        with FakeEngine.lock:
            FakeEngine.made += 1
            FakeEngine.alive += 1
            FakeEngine.most_alive = max(FakeEngine.most_alive, FakeEngine.alive)

    def __del__(self):
        with FakeEngine.lock:
            FakeEngine.alive -= 1

    def browse(self, family, query):
        with FakeEngine.lock:
            FakeEngine.entered.append(family)
        gate = FakeEngine.gates.get(family)
        if gate is not None:
            assert gate.wait(10), f"test gate for {family} never opened"
        return {"family": family}


@pytest.fixture()
def fake(monkeypatch):
    FakeEngine.alive = FakeEngine.most_alive = FakeEngine.made = 0
    FakeEngine.gates = {}
    FakeEngine.entered = []
    monkeypatch.setattr(S.kelvin, "Engine", FakeEngine)
    monkeypatch.setattr(S, "_engine", None)
    monkeypatch.setattr(S, "_engine_families", [])
    monkeypatch.setattr(S, "_data_dir", lambda: "data")
    monkeypatch.setattr(S, "_index_dir", lambda: "index")
    monkeypatch.setattr(S, "ENGINE_MAX_FAMILIES", 1)
    yield FakeEngine
    monkeypatch.setattr(S, "_engine", None)


def _call(family, out):
    def run():
        try:
            out[family] = S._browse(family, {})
        except Exception as error:          # recorded for the assertions
            out[family] = error
    thread = threading.Thread(target=run, daemon=True)
    thread.start()
    return thread


def _until(predicate, seconds=5.0):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if predicate():
            return True
        time.sleep(0.01)
    return False


def test_a_swap_waits_for_the_running_call_and_never_holds_two_engines(fake):
    fake.gates["resistor"] = threading.Event()
    out = {}
    a = _call("resistor", out)
    assert _until(lambda: fake.entered == ["resistor"])
    b = _call("capacitor", out)
    time.sleep(0.3)                          # the capacitor call must be waiting, not loading
    assert fake.entered == ["resistor"], "capacitor started while the resistor call held the engine"
    assert fake.alive == 1
    fake.gates["resistor"].set()
    a.join(5)
    b.join(5)
    assert out["resistor"] == {"family": "resistor"} and out["capacitor"] == {"family": "capacitor"}
    assert fake.most_alive == 1, "two engines were alive at once"
    assert fake.made == 2 and S._engine_families == ["capacitor"]


def test_a_swap_that_cannot_happen_in_time_is_refused_as_not_ready(fake, monkeypatch):
    monkeypatch.setattr(S, "ENGINE_SWAP_WAIT_SECONDS", 0.2)
    fake.gates["resistor"] = threading.Event()
    out = {}
    a = _call("resistor", out)
    assert _until(lambda: fake.entered == ["resistor"])
    b = _call("capacitor", out)
    b.join(5)
    error = out["capacitor"]
    assert isinstance(error, KelvinError) and error.reason is Reason.NOT_READY
    assert fake.most_alive == 1
    fake.gates["resistor"].set()
    a.join(5)
    assert out["resistor"] == {"family": "resistor"}


def test_calls_for_the_held_family_queue_behind_a_waiting_swap(fake):
    """Without this a steady stream of resistor calls would starve the capacitor call forever."""
    fake.gates["resistor"] = threading.Event()
    out = {}
    a = _call("resistor", out)
    assert _until(lambda: fake.entered == ["resistor"])
    b = _call("capacitor", out)
    time.sleep(0.2)
    c = _call("resistor", out)               # arrives while the capacitor swap is waiting
    time.sleep(0.2)
    assert fake.entered == ["resistor"], "a new resistor call jumped the waiting swap"
    fake.gates["resistor"].set()
    for t in (a, b, c):
        t.join(5)
    assert fake.entered[:2] == ["resistor", "capacitor"]
    assert fake.most_alive == 1


def test_calls_for_the_same_family_share_the_engine_without_waiting(fake):
    fake.gates["resistor"] = threading.Event()
    out = {}
    a = _call("resistor", out)
    assert _until(lambda: fake.entered == ["resistor"])
    second = {}
    b = _call("resistor", second)
    assert _until(lambda: fake.entered == ["resistor", "resistor"]), "a same-family call waited"
    fake.gates["resistor"].set()
    a.join(5)
    b.join(5)
    assert fake.made == 1 and fake.most_alive == 1
