"""What a BOM run stores, how long it stays, and what a failing disk does to a job (ABT #3930).

    python3 -m pytest mcp/test_review_bom_storage.py

The cross-reference worker is a stand-in; the files are real, in a temporary work directory.
"""

import contextlib
import errno
import json
import os
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest

import artifacts
import server as S
from errors import KelvinError, Reason, reason_of

OLD = 49 * 3600
A, B = "a" * 12, "b" * 12


@pytest.fixture(autouse=True)
def work(tmp_path, monkeypatch):
    folder = tmp_path / "work"
    folder.mkdir()
    monkeypatch.setenv("KELVIN_WORK_DIR", str(folder))
    monkeypatch.setattr(S, "WORK", S._WorkFiles())
    monkeypatch.setattr(S, "JOBS", S._Jobs())
    return folder


def reason(fn, *args, **kwargs) -> Reason:
    with pytest.raises(Exception) as caught:
        fn(*args, **kwargs)
    return reason_of(caught.value, S.kelvin)


def age(path: Path, seconds: float = OLD) -> None:
    then = time.time() - seconds
    if path.is_dir() and not path.is_symlink():
        for child in path.iterdir():
            os.utime(child, (then, then), follow_symlinks=False)
    os.utime(path, (then, then), follow_symlinks=False)


def put(path: Path, text: str = "{}") -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    return path


class Worker:
    """The batch worker: every line exactly identified, with one large candidate."""

    def __init__(self):
        self.gate = threading.Event()
        self.gate.set()
        self.error = None

    def call(self, request, urgent=False):
        assert self.gate.wait(20)
        if self.error:
            raise self.error
        return {"groups": [{
            "key": line["key"], "match": "exact", "family": "resistor",
            "query": line["partNumber"],
            "original": {"mpn": line["partNumber"], "manufacturer": "Yageo"},
            "xref": {"ranked": [{"mpn": "SUB1", "manufacturer": "Vishay", "status": "recommended",
                                 "grade": "drop_in", "penalty": 0, "params": [],
                                 "notes": ["n" * 30_000]}],
                     "poolTotal": 1, "poolScored": 1, "targets": ["Vishay"],
                     "origVerified": True}} for line in request["lines"]]}


@pytest.fixture
def worker(monkeypatch):
    fake = Worker()
    monkeypatch.setattr(S, "XREF_BATCH", fake)
    return fake


def bom(tmp_path, body="R1-R4,X1,\nC9,X2,\n", name="b.csv") -> str:
    path = tmp_path / name
    path.write_text("Designator,MPN,Note\n" + body, encoding="utf-8")
    return str(path)


def run(path, **kwargs) -> dict:
    return S._crossref_bom_call(path, None, True, 5, 30, **kwargs).structuredContent


def handle_in(work: Path) -> str:
    folder, = work.glob("bom-*")
    return folder.name[4:]


def ended(job: str) -> S._Job:
    for _ in range(400):
        found = S.JOBS.get(job)
        if found.state in ("done", "failed"):
            return found
        time.sleep(0.02)
    raise AssertionError("the job did not end")


# --- what a sweep removes, and what it never does -----------------------------------------------

def test_expired_results_go_and_recent_ones_stay(work):
    for name, seconds in ((A, OLD), (B, 47 * 3600)):
        put(work / f"bom-{name}/crossref.json")
        put(work / f"jobs/{name}.json")
        age(work / f"bom-{name}", seconds)
        age(work / f"jobs/{name}.json", seconds)
    age(put(work / f"jobs/{'c' * 12}.tmp"))
    assert sorted(S.WORK.sweep()) == [f"bom-{A}", f"jobs/{A}.json", f"jobs/{'c' * 12}.tmp"]
    assert (work / f"bom-{B}/crossref.json").exists() and (work / f"jobs/{B}.json").exists()
    assert not (work / f"bom-{A}").exists()


