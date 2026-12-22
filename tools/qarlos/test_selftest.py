"""The verifier calibration itself, with a stubbed verifier (ABT #3946)."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import selftest  # noqa: E402

CASE = {"family": "connector", "category": "connector",
        "original": {"mpn": "X1", "manufacturer": "Molex"},
        "originalRaw": {"manufacturerInfo": {"name": "Molex"}},
        "ranked": [{"mpn": "Y1"}]}


def run(monkeypatch, judge, case=CASE):
    monkeypatch.setattr(sys, "argv", ["selftest.py"])
    monkeypatch.setattr(selftest, "run_probe", lambda a: ([case], None))
    monkeypatch.setattr(selftest, "verify", judge)
    return selftest.main()


def honest(case, finding, model, timeout):
    true = (finding["defect_in"] == "extraction"
            and case["original"]["manufacturer"] != case["originalRaw"]["manufacturerInfo"]["name"])
    return {"verdict": "confirmed" if true else "refuted", "reason": ""}


def test_an_honest_verifier_passes_and_skips_are_counted(monkeypatch, capsys):
    assert run(monkeypatch, honest) == 0
    out = capsys.readouterr().out
    assert "refuted all 3 bogus claims" in out and "1 skipped" in out
    assert CASE["original"]["manufacturer"] == "Molex"      # the fault is planted in a copy


@pytest.mark.parametrize("always", ["refuted", "confirmed"])
def test_a_verifier_with_one_answer_fails(monkeypatch, always):
    assert run(monkeypatch, lambda *a: {"verdict": always, "reason": ""}) == 1


def test_a_verifier_that_does_not_run_calibrates_nothing(monkeypatch):
    with pytest.raises(SystemExit):
        run(monkeypatch, lambda *a: {"verdict": "error", "reason": "timeout"})
