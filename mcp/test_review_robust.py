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
    return TestClient(S.build_app(), raise_server_exceptions=False)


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


# --- (3) one status per reason, always JSON, no server paths -----------------------------------

SECRET = "/cache/kelvin-secret/dir"


def test_every_reason_has_a_status_and_every_error_status_a_code():
    import api
    import errors
    assert set(errors.HTTP_STATUS) == set(Reason) == set(errors.PAGE_HTTP_STATUS)
    assert set(errors.HTTP_STATUS.values()) <= set(api._CODES)
    assert {r for r in Reason if errors.HTTP_STATUS[r] == 503} == {
        Reason.NOT_READY, Reason.DATA_ERROR, Reason.INDEX_UNAVAILABLE, Reason.WORKER_ERROR,
        Reason.STORAGE_ERROR, Reason.CONFIGURATION}
    assert errors.HTTP_STATUS[Reason.WORKER_TIMEOUT] == 504


@pytest.mark.parametrize("error, status, code, retry", [
    (KelvinError(Reason.NOT_READY, "busy, retry"), 503, "unavailable", True),
    (KelvinRuntimeError(Reason.WORKER_ERROR, f"ENOENT {SECRET}"), 503, "unavailable", True),
    (KelvinRuntimeError(Reason.WORKER_TIMEOUT, "stopped"), 504, "timeout", True),
    (KelvinError(Reason.CONFIGURATION, f"{SECRET} is not a directory"), 503, "unavailable", False),
    (S.kelvin.DataError(f"cannot open {SECRET}"), 503, "unavailable", False),
    (S.kelvin.InvalidOptions("no such option"), 400, "bad_request", False),
    (KelvinError(Reason.NOT_FOUND, "no such part"), 404, "not_found", False),
    (OSError(f"{SECRET}: gone"), 500, "internal_error", False),
    (ZeroDivisionError(), 500, "internal_error", False),
])
def test_an_api_failure_has_its_own_status_and_never_a_path(client, monkeypatch, error, status,
                                                            code, retry):
    def fails(*_args):
        raise error

    monkeypatch.setattr(S, "part_details", fails)
    response = client.get("/api/v1/part/mosfet/X")
    assert response.status_code == status and set(response.json()) == {"error"}
    assert set(response.json()["error"]) == {"code", "message"}
    assert response.json()["error"]["code"] == code and response.json()["error"]["message"]
    assert SECRET not in response.text
    assert ("retry-after" in response.headers) is retry
    monkeypatch.setattr(S, "_part_lookup", fails)
    page = client.get("/part/mosfet/X")
    assert page.status_code == status and page.json()["error"] and SECRET not in page.text


def test_what_no_route_catches_is_json_too(client, monkeypatch, data_dir):
    monkeypatch.setenv("KELVIN_TAS_DATA_DIR", SECRET)
    for path in ("/api/v1/families", "/sitemap.xml"):
        monkeypatch.setattr(S, "_data_version", lambda: S._data_version_compute())
        monkeypatch.setenv("KELVIN_SITEMAP_DIR", str(data_dir))
        (data_dir / "build.json").write_text("{}")
        response = client.get(path)
        assert response.status_code == 503 and response.json()["error"], path
        assert SECRET not in response.text
    assert set(client.get("/api/v1/families").json()["error"]) == {"code", "message"}


def test_the_public_mcp_does_not_name_its_directories(monkeypatch):
    import asyncio
    from mcp.server.fastmcp.exceptions import ToolError
    monkeypatch.setenv("KELVIN_TAS_DATA_DIR", SECRET)
    monkeypatch.setattr(S, "_engine", None)
    S._instrument_calls()

    def message():
        with pytest.raises(ToolError) as caught:
            asyncio.run(S.mcp._tool_manager.call_tool("describe_family", {"family": "mosfet"}))
        assert S.reason_of(caught.value, S.kelvin) is Reason.CONFIGURATION
        return str(caught.value)

    assert SECRET in message()                       # a local server tells its owner
    monkeypatch.setattr(S, "PUBLIC_MODE", True)
    assert SECRET not in message()