def test_nothing_else_is_ever_removed(work, tmp_path):
    keep = [put(work / n) for n in (
        "crossref.json", f"{A}.json", "notes.txt", f"bom-{A}.json",
        f"bom-{A[:11]}/crossref.json", f"bom-{A}0/crossref.json", f"bom-{'A' * 12}/crossref.json",
        f"bom-{'g' * 12}/crossref.json", f"xbom-{A}/crossref.json", f"bom-{A}\n/crossref.json",
        f"bom-{A}/crossref.json", f"bom-{A}/mine.txt",                # an unknown file beside it
        f"bom-{B}/crossref.json/deep.txt",                            # a directory by that name
        f"jobs/{A}.csv", f"jobs/{A}.json.bak", f"jobs/{A[:11]}.json", f"jobs/{'A' * 12}.json",
        f"jobs/{A}.json\n", "jobs/board.json", f"jobs/sub/{A}.json", f"jobs/{B}.json/deep.txt",
        f"other/bom-{A}/crossref.json", f"other/jobs/{A}.json")]
    outside = put(tmp_path / f"outside/bom-{A}/crossref.json")
    (work / f"bom-{'d' * 12}").symlink_to(outside.parent)
    (work / f"jobs/{'d' * 12}.json").symlink_to(outside)
    linked = work / f"bom-{'e' * 12}"
    linked.mkdir()
    (linked / "crossref.json").symlink_to(outside)
    before = sorted(str(p) for p in tmp_path.rglob("*"))
    for path in sorted(tmp_path.rglob("*"), key=lambda p: -len(p.parts)):
        os.utime(path, (1, 1), follow_symlinks=False)
    assert S.WORK.sweep() == []
    assert sorted(str(p) for p in tmp_path.rglob("*")) == before
    assert all(p.exists() for p in keep) and outside.exists()


def test_a_jobs_directory_that_is_a_link_is_not_followed(work, tmp_path):
    elsewhere = put(tmp_path / f"elsewhere/{A}.json")
    age(elsewhere)
    (work / "jobs").symlink_to(elsewhere.parent)
    assert S.WORK.sweep() == [] and elsewhere.exists()


def test_a_missing_work_directory_is_nothing_to_sweep(work):
    work.rmdir()
    assert S.WORK.sweep() == []


def test_a_result_in_use_is_not_removed(work):
    age(put(work / f"bom-{A}/crossref.json").parent)
    age(put(work / f"jobs/{A}.json"))
    with S.WORK.using(("bom", A), ("job", A)):
        with S.WORK.using(("bom", A)):            # two readers; one leaves
            pass
        assert S.WORK.sweep() == []
    assert len(S.WORK.sweep()) == 2


def test_a_sweep_while_a_result_is_being_read_leaves_it(work, tmp_path, worker, monkeypatch):
    run(bom(tmp_path))
    handle = handle_in(work)
    real = S._load_json

    def load(path):
        age(path.parent)                          # as if the file were old and never touched
        assert S.WORK.sweep() == []
        return real(path)
    monkeypatch.setattr(S, "_load_json", load)
    assert S.crossref_bom_line(handle, "R1").structuredContent["total"] == 1


@pytest.mark.parametrize("read", [
    lambda h: S.crossref_bom_line(h, "R1"), lambda h: S.crossref_bom_lines(h, limit=1)])
def test_reading_a_result_keeps_it(work, tmp_path, worker, read):
    run(bom(tmp_path))
    handle = handle_in(work)
    age(work / f"bom-{handle}", 47 * 3600)
    read(handle)
    assert S.WORK.sweep(time.time() + 47 * 3600) == []
    # production's cleanup goes by the directory's own time
    assert time.time() - (work / f"bom-{handle}").stat().st_mtime < 60
    assert S.WORK.sweep(time.time() + OLD) == [f"bom-{handle}"]
    assert reason(read, handle) is Reason.NOT_FOUND


def test_a_new_run_sweeps_what_expired(work, tmp_path, worker):
    age(put(work / f"bom-{A}/crossref.json").parent)
    run(bom(tmp_path))
    assert not (work / f"bom-{A}").exists() and handle_in(work) != A


# --- one candidate list per group ---------------------------------------------------------------

