"""The server stays answerable when something below it hangs, fills up or breaks (ABT #3931).

    python3 -m pytest mcp/test_review_robust.py       (needs the built PyKelvin and mcp/dist)

No catalogue: the engine is review_fakes', the worker process a few lines of Python. Local servers
listen on 127.0.0.1 at a port the system picks.
"""

import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest
import server as S
from errors import KelvinError, KelvinRuntimeError, Reason


def reason(call, *args, **kwargs):
    with pytest.raises((KelvinError, KelvinRuntimeError)) as caught:
        call(*args, **kwargs)
    return caught.value.reason


# --- (1) a worker that does not answer ---------------------------------------------------------

# Answers with its pid after `sleep` seconds; `do` makes it misbehave.
FAKE_WORKER = """
import json, os, sys, time
for line in sys.stdin:
    q = json.loads(line)
    time.sleep(q.get("sleep", 0))
    if q.get("do") == "half":
        sys.stdout.write('{"id": 1, "ok"'); sys.stdout.flush(); os._exit(1)
    if q.get("do") == "noise":
        print("not json", flush=True); continue
    if q.get("do") == "refuse":
        print(json.dumps({"id": q["id"], "ok": False, "error": "no such maker",
                          "reason": "UNKNOWN_MANUFACTURER", "choices": q["choices"]}), flush=True)
        continue
    print(json.dumps({"id": q["id"], "ok": True, "result": {"pid": os.getpid()}}), flush=True)
"""


def python_process(code):
    return subprocess.Popen([sys.executable, "-c", code], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, text=True, bufsize=1)


@pytest.fixture()
def make_worker(monkeypatch):
    started = []

    def start():
        started.append(python_process(FAKE_WORKER))
        return started[-1]

    monkeypatch.setattr(S, "_xref_start", start)
    monkeypatch.setattr(S, "_xref_source_fingerprint", lambda: "fixed")
    monkeypatch.setattr(S, "_xref_reaper_start", lambda: None)
    yield lambda **limits: (S._XrefWorker("test", **limits), started)
    for proc in started:
        proc.kill()
        proc.wait()


def test_a_worker_that_hangs_is_killed_at_its_deadline_and_replaced(make_worker):
    w, started = make_worker(reply_seconds=1.0)
    first = w.call({})["pid"]
    t0 = time.monotonic()
    assert reason(w.call, {"sleep": 30}) is Reason.WORKER_TIMEOUT
    assert time.monotonic() - t0 < 5
    assert started[0].poll() is not None and w.proc is None and w.families == set()
    assert w.call({})["pid"] != first
    time.sleep(1.2)                                  # an answered request's deadline is off
    assert started[1].poll() is None and w.call({})["pid"] == started[1].pid


def test_a_worker_that_dies_or_talks_nonsense_is_an_error_not_a_timeout(make_worker):
    w, started = make_worker()
    for do in ("half", "noise"):
        assert reason(w.call, {"do": do}) is Reason.WORKER_ERROR
        assert w.proc is None and started[-1].poll() is not None
    assert w.call({})["pid"] == started[-1].pid


def test_an_urgent_caller_gives_up_its_place_and_a_background_one_does_not(make_worker):
    w, _ = make_worker(queue_seconds=0.3)
    w.call({})
    slow = threading.Thread(target=w.call, args=({"sleep": 1.5},))
    slow.start()
    time.sleep(0.2)
    background = []
    waiting = threading.Thread(
        target=lambda: background.append(w.call({}, urgent=False)["pid"]))
    waiting.start()
    t0 = time.monotonic()
    assert reason(w.call, {}) is Reason.NOT_READY
    assert time.monotonic() - t0 < 1.0
    slow.join()
    waiting.join(5)
    assert background, "the background request must wait its turn, then run"
    assert w.call({})                                # nothing is left holding the worker