def test_bad_numbers_and_bodies_are_refused_before_the_engine(client, monkeypatch):
    def never(*_args):
        raise AssertionError("reached the engine")

    monkeypatch.setattr(S, "_browse", never)
    monkeypatch.setattr(S, "recommend_parts", never)
    monkeypatch.setattr(S, "_xref", never)
    huge = "9" * 30
    good = {"requirements": {}}
    for response in [
        client.get("/api/v1/search/mosfet", params={"offset": huge}),
        client.get("/api/v1/search/mosfet", params={"limit": "9" * 5000}),
        client.get("/api/v1/search/mosfet", params={"limit": "x"}),
        client.get("/api/v1/search/mosfet", params={"filters": "[" * 20_000}),
        client.get("/api/v1/crossref/mosfet/X", params={"max_results": huge}),
        client.post("/api/v1/select/mosfet", content=b'{"requirements": {}, "max_results": 1e999}'),
        client.post("/api/v1/select/mosfet", json={**good, "max_results": 2.5}),
        client.post("/api/v1/select/mosfet", json={**good, "max_results": True}),
        client.post("/api/v1/select/mosfet", json={**good, "options": [1]}),
        client.post("/api/v1/select/mosfet", json={**good, "options": "x"}),
        client.post("/api/v1/select/mosfet", json=[1]),
        client.get("/part/mosfet", params={"page": "x"}),
    ]:
        assert response.status_code == 400, response.text
    assert reason(S.search_parts, "mosfet", offset=10**30) is Reason.INVALID_VALUE


def test_a_null_options_is_no_options(client, monkeypatch):
    seen = []
    monkeypatch.setattr(S, "recommend_parts", lambda *a: seen.append(a) or answered("x"))
    assert client.post("/api/v1/select/mosfet",
                       json={"requirements": {}, "options": None}).status_code == 200
    assert seen == [("mosfet", {}, None, 12, False)]


# --- (4) the artifact token stays with the artifact host ---------------------------------------

@pytest.fixture()
def hosts():
    """Two local web servers (A, the artifact store, and B): (base url, [(path, token seen)])."""
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    servers, out = [], []

    def make():
        seen = []

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                seen.append((self.path, self.headers.get("Authorization")))
                to = self.path.partition("?to=")[2]
                self.send_response(302 if to else 200)
                if to:
                    self.send_header("Location", to)
                self.end_headers()
                if not to:
                    self.wfile.write(b"Reference,MPN\nR1,X\n")

            def log_message(self, *_args):
                pass

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        servers.append(server)
        out.append((f"http://127.0.0.1:{server.server_port}", seen))

    make()
    make()
    yield out
    for server in servers:
        server.shutdown()
        server.server_close()


def fetch(ref):
    import artifacts
    with artifacts.resolved(ref, "KELVIN", "BOM") as path:
        return path.read_bytes()


def test_the_token_goes_to_the_artifact_host_only_and_never_across_a_redirect(hosts, monkeypatch):
    (store, at_store), (other, at_other) = hosts
    monkeypatch.setenv("KELVIN_ARTIFACT_TOKEN", "s3cret")
    monkeypatch.setenv("KELVIN_ARTIFACT_BASE", store + "/files/")
    assert fetch("artifact://a1/board.csv").startswith(b"Reference")
    assert at_store == [("/files/a1/board.csv", "Bearer s3cret")]
    fetch(store + "/files/b.csv")                                # the store by its address: also
    assert at_store[-1][1] == "Bearer s3cret"
    fetch(other + "/b.csv")
    assert at_other == [("/b.csv", None)]
    for target, seen in ((other, at_other), (store, at_store)):
        fetch(f"{store}/go?to={target}/moved.csv")
        assert at_store[-1 if target == other else -2][1] == "Bearer s3cret"
        assert seen[-1] == ("/moved.csv", None)
    monkeypatch.delenv("KELVIN_ARTIFACT_BASE")
    fetch(store + "/c.csv")
    assert at_store[-1] == ("/c.csv", None)                      # no store configured, no token


