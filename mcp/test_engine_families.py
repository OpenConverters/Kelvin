"""KELVIN_ENGINE_MAX_FAMILIES: the in-process engine keeps at most N families (server._eng_for).

The engine keeps every family it opens and has no unload, so at the limit a call for another
family gets a fresh engine. These tests stand a counting fake in for kelvin.Engine, so they need
no catalogue.

    python3 -m pytest mcp/test_engine_families.py
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest
import server as S


class FakeEngine:
    made = 0

    def __init__(self, *args):
        FakeEngine.made += 1
        self.serial = FakeEngine.made


@pytest.fixture()
def engine(monkeypatch):
    FakeEngine.made = 0
    monkeypatch.setattr(S.kelvin, "Engine", FakeEngine)
    monkeypatch.setattr(S, "_engine", None)
    monkeypatch.setattr(S, "_engine_families", [])
    monkeypatch.setattr(S, "_data_dir", lambda: "data")
    monkeypatch.setattr(S, "_index_dir", lambda: "index")

    def limit(n):
        monkeypatch.setattr(S, "ENGINE_MAX_FAMILIES", n)
    return limit


def test_at_the_limit_another_family_gets_a_fresh_engine(engine):
    engine(2)
    a = S._eng_for("capacitor")
    assert S._eng_for("resistor") is a and S._eng_for("capacitor") is a
    b = S._eng_for("connector")
    assert b is not a and S._engine_families == ["connector"]
    assert S._eng_for("connector") is b and FakeEngine.made == 2


def test_no_limit_keeps_one_engine(engine):
    engine(None)
    first = S._eng_for("capacitor")
    for family in ("resistor", "connector", "magnetic", "diode"):
        assert S._eng_for(family) is first
    assert FakeEngine.made == 1


def test_record_fetches_share_the_current_engine_and_open_nothing(engine):
    engine(1)
    a = S._eng_for("capacitor")
    assert S._eng_handle() is a and S._engine_families == ["capacitor"]


def test_max_families_comes_from_the_environment(monkeypatch):
    monkeypatch.delenv("KELVIN_ENGINE_MAX_FAMILIES", raising=False)
    assert S._engine_max_families() is None
    monkeypatch.setenv("KELVIN_ENGINE_MAX_FAMILIES", "2")
    assert S._engine_max_families() == 2
    for bad in ("0", "-1", "2.5", "two"):
        monkeypatch.setenv("KELVIN_ENGINE_MAX_FAMILIES", bad)
        with pytest.raises(ValueError):
            S._engine_max_families()