def test_a_worker_that_never_says_ready_is_a_timeout(monkeypatch, tmp_path):
    (tmp_path / "mosfet.kidx").write_text("")
    monkeypatch.setenv("KELVIN_SHARD_DIR", str(tmp_path))
    real, started = subprocess.Popen, []

    def popen(_command, **options):
        options["stderr"] = subprocess.DEVNULL
        started.append(real([sys.executable, "-c", code], **options))
        return started[-1]

    monkeypatch.setattr(S.subprocess, "Popen", popen)
    monkeypatch.setattr(S, "XREF_START_SECONDS", 0.5)
    code = "import time; time.sleep(60)"
    assert reason(S._xref_start) is Reason.WORKER_TIMEOUT
    code = "print('hello')"
    assert reason(S._xref_start) is Reason.WORKER_ERROR
    assert all(p.poll() is not None for p in started)


# --- (2) one kind of call cannot stall the others ----------------------------------------------

@pytest.fixture()
def data_dir(monkeypatch, tmp_path):
    (tmp_path / "data").mkdir()
    monkeypatch.setenv("KELVIN_TAS_DATA_DIR", str(tmp_path / "data"))
    monkeypatch.setenv("KELVIN_SHARD_DIR", str(tmp_path / "data"))
    monkeypatch.setattr(S, "_DATA_VERSION", None)
    return tmp_path / "data"


@pytest.fixture()
def client(monkeypatch, data_dir):
    import api
    from starlette.testclient import TestClient
    monkeypatch.setattr(api, "RATE_LIMIT", 0)
    with TestClient(S.build_app(), base_url="http://127.0.0.1",
                    raise_server_exceptions=False) as c:
        yield c


def answered(name, **arguments):
    from mcp.types import CallToolResult
    return CallToolResult(content=[], structuredContent={"mode": "details", "family": "mosfet"})


def test_a_full_kind_refuses_at_once_and_the_others_answer(client, monkeypatch):
    assert set(S.POOLS) == {S.POOL_XREF, S.POOL_ENGINE, S.POOL_BOM, S.POOL_LIGHT}
    let_go, codes = threading.Event(), []

    def stuck(*_args):
        let_go.wait(30)
        return answered("cross_reference")

    monkeypatch.setattr(S, "cross_reference", stuck)
    monkeypatch.setattr(S, "part_details", lambda *a: answered("part_details"))
    callers = [threading.Thread(target=lambda: codes.append(
        client.get("/api/v1/crossref/mosfet/X").status_code)) for _ in range(S.POOL_XREF.limit)]
    try:
        for c in callers:
            c.start()
        until = time.monotonic() + 10
        while S.POOL_XREF.running < S.POOL_XREF.limit and time.monotonic() < until:
            time.sleep(0.01)
        t0 = time.monotonic()
        full = client.get("/api/v1/crossref/mosfet/X")
        assert full.status_code != 200 and "limit" in full.json()["error"]["message"]
        assert client.get("/api/v1/part/mosfet/X").status_code == 200
        assert client.get("/health").status_code == 200            # busy is not stuck
        assert time.monotonic() - t0 < 5
        monkeypatch.setattr(S.POOL_XREF, "stall_seconds", 0.0)
        sick = client.get("/health")
        assert sick.status_code == 503 and sick.json()["stalled"] == ["cross-reference"]
    finally:
        let_go.set()
        for c in callers:
            c.join()
    assert codes == [200] * S.POOL_XREF.limit
    assert client.get("/health").status_code == 200 and S.POOL_XREF.running == 0


def test_a_failed_call_gives_its_place_back():
    import anyio
    pool = S.Pool("test", 1, 1.0)

    def fails():
        raise ValueError("x")

    for _ in range(3):
        with pytest.raises(ValueError):
            anyio.run(pool.run, fails)
    assert pool.running == 0 and anyio.run(pool.run, lambda: 7) == 7


def test_the_tools_run_in_their_own_kind(monkeypatch):
    """Through the MCP dispatch: with the cross-reference places taken, a page tool answers."""
    import asyncio
    monkeypatch.setattr(S.POOL_XREF, "running", S.POOL_XREF.limit)
    S._instrument_calls()

    def call(name, **arguments):
        return asyncio.run(S.mcp._tool_manager.call_tool(name, arguments))

    from mcp.server.fastmcp.exceptions import ToolError
    with pytest.raises(ToolError) as caught:
        call("cross_reference", family="mosfet", mpn="X")
    assert S.reason_of(caught.value, S.kelvin) is Reason.NOT_READY
    assert call("list_families")