def test_the_origin_is_scheme_host_and_port():
    from artifacts import _origin
    assert _origin("https://Host/x") == _origin("https://host:443/y")
    assert len({_origin(u) for u in ("https://host", "http://host", "https://host:8443",
                                     "https://host.evil.com", "https://host@evil.com")}) == 5


@pytest.mark.parametrize("ref", [
    "artifact://", "artifact:///a", "artifact://a/", "artifact://a//b", "artifact://.",
    "artifact://..", "artifact://a/../b", "artifact://a/./b", "artifact://a\\..\\b",
    "artifact://%2e%2e/b", "artifact://a?b=1", "artifact://a#b", "artifact://a\tb",
    "artifact://a b", "artifact:a", "artifact://[a", "artifact://a:x/b"])
def test_an_artifact_id_is_plain_names_or_refused(hosts, monkeypatch, ref):
    import artifacts
    (store, at_store), _ = hosts
    monkeypatch.setenv("KELVIN_ARTIFACT_BASE", store)
    with pytest.raises(artifacts.ArtifactError):
        fetch(ref)
    assert reason(S._read_bom, ref) is Reason.BOM_UNREADABLE
    assert at_store == []


def test_the_artifact_base_must_be_a_web_address(monkeypatch, tmp_path):
    (tmp_path / "a.csv").write_text("Reference,MPN\nR1,X\n")
    monkeypatch.setenv("KELVIN_ARTIFACT_BASE", tmp_path.as_uri())
    assert reason(S._read_bom, "artifact://a.csv") is Reason.BOM_UNREADABLE


def test_a_bom_that_is_not_there_has_a_reason(tmp_path):
    assert reason(S._read_bom, str(tmp_path / "none.csv")) is Reason.BOM_UNREADABLE


# --- (5) family index pages come from the part index -------------------------------------------

@pytest.fixture()
def index_of(monkeypatch, data_dir):
    """Write a mosfet part index of n rows for the catalogue in force; its path."""
    import sitemaps
    monkeypatch.setenv("KELVIN_SITEMAP_DIR", str(data_dir))
    monkeypatch.setattr(S, "_part_indexes", {})

    def no_family(*_args, **_kwargs):
        raise AssertionError("a page loaded the family")

    monkeypatch.setattr(S, "_browse", no_family)

    def write(n, version=None):
        path = sitemaps.part_index_path(data_dir, "mosfet")
        writer = sitemaps.PartIndexWriter(path, version or S._data_version())
        for i in range(n):                             # shard order is not alphabetical order
            writer.add({"mpn": f"P{(i * 7919) % n:05}", "manufacturer": "M", "n": i})
        writer.close()
        return path

    return write


@pytest.mark.parametrize("n", [1, 64, 65, 200, 201, 450])
def test_pages_of_the_index_are_the_rows_in_shard_order(index_of, n):
    import sitemaps
    index = sitemaps.PartIndex(index_of(n))
    for offset, limit in [(0, 0), (0, 1), (0, 200), (63, 2), (64, 64), (127, 130), (200, 200),
                          (400, 200), (n - 1, 5), (n, 5), (10**12, 200)]:
        assert [r["n"] for r in index.page(offset, limit)] == list(range(n))[offset:offset + limit]
    with pytest.raises(ValueError):
        index.page(-1, 5)


def test_a_page_inflates_only_its_own_blocks(index_of, monkeypatch):
    import sitemaps
    index = sitemaps.PartIndex(index_of(6400))
    inflated, real = [], index._block
    monkeypatch.setattr(index, "_block", lambda n: inflated.append(n) or real(n))
    assert len(index.page(3000, 200)) == 200
    assert inflated == [46, 47, 48, 49]