def test_designators_of_one_row_share_their_candidates_on_disk(work, tmp_path, worker, monkeypatch):
    path = bom(tmp_path, "R1-R2000,X1,\nR2001,X1,hand solder\nR2002,X1,\n")
    full = []
    real = S._bom_line
    monkeypatch.setattr(S, "_bom_line", lambda src, g: full.append(real(src, g)) or full[-1])
    run(path)
    stored = work / f"bom-{handle_in(work)}/crossref.json"
    assert stored.stat().st_size < 3_000_000              # 60 MB with a copy per designator
    lines = json.loads(stored.read_text())["full"]["lines"]
    computed = [json.loads(json.dumps(line)) for line, _ in full]
    assert [S._full_line(lines, line) for line in lines] == computed
    got = S.crossref_bom_line(handle_in(work), "R2001").structuredContent["lines"][0]
    assert got == computed[2000] and got["_bomNote"] == "hand solder" and got["candidates"]


def test_a_key_only_the_first_line_has_is_not_given_to_the_others():
    first = {"ref": "R1", "_bomNote": "x", "candidates": [1]}
    line = {"ref": "R2", "candidates": first["candidates"]}
    lines = [first, S._line_delta(line, first, 0)]
    assert "candidates" not in lines[1] and S._full_line(lines, lines[1]) == line


def test_a_result_stored_by_the_previous_version_is_read(work):
    lines = [{"ref": r, "mpn": None, "status": "unsourced", "_identification": {"bomRow": 2}}
             for r in ("R1", "R2")]
    put(work / f"bom-{A}/crossref.json", json.dumps(
        {"name": "b", "full": {"lines": lines, "caveat": ""}, "inline": lines}))
    assert S.crossref_bom_line(A, "R2").structuredContent["lines"][0]["ref"] == "R2"


# --- jobs ---------------------------------------------------------------------------------------

@pytest.fixture
def as_job(monkeypatch):
    monkeypatch.setattr(S, "BOM_SYNC_MAX_LINES", 0)


def test_a_finished_job_leaves_memory_and_is_read_from_disk(work, tmp_path, worker, as_job):
    job = run(bom(tmp_path))["job"]
    assert ended(job).state == "done"
    for _ in range(100):
        if not S.JOBS._jobs:
            break
        time.sleep(0.02)
    assert S.JOBS._jobs == {} and S.WORK._used == {}
    result = S.job_result(job).structuredContent
    assert result["state"] == "done" and result["result"]["total"] == 5
    assert not {"crossref", "reason"} & set(result)       # the envelope is the shared contract's


def test_a_job_and_its_cross_reference_are_kept_together(work, tmp_path, worker, as_job):
    job = run(bom(tmp_path))["job"]
    ended(job)
    time.sleep(0.1)
    handle = handle_in(work)
    for read in (lambda: S.job_result(job), lambda: S.crossref_bom_lines(handle)):
        age(work / f"bom-{handle}")
        age(work / f"jobs/{job}.json")
        read()
        assert S.WORK.sweep() == []
    assert len(S.WORK.sweep(time.time() + OLD)) == 2
    assert reason(S.job_result, job) is Reason.NOT_FOUND


def test_a_queued_or_running_job_never_expires(work, tmp_path, worker, as_job):
    worker.gate.clear()
    jobs = [run(bom(tmp_path))["job"] for _ in range(2)]
    time.sleep(0.1)
    for job in jobs:
        age(work / f"jobs/{job}.json")
    assert S.WORK.sweep() == []
    worker.gate.set()
    assert [ended(j).state for j in jobs] == ["done", "done"]


def test_the_queue_is_bounded(work, tmp_path, worker, as_job):
    worker.gate.clear()
    path = bom(tmp_path)
    jobs = [run(path)["job"] for _ in range(S.JOB_QUEUE_MAX)]
    assert reason(run, path) is Reason.NOT_READY
    worker.gate.set()
    assert {ended(j).state for j in jobs} == {"done"}
    assert run(path)["mode"] == "job"


def full_disk(monkeypatch, when):
    real = Path.write_text

    def write(self, *args, **kwargs):
        if when(self, args[0]):
            raise OSError(errno.ENOSPC, "No space left on device")
        return real(self, *args, **kwargs)
    monkeypatch.setattr(Path, "write_text", write)