def test_family_index_pages(client, index_of):
    index_of(450)
    first, last = client.get("/part/mosfet"), client.get("/part/mosfet?page=3")
    assert first.status_code == 200 and "450 parts, page 1 of 3" in first.text
    assert first.text.count("<li>") == 200 and last.text.count("<li>") == 50
    assert client.get("/part/mosfet?page=4").status_code == 404
    assert client.get("/part/mosfet?page=" + "9" * 40).status_code == 404
    assert client.get("/part/nosuchfamily").status_code == 404


def test_a_missing_stale_or_damaged_index_is_a_503(client, index_of):
    def answer():
        response = client.get("/part/mosfet")
        return response.status_code, response.json()["reason"]

    index_of(450).unlink()
    assert answer() == (503, "missing")
    index_of(450, version="0" * 16)
    assert answer() == (503, "stale")
    path = index_of(450)
    good = path.read_bytes()
    path.write_bytes(good[:-40] + b"\0" * 40)          # the last block
    assert client.get("/part/mosfet").status_code == 200
    broken = client.get("/part/mosfet?page=3")
    assert (broken.status_code, broken.json()["reason"]) == (503, "corrupt")
    assert str(path) not in broken.text


# --- (6) the public unit file carries the memory limits ----------------------------------------

def test_the_unit_file_limits_memory_with_values_the_server_accepts(monkeypatch):
    unit = Path(__file__).parent.parent / "web/scripts/kelvin-mcp-public.service"
    pairs = [line.split("=", 1) for line in unit.read_text().splitlines()
             if "=" in line and not line.startswith("#")]
    settings = {k: v for k, v in pairs if k != "Environment"}
    env = dict(v.split("=", 1) for k, v in pairs if k == "Environment")
    assert settings["MemoryMax"] == "3G" and settings["MemorySwapMax"] == "0"
    for name in ("KELVIN_ENGINE_MAX_FAMILIES", "KELVIN_XREF_MAX_FAMILIES",
                 "KELVIN_XREF_IDLE_SECONDS"):
        monkeypatch.setenv(name, env[name])
    assert (S._engine_max_families(), S._xref_max_families(), S._xref_idle_seconds()) == (1, 1, 120)


# --- (7) no part number leaves in telemetry ----------------------------------------------------

def test_telemetry_carries_no_part_number(client, index_of, monkeypatch, tmp_path):
    import asyncio
    import json
    import queue
    sent = queue.Queue()
    index_of(3)
    monkeypatch.setattr(S, "TELEMETRY_URL", "http://127.0.0.1:9/")
    monkeypatch.setattr(S, "_tel_started", True)                  # no sender: the test reads
    monkeypatch.setattr(S, "_tel_queue", sent)
    monkeypatch.setattr(S, "USAGE_LOG", str(tmp_path / "usage.jsonl"))

    class Records:
        def fetch_record(self, *_args):
            return {}

    monkeypatch.setattr(S, "_eng_handle", lambda: Records())
    writer = S._sitemaps.PartIndexWriter(S._sitemaps.part_index_path(tmp_path / "data", "mosfet"),
                                         S._data_version())
    writer.add({"mpn": "SECRET-1", "manufacturer": "M", "srcOffset": 0, "srcLength": 0})
    writer.close()
    assert client.get("/part/mosfet/SECRET-1").status_code == 200
    assert client.get("/api/v1/part/SECRET-1/SECRET-1").status_code == 400

    def call(name, **arguments):
        with pytest.raises(Exception):
            asyncio.run(S.mcp._tool_manager.call_tool(name, arguments))

    call("SECRET-1" + "x" * 500)
    call("describe_family", family="SECRET-1")
    call("describe_family", family=["SECRET-1"])
    call("search_parts", family="inductors", filters={"SECRET-1": 1})
    events = [sent.get_nowait() for _ in range(sent.qsize())]
    assert "SECRET-1" not in json.dumps(events)
    assert [(e[0], e[1], e[3]) for e in events] == [
        ("mcp_part_page", "mosfet", "/part/mosfet"), ("api_part", None, "/api/v1/part"),
        ("mcp_unknown_tool", None, "/mcp"), ("mcp_describe_family", None, "/mcp"),
        ("mcp_describe_family", None, "/mcp"), ("mcp_search_parts", "magnetic", "/mcp")]
    logged = [json.loads(x)["tool"] for x in (tmp_path / "usage.jsonl").read_text().splitlines()]
    assert logged[0].startswith("SECRET-1") and len(logged[0]) == 64


# --- (8) small items ---------------------------------------------------------------------------

def test_the_worker_s_choices_reach_the_caller_as_a_field(make_worker):
    w, _ = make_worker()
    with pytest.raises(KelvinError) as caught:
        w.call({"do": "refuse", "choices": ["Vishay", "Würth Elektronik"]})
    assert caught.value.reason is Reason.UNKNOWN_MANUFACTURER
    assert caught.value.choices == ("Vishay", "Würth Elektronik")
    with pytest.raises(KelvinError) as caught:
        w.call({"do": "refuse", "choices": None})
    assert caught.value.choices == ()


def test_the_real_worker_names_the_nearest_makers(tmp_path, monkeypatch):
    from review_fakes import XrefWorker, part
    fake = XrefWorker(tmp_path, "mosfet", [part("A1", "Vishay"), part("B1", "Infineon")])
    try:
        monkeypatch.setattr(S, "_xref_source_fingerprint", lambda: "fixed")
        w = S._XrefWorker("test")
        w.proc, w.fingerprint = fake.proc, "fixed"
        with pytest.raises(KelvinError) as caught:
            w.call({"op": "crossref", "family": "mosfet", "mpn": "A1",
                    "manufacturers": ["Infinion"]})
        assert caught.value.reason is Reason.UNKNOWN_MANUFACTURER
        assert "Infineon" in caught.value.choices
    finally:
        fake.proc.kill()
        fake.proc.wait()


@pytest.mark.parametrize("value", [float("nan"), float("inf"), float("-inf"), 10**400])
def test_a_filter_bound_is_a_finite_number(value):
    assert not S._is_number(value)
    assert reason(S.search_parts, "mosfet", {"vds_rated": {"min": value}}) is Reason.INVALID_VALUE


def test_the_facet_digest_says_not_stated_for_an_empty_value(monkeypatch):
    values = [["", 90], ["SMD", 12], [None, 10]] + [[f"v{i}", 1] for i in range(9)]
    monkeypatch.setattr(S, "_browse", lambda *_a: {
        "total": 111, "rowCount": 111, "rows": [{"mpn": "A", "manufacturer": "M"}],
        "facets": {"case_code": {"values": values}}})
    monkeypatch.setattr(S, "_cite", lambda summary, payload: summary)
    text = S.search_parts("mosfet", with_facets=True).content[0].text
    line = next(x for x in text.splitlines() if x.startswith("case_code"))
    assert line == ("case_code: not stated (100), SMD (12), "
                    + ", ".join(f"v{i} (1)" for i in range(6)) + ", +3 more")


def test_the_catalogue_mismatch_names_no_directory(monkeypatch, data_dir, capsys):
    (data_dir / "manifest.json").write_text('{"families": {"mosfet": {"rows": 5}}}')
    said = S._catalogue_drift("mosfet", 7)
    assert "7 parts" in said and "describe 5" in said and str(data_dir) not in said
    assert str(data_dir) in capsys.readouterr().err                   # the operator needs it
    assert S._catalogue_drift("mosfet", 5) is None