@pytest.mark.parametrize("state", ["running", "done"])
def test_a_job_whose_state_cannot_be_stored_fails(work, tmp_path, worker, as_job, monkeypatch,
                                                  state):
    full_disk(monkeypatch, lambda path, text: path.parent.name == "jobs"
              and json.loads(text)["state"] in (state, "failed"))
    job = run(bom(tmp_path))["job"]
    time.sleep(0.5)
    found = S.JOBS.get(job)
    assert (found.state, found.reason) == ("failed", "STORAGE_ERROR")
    assert S.job_status(job).structuredContent["error"]
    assert reason(S.job_result, job) is Reason.JOB_FAILED


def test_a_job_that_cannot_be_recorded_is_not_queued(work, tmp_path, worker, as_job, monkeypatch):
    path = bom(tmp_path)
    full_disk(monkeypatch, lambda path, text: True)
    assert reason(run, path) is Reason.STORAGE_ERROR
    assert S.JOBS._jobs == {} and S.WORK._used == {}


def test_a_result_that_cannot_be_stored_is_refused_and_leaves_no_half_file(
        work, tmp_path, worker, monkeypatch):
    full_disk(monkeypatch, lambda path, text: path.name == "crossref.tmp")
    assert reason(run, bom(tmp_path)) is Reason.STORAGE_ERROR
    assert not [p for p in work.rglob("*") if p.is_file()]


def test_a_failed_job_keeps_the_reason_of_what_failed(work, tmp_path, worker, as_job):
    worker.error = KelvinError(Reason.DATA_ERROR, "no shard")
    job = run(bom(tmp_path))["job"]
    ended(job)
    time.sleep(0.1)
    assert S.JOBS._jobs == {} and S.JOBS.get(job).reason == "DATA_ERROR"
    assert reason(S.job_result, job) is Reason.JOB_FAILED


def test_an_unfinished_job_is_not_ready(work, tmp_path, worker, as_job):
    worker.gate.clear()
    job = run(bom(tmp_path))["job"]
    assert reason(S.job_result, job) is Reason.NOT_READY
    worker.gate.set()
    ended(job)


def test_a_damaged_stored_file_is_said(work):
    put(work / f"jobs/{A}.json", "{")
    put(work / f"bom-{A}/crossref.json", "{")
    assert reason(S.job_status, A) is Reason.STORAGE_ERROR
    assert reason(S.crossref_bom_lines, A) is Reason.STORAGE_ERROR


# --- which files are read -----------------------------------------------------------------------

def test_a_local_file_that_is_not_a_bom_by_name_is_not_opened(tmp_path):
    secret = put(tmp_path / ".env", "TOKEN=supersecretvalue\n")
    for ref in (str(secret), secret.as_uri(), str(put(tmp_path / "id_rsa", "supersecretvalue"))):
        with pytest.raises(KelvinError) as caught:
            S._read_bom(ref)
        assert caught.value.reason is Reason.BOM_UNREADABLE
        assert "supersecretvalue" not in str(caught.value)
    pipe = tmp_path / "pipe.csv"
    os.mkfifo(pipe)
    assert reason(S._read_bom, str(pipe)) is Reason.BOM_UNREADABLE


def test_a_bom_suffix_in_capitals_is_read(tmp_path):
    assert len(S._read_bom(bom(tmp_path, name="BOARD.CSV"))[0]["rows"]) == 5


def test_a_file_over_a_limit_has_its_own_reason(tmp_path):
    assert reason(S._read_bom, bom(tmp_path, "R1-R9000,X,\n")) is Reason.BOM_TOO_LARGE


def test_a_fetch_stops_at_the_bom_limit(monkeypatch):
    served = []

    class Endless:
        def read(self, size):
            served.append(size)
            return b"a" * size
    monkeypatch.setattr(artifacts.urllib.request, "urlopen",
                        lambda *a, **k: contextlib.nullcontext(Endless()))
    assert reason(S._read_bom, "https://host/board.csv") is Reason.BOM_TOO_LARGE
    assert sum(served) <= 12 * 1024 * 1024
