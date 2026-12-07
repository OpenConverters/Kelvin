"""Kelvin MCP server — the parts catalogue as a chat-reachable librarian.

Kelvin is the deterministic component selector over the TAS catalogue. Kirchhoff's
MCP server exposes a design-oriented slice of it (source parts FOR a converter);
this one exposes the catalogue itself, so the questions that do not need a design
to exist first — "what X2 caps do we stock between 100 nF and 470 nF", "what does
this competitor part cross-reference to", "how is Rds(on) distributed across 100 V
silicon" — can be asked directly.

Every answer comes from the same C++ engine the web app and Kirchhoff run:

    catalogue search / lookup / recommend   PyKelvin (native, in-process)
    cross-reference                         xref.mjs (the web app's own
                                            crossref.js over the same WASM build)
    BOM-file cross-reference                bomfile.py reads the file; xref.mjs
                                            identifies every line and ranks it

The split is deliberate. The substitute RANKER is C++ and PyKelvin exposes it, but
turning "this MPN" into a scored candidate list also needs the per-family pre-gate
and the shard-row -> spec projection, and those live in web/src/crossref.js — the
module Qarlos (the standing cross-reference auditor) drives. Re-writing that table
here would make the MCP surface a second copy of it, and a second copy drifts. See
xref.mjs.

Run:
    KELVIN_TAS_DATA_DIR=/path/to/catalogue python3 mcp/server.py   # 127.0.0.1:8402/mcp
"""

from __future__ import annotations

import contextlib
import ctypes
import functools
import hashlib
import json
import math
import os
import re
import stat
import subprocess
import sys
import threading
import time
import unicodedata
import urllib.parse
import uuid
from pathlib import Path

import anyio

_REPO = Path(__file__).resolve().parent.parent
_SEARCHED = (_REPO / "build", _REPO / "build-latest")
_FOUND = [p for d in _SEARCHED for p in list(d.glob("PyKelvin*.so")) + list(d.glob("PyKelvin*.pyd"))]
for _module in _FOUND:
    sys.path.insert(0, str(_module.parent))
    break

try:
    import PyKelvin as kelvin
except ImportError as error:                                       # pragma: no cover
    # A built module the RUNNING interpreter cannot load is the common failure (the
    # build targeted a different python3), and "not built" would send you off
    # rebuilding something that is already there. Say which it is.
    _running = f"{sys.version_info.major}.{sys.version_info.minor}"
    if _FOUND:
        _tags = ", ".join(sorted({p.name for p in _FOUND}))
        raise ImportError(
            f"PyKelvin IS built ({_tags}) but this interpreter cannot load it: "
            f"you are running Python {_running} ({sys.executable}).\n"
            f"Run the server with the interpreter the module was built for, or rebuild:\n"
            f"  cmake -S . -B build -G Ninja -DPython3_EXECUTABLE={sys.executable} "
            f"&& ninja -C build PyKelvin"
        ) from error
    raise ImportError(
        "PyKelvin is not built. Build it with:\n"
        "  cmake -S . -B build -G Ninja && ninja -C build PyKelvin\n"
        f"(looked in {' and '.join(str(d) for d in _SEARCHED)})"
    ) from error

from mcp.server.fastmcp import FastMCP                 # noqa: E402
from mcp.server.fastmcp.exceptions import ToolError    # noqa: E402
from mcp.server.transport_security import (            # noqa: E402
    TransportSecuritySettings,
)
from mcp.types import CallToolResult, TextContent, ToolAnnotations   # noqa: E402

import aliases as _aliases                              # noqa: E402
from errors import (                                    # noqa: E402
    HTTP_STATUS, PAGE_HTTP_STATUS, RETRY_AFTER, KelvinError, KelvinRuntimeError, Reason,
    public_message, reason_of,
)

# --- what each family holds -------------------------------------------------
# Kelvin's own family list comes from the engine (kelvin.family_names()); this is
# only the one-line gloss and the selector's entry keys, which the engine has no
# way to describe. `requires` names the designRequirements keys Requirements.cpp
# reads for that family — the smoke test calls every one of them, so a key that
# stops being accepted fails there rather than misleading a caller here.
FAMILY_NOTES = {
    "mosfet": ("Si / SiC / GaN switches",
               ["ratedDrainSourceVoltage", "ratedContinuousDrainCurrent", "maximumOnResistance",
                "maximumJunctionTemperature"]),
    "diode": ("schottky, fast-recovery, rectifier and zener diodes",
              ["ratedReverseVoltage", "ratedForwardCurrent", "maximumForwardVoltage",
               "maximumReverseRecoveryTime"]),
    "capacitor": ("MLCC, electrolytic and film capacitors",
                  ["capacitance", "ratedVoltage", "minimumRippleCurrent", "maximumEsr"]),
    "resistor": ("chip, power and current-sense resistors",
                 # powerRating: the part's stated power rating must meet it (Requirements.cpp
                 # reads it since ABT #3693; before, it was silently ignored).
                 ["resistance", "tolerance", "powerRating"]),
    "controller": ("PWM / PFC / resonant controller ICs and gate drivers",
                   ["topology (via options)", "inputVoltage (via options)",
                    "switchingFrequency (via options)",
                    "or options.selector 'gateDriver' with: channelConfiguration, isolated, "
                    "minimumIsolationClass, minimumIsolationWithstandVoltageRms, "
                    "minimumIsolationWorkingVoltage, minimumSourceCurrentPeak, "
                    "minimumSinkCurrentPeak, gateDriveRail {high, low}, minimumChannelCount, "
                    "maximumPropagationDelay, outputLevelsKind, outputKind"]),
    "igbt": ("IGBTs", ["ratedCollectorEmitterVoltage", "ratedCollectorCurrent"]),
    "bjt": ("bipolar transistors", ["ratedCollectorEmitterVoltage", "ratedCollectorCurrent"]),
    # The selector requires ratedContinuousVoltage; "ratedVoltage" was listed here and every
    # caller who followed it was refused (live reproduction 2026-12-20).
    "varistor": ("MOV / TVS surge protectors",
                 ["ratedContinuousVoltage", "maximumClampingVoltage", "minimumPeakSurgeCurrent",
                  "maximumCapacitance"]),
    "magnetic": ("inductors, transformers, chokes and ferrite beads",
                 ["magnetizingInductance", "peakCurrent (via options)", "rmsCurrent (via options)"]),
    "analog": ("analog ICs: op-amps, comparators, ADC, DAC, switches, multiplexers, ...",
               ["deviceType", "numberOfChannels", "supplyVoltage", "maximumInputOffsetVoltage",
                "maximumInputBiasCurrent", "minimumGainBandwidthProduct", "minimumSlewRate",
                "minimumCommonModeRejectionRatio", "minimumResolution", "minimumSampleRate",
                "maximumOnResistance", "architecture", "inputStage"]),
    "timing": ("crystals, oscillators and resonators",
               ["frequency", "maximumFrequencyDeviation", "maximumFrequencyTolerance",
                "maximumFrequencyStability", "loadCapacitance", "supplyVoltage",
                "minimumOperatingTemperature", "maximumOperatingTemperature", "maximumLength",
                "maximumWidth", "maximumHeight", "technology", "outputType"]),
    "connector": ("connectors and terminal blocks",
                  ["positions", "family", "minimumCurrentPerContact", "minimumRatedVoltage"]),
}

# Families select() refuses: no requirements emitter, so no selection semantics to
# invent. They are fully browsable. Empty since analog and timing gained selectors (2026-11-15).
BROWSE_ONLY: tuple[str, ...] = ()

# Families the substitute ranker (CrossRef.hpp) has a parameter model for. The rest are refused
# by name, never ranked with another family's model — say so up front instead of at call time.
XREF_FAMILIES = ("magnetic", "capacitor", "resistor", "mosfet", "timing", "connector", "diode",
                 "igbt", "varistor", "analog", "bjt")

# A public server must not be a bulk-export endpoint: the catalogue is searched with filters, not
# paged end to end. A caller who needs more narrows the filters (facet counts say how).
PUBLIC_MAX_WINDOW = 1000

UNITS_NOTE = (
    "All values are SI base units (F, H, V, A, Ω, Hz, s, C, m) except where the field name says "
    "otherwise: temp_min_c / temp_max_c are °C, tolerance is a fraction (0.01 = 1 %), positions "
    "is a count."
)

# --- MCP Apps wire constants (from @modelcontextprotocol/ext-apps 1.7.5) -----
# Every tool here that returns a ranked candidate list serves the SAME widget:
# search results, selector candidates and cross-reference substitutes are the
# same shape and the same human decision — pick one. (ABT #663 asks
# websharedcomponents for one such picker across Kirchhoff / OpenMagnetics /
# Hertz; this one is built to be replaced by it, not to compete with it.)
UI_RESOURCE_MIME = "text/html;profile=mcp-app"
UI_PICKER_URI = "ui://kelvin/picker.html"
# crossref_bom's result is a whole BOM, not a list to pick ONE from, so it gets a table of its
# own. The widget source is the same file Faraday ships for crossref_board (both answer in the
# contract's `bom` mode; it reads either producer's extras) — copied, not imported, so each
# server's widgets build from its own repo.
UI_CROSSREF_URI = "ui://kelvin/crossref-table.html"
UI_BUNDLES = {UI_PICKER_URI: Path(__file__).parent / "dist" / "picker.html",
              UI_CROSSREF_URI: Path(__file__).parent / "dist" / "crossref-table.html"}


def _ui_meta(uri: str) -> dict:
    """registerAppTool() emits BOTH the flat key and the nested object, so hosts
    reading either form find it. Mirror that exactly."""
    return {"ui/resourceUri": uri, "ui": {"resourceUri": uri}}


UI_PICKER_META = _ui_meta(UI_PICKER_URI)
UI_CROSSREF_META = _ui_meta(UI_CROSSREF_URI)


def assert_widgets_resolve() -> None:
    """Every ui:// this server advertises must have a bundle behind it.

    A tool that advertises a widget the host cannot fetch renders as a broken
    panel, and nothing server-side complains: OpenMagnetics ships a curves URI
    with no bundle and no build tooling, so eight tools advertise a UI that has
    never existed and nobody noticed (ABT #651). Refuse to start instead.
    """
    missing = [f"{uri} -> {path}" for uri, path in UI_BUNDLES.items() if not path.exists()]
    if missing:
        raise FileNotFoundError(
            "widget bundle(s) missing, so these tools would advertise a UI the host cannot "
            "fetch: " + "; ".join(missing) + " -- build them: cd mcp && npm install && npm run build")


# --- transport --------------------------------------------------------------
# The SDK's DNS-rebinding protection rejects an unrecognised Host with a bare
# "421 Invalid Host header", which remote hosts usually surface as a misleading
# sign-in failure. Behind a tunnel the Host is the PUBLIC name — name it here.
# Hertz uses 8400 and Kirchhoff 8401, so Kelvin takes 8402 and all three can run
# at once as separate connectors.
PORT = int(os.environ.get("KELVIN_MCP_PORT", "8402"))
_public_host = os.environ.get("KELVIN_PUBLIC_HOST", "").strip()
if "://" in _public_host:                       # a pasted URL is fine; a Host has no scheme/path
    _public_host = _public_host.split("://", 1)[1]
_public_host = _public_host.split("/", 1)[0].strip()
if os.environ.get("KELVIN_ALLOW_ANY_HOST") == "1":
    _security = TransportSecuritySettings(enable_dns_rebinding_protection=False)
else:
    _allowed = [f"127.0.0.1:{PORT}", f"localhost:{PORT}", "127.0.0.1", "localhost"]
    if _public_host:
        _allowed += [_public_host, f"{_public_host}:443"]
    # allowed_origins is matched EXACTLY (or with a trailing ":*" port wildcard) — a bare "*" is
    # a literal that never matches, so it reads as "allow everything" while 403-ing every
    # browser-resident host. Name the origins that actually call.
    _origins = ["https://claude.ai", "https://www.claude.ai",
                "http://localhost:*", "http://127.0.0.1:*"]
    if _public_host:
        _origins.append(f"https://{_public_host}")
    _origins += [o.strip() for o in
                 os.environ.get("KELVIN_ALLOWED_ORIGINS", "").split(",") if o.strip()]
    _security = TransportSecuritySettings(allowed_hosts=_allowed, allowed_origins=_origins)

# KELVIN_PUBLIC_MODE=1 is the deployment where anyone can reach the server (no auth, by
# decision: the catalogue is already public on kelvin.openconverters.com). It serves the
# read-only catalogue tools only. The BOM tools read a file the CALLER names, so they stay off
# unless an artifact endpoint is configured (KELVIN_ARTIFACT_BASE) — and even then only an
# artifact:// reference is accepted, never a path on this machine or an arbitrary URL.
PUBLIC_MODE = os.environ.get("KELVIN_PUBLIC_MODE") == "1"
BOM_TOOLS = ("crossref_bom", "crossref_bom_line", "crossref_bom_lines", "job_status", "job_result")

_READ_NOTES = ToolAnnotations(readOnlyHint=True, destructiveHint=False, idempotentHint=True,
                              openWorldHint=False)
# A BOM run stores its result under KELVIN_WORK_DIR for the *_line tools, so it is not
# read-only — but it only adds, never overwrites or deletes.
_BOM_NOTES = ToolAnnotations(readOnlyHint=False, destructiveHint=False, idempotentHint=True,
                             openWorldHint=False)

INSTRUCTIONS = (
    "Kelvin is a deterministic parts librarian over the TAS component catalogue (no LLM inside). "
    "Which tool: a replacement / second source / substitute for a part number -> "
    "cross_reference (the family may be left out for an exact part number); one part's specs and "
    "datasheet -> part_details; 'what parts exist with ...' -> search_parts; a ranked shortlist "
    "against a full requirement -> recommend_parts; how a spec is spread -> spec_distribution. "
    "describe_family gives a family's exact names: search_parts and spec_distribution use the "
    "shard's snake_case fields (mosfet vds_rated), recommend_parts the camelCase designRequirements "
    "keys (ratedDrainSourceVoltage). An unknown field is an error that names the closest fields, "
    "never ignored; an exact alias is applied and reported. Values are SI base units. A part whose "
    "record does not state a field is excluded by a filter on it — absence is never reported as 0."
)

mcp = FastMCP("Kelvin", instructions=INSTRUCTIONS, website_url="https://kelvin.openconverters.com",
              host="127.0.0.1", port=PORT, transport_security=_security,
              stateless_http=PUBLIC_MODE)


# --- usage log + health -------------------------------------------------------
# What the operator needs to know to improve the catalogue, and nothing that identifies a person:
# tool, family, outcome, empty-or-not and duration. No IP, no header, no argument values — a
# search's filters can name a project's parts, so they stay out. One JSON line per call to
# KELVIN_USAGE_LOG (unset = no logging).
USAGE_LOG = os.environ.get("KELVIN_USAGE_LOG", "").strip()
_usage_lock = threading.Lock()


# --- product telemetry (the same two sinks the web app uses) ------------------------------------
# kelvin.openconverters.com reports to the local oc-telemetry receiver (Postgres) and to the shared
# Umami instance. MCP traffic is product usage too, so it goes to the same two places, as events
# named mcp_<tool>. Fire-and-forget on one daemon thread with a bounded queue: telemetry must
# never slow or break a tool call, so a full queue drops the event. Env, all optional:
#   KELVIN_TELEMETRY_URL   e.g. http://127.0.0.1:8787/telemetry
#   KELVIN_UMAMI_URL       e.g. http://127.0.0.1:3000/stats/api/send
#   KELVIN_UMAMI_WEBSITE_ID  the kelvin.openconverters.com website id
# Only tool, family, outcome and duration travel — never filters, part numbers or any IP. What a
# caller typed as a tool or a family is sent only when it is one.
import queue            # noqa: E402
import urllib.request   # noqa: E402

TELEMETRY_URL = os.environ.get("KELVIN_TELEMETRY_URL", "").strip()
UMAMI_URL = os.environ.get("KELVIN_UMAMI_URL", "").strip()
UMAMI_WEBSITE_ID = os.environ.get("KELVIN_UMAMI_WEBSITE_ID", "").strip()
_SERVER_VERSION = "0.1.0"
_tel_queue: "queue.Queue[tuple[str, str | None, dict, str]]" = queue.Queue(maxsize=1000)
_tel_started = False
_tel_start_lock = threading.Lock()   # tools run in threads: start the sender exactly once
_UMAMI_UA = "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0 Safari/537.36 KelvinMCP"


def _tel_post(url: str, body: dict, headers: dict) -> None:
    request = urllib.request.Request(url, json.dumps(body).encode(),
                                     {"Content-Type": "application/json", **headers})
    with urllib.request.urlopen(request, timeout=3) as response:
        response.read()


def _tel_worker() -> None:
    while True:
        event, target, props, path = _tel_queue.get()
        try:
            if TELEMETRY_URL:
                _tel_post(TELEMETRY_URL, {"site": "kelvin", "session_id": "mcp", "event_type": event,
                                          "target": target, "props": props,
                                          "environment": "production",
                                          "app_version": _SERVER_VERSION}, {})
            if UMAMI_URL and UMAMI_WEBSITE_ID:
                _tel_post(UMAMI_URL, {"type": "event", "payload": {
                    "website": UMAMI_WEBSITE_ID, "hostname": "kelvin.openconverters.com",
                    "url": path, "name": event, "language": "en-US",
                    "data": {**props, **({"target": target} if target else {})}}},
                    {"User-Agent": _UMAMI_UA})
        except Exception as error:                      # noqa: BLE001 — never propagate
            print(f"kelvin: telemetry send failed: {type(error).__name__}: {error}", file=sys.stderr)


def _known_family(name) -> str | None:
    """The family `name` means, or None: a caller may have put a part number there."""
    try:
        return _family_noted(name, [])
    except (KelvinError, AttributeError):               # unknown, or not even a string
        return None


def _telemetry(event: str, family, props: dict, path: str) -> None:
    global _tel_started
    if not (TELEMETRY_URL or (UMAMI_URL and UMAMI_WEBSITE_ID)):
        return
    target = _known_family(family)
    with _tel_start_lock:
        if not _tel_started:
            _tel_started = True
            threading.Thread(target=_tel_worker, name="kelvin-telemetry", daemon=True).start()
    try:
        _tel_queue.put_nowait((event, target, props, path))
    except queue.Full:
        pass


def _usage_record(name: str, arguments: dict | None, ok: bool, result, seconds: float,
                  reason: Reason | None = None) -> None:
    family = (arguments or {}).get("family") if isinstance(arguments, dict) else None
    payload = getattr(result, "structuredContent", None) if result is not None else None
    empty = None
    if ok and isinstance(payload, dict):
        if "candidates" in payload:
            empty = not payload["candidates"]
    # `reason` is the failure's fixed code (errors.Reason), set where the error was raised; null
    # on success. Never the message: a message can carry the caller's part numbers.
    line = {"t": int(time.time()), "tool": str(name)[:64],      # an unknown tool's name is a caller's
            "family": family if isinstance(family, str) and len(family) < 24 else None,
            "ok": ok, "empty": empty, "ms": int(seconds * 1000),
            "reason": None if ok else (reason or Reason.UNCLASSIFIED).value}
    known = mcp._tool_manager.get_tool(name) is not None
    _telemetry(f"mcp_{name}" if known else "mcp_unknown_tool", family,
               {"channel": "mcp", "ok": ok, "empty": empty, "ms": line["ms"],
                **({"reason": line["reason"]} if not ok else {})}, "/mcp")
    if USAGE_LOG:
        with _usage_lock, open(USAGE_LOG, "a", encoding="utf-8") as handle:
            handle.write(json.dumps(line) + "\n")


# One call each tool accepts, quoted when a call arrives without a required argument.
TOOL_EXAMPLES = {
    "list_families": "list_families()",
    "describe_family": 'describe_family(family="mosfet")',
    "search_parts": ('search_parts(family="mosfet", filters={"vds_rated": {"min": 100}, '
                     '"id_continuous": {"min": 20}}, sort={"field": "rds_on", "dir": "asc"})'),
    "part_details": 'part_details(mpn="IRF540N")  (family optional for an exact part number)',
    "recommend_parts": ('recommend_parts(family="mosfet", requirements={"ratedDrainSourceVoltage": '
                        '100, "ratedContinuousDrainCurrent": 20, "maximumOnResistance": 0.01})'),
    "spec_distribution": ('spec_distribution(family="mosfet", field="rds_on", '
                          'filters={"vds_rated": {"min": 100}})'),
    "cross_reference": 'cross_reference(mpn="IRF540N")  (family optional for an exact part number)',
    "crossref_bom": 'crossref_bom(bom="artifact://<id>", target_manufacturers=["Würth Elektronik"])',
    "crossref_bom_line": 'crossref_bom_line(crossref="<12-hex handle>", ref="C12")',
    "crossref_bom_lines": 'crossref_bom_lines(crossref="<12-hex handle>", status="no_substitute")',
    "job_status": 'job_status(job="<12-hex job id>")',
    "job_result": 'job_result(job="<12-hex job id>")',
}


def _explain_arguments(name: str, error) -> str:
    """A pydantic argument-validation failure, as what to send instead. Reads pydantic's own
    error records (their `type` codes and `loc`), never its message."""
    missing, wrong = [], []
    for e in error.errors():
        where = ".".join(str(p) for p in e.get("loc") or ()) or "(arguments)"
        if e.get("type") == "missing":
            missing.append(where)
        else:
            wrong.append(f"{where} (got {e.get('input')!r}, {e.get('msg')})")
    parts = []
    if missing:
        parts.append(f"{name} needs {', '.join(missing)}")
    if wrong:
        parts.append("wrong type: " + "; ".join(wrong))
    example = TOOL_EXAMPLES.get(name)
    return (f"Error executing tool {name}: " + "; ".join(parts) + "."
            + (f" Example: {example}." if example else "")
            + (" Values are SI base units." if name in ("search_parts", "recommend_parts",
                                                         "spec_distribution") else ""))


def _instrument_calls() -> None:
    """Wrap the tool manager's dispatch, once: every failed call carries its Reason, a call with
    a missing or mistyped argument is answered with what to send instead, and — when a usage log
    or telemetry is configured — every call leaves one usage line."""
    manager = mcp._tool_manager
    if getattr(manager, "_kelvin_instrumented", False):
        return
    if USAGE_LOG:
        Path(USAGE_LOG).parent.mkdir(parents=True, exist_ok=True)
    original = manager.call_tool

    async def instrumented(name, arguments, *args, **kwargs):
        started = time.monotonic()
        recording = bool(USAGE_LOG or TELEMETRY_URL or UMAMI_URL)
        try:
            if manager.get_tool(name) is None:
                raise KelvinError(Reason.UNKNOWN_TOOL,
                                  f"Unknown tool: {name!r}. Kelvin's tools: "
                                  + ", ".join(t.name for t in manager.list_tools()))
            result = await original(name, arguments, *args, **kwargs)
        except Exception as error:
            reason = reason_of(error, kelvin)
            if recording:
                _usage_record(name, arguments, False, None, time.monotonic() - started, reason)
            cause = error.__cause__
            from pydantic import ValidationError
            if isinstance(cause, ValidationError):
                raise ToolError(_explain_arguments(name, cause)) from cause
            if isinstance(error, KelvinError) and error.reason is Reason.UNKNOWN_TOOL:
                raise ToolError(str(error)) from error
            if PUBLIC_MODE and HTTP_STATUS[reason] >= 500:
                # The operator reads the whole error in the log; an outside caller must not be
                # shown this server's paths.
                log_fault(error, reason)
                raise ToolError(f"Error executing tool {name}: "
                                f"{public_message(cause or error, reason)}") from error
            raise
        if recording:
            _usage_record(name, arguments, True, result, time.monotonic() - started)
        return result

    manager.call_tool = instrumented
    manager._kelvin_instrumented = True


from starlette.responses import JSONResponse   # noqa: E402


def log_fault(error: BaseException, reason: Reason) -> None:
    """A failure of the server, not of the request: said in full on stderr, because the caller
    gets errors.public_message."""
    if HTTP_STATUS[reason] >= 500:
        print(f"kelvin: {reason.value}: {type(error).__name__}: {error}", file=sys.stderr)


def page_error(error: Exception) -> JSONResponse:
    """The answer of a page route for any exception; api.failure is the API's."""
    reason = reason_of(error, kelvin)
    log_fault(error, reason)
    body = {"error": public_message(error, reason)}
    if isinstance(error, _sitemaps.PartIndexError):
        body["reason"] = error.problem.value
    retry = RETRY_AFTER.get(reason)
    return JSONResponse(body, status_code=PAGE_HTTP_STATUS[reason],
                        headers={"Retry-After": str(retry)} if retry else None)


async def _uncaught(request, error: Exception) -> JSONResponse:
    """What no route caught. JSON like every other error, never starlette's plain-text 500."""
    if request.url.path.startswith("/api/"):
        return _api.failure(sys.modules[__name__], error)
    return page_error(error)


# --- how many calls of each kind run at once --------------------------------------------------
# Every tool and page used to share anyio's 40 threads, so 40 callers waiting for the
# cross-reference worker left none for a search or a part page, while /health stayed green
# (ABT #3931). Each kind now has places of its own and its calls take threads of their own.

class Pool:
    """The calls of one kind: at most `limit` at once, one more is refused at once with NOT_READY.

    `stall_seconds` is longer than any one of them may take (its queue and reply deadlines
    together), so a full pool in which nothing has ended for that long is stuck, not busy."""

    def __init__(self, kind: str, limit: int, stall_seconds: float):
        self.kind, self.limit, self.stall_seconds = kind, limit, stall_seconds
        self.running = 0
        self._changed = time.monotonic()      # a call ended, or the last free place was taken
        self._lock = threading.Lock()

    async def run(self, fn, *args):
        """fn(*args) in a thread of its own, off the event loop."""
        with self._lock:
            if self.running >= self.limit:
                raise KelvinError(Reason.NOT_READY,
                                  f"the server is already running {self.limit} {self.kind} calls, "
                                  f"its limit; retry in a few seconds.")
            self.running += 1
            if self.running == self.limit:
                self._changed = time.monotonic()
        try:
            return await anyio.to_thread.run_sync(fn, *args, limiter=anyio.CapacityLimiter(1))
        finally:
            with self._lock:
                self.running -= 1
                self._changed = time.monotonic()

    def stalled(self) -> bool:
        with self._lock:
            return (self.running >= self.limit
                    and time.monotonic() - self._changed > self.stall_seconds)


POOL_XREF = Pool("cross-reference", 16, 300.0)
POOL_ENGINE = Pool("catalogue search", 16, 300.0)
POOL_BOM = Pool("BOM", 4, 1800.0)             # waits up to 600 s for the worker, then up to 600 s
POOL_LIGHT = Pool("page", 16, 120.0)          # part pages, stored results: no shard, no worker
POOLS = (POOL_XREF, POOL_ENGINE, POOL_BOM, POOL_LIGHT)


@mcp.custom_route("/health", methods=["GET"])
async def health(_request):
    """Liveness for the restart check: the engine module is loaded, the catalogue is there, and no
    kind of call is stuck (its pool full, with nothing ending for longer than a call may take).

    Deliberately cheap — it must answer in milliseconds even while a search is running, and it
    reports no paths, versions or counts.
    """
    stalled = [pool.kind for pool in POOLS if pool.stalled()]
    if stalled:
        return JSONResponse({"ok": False, "stalled": stalled}, status_code=503)
    try:
        ok = bool(kelvin.family_names()) and Path(_data_dir()).is_dir()
    except Exception:                                   # noqa: BLE001 — any failure is "unhealthy"
        ok = False
    return JSONResponse({"ok": ok}, status_code=200 if ok else 503)


# --- per-part pages ---------------------------------------------------------
# https://<host>/part/<family>/<mpn> — one part as a plain HTML page with schema.org JSON-LD, and
# the same as JSON at <mpn>.json. The web app is a client-rendered SPA, which a crawler or an AI
# fetcher cannot read; this is the citable, indexable form of a part. Public mode only (the page
# is a lookup of the open catalogue, like the tools).

import html as _html                              # noqa: E402
from urllib.parse import quote as _quote          # noqa: E402
from starlette.responses import HTMLResponse      # noqa: E402

import sitemaps as _sitemaps                      # noqa: E402


def _part_lookup(family: str, mpn: str, manufacturer: str | None):
    """(key, row, record, other_rows) for an EXACT MPN; row None when absent.

    Read from the part index sitemaps.py writes beside the sitemaps (mmapped, one block inflated)
    and the one NDJSON record by byte range — never from the family's shard. A crawler fetches
    ~100k part pages a day; served from the shards, that kept every family resident (2.8 GB) and
    the service died under its memory cap. A missing or stale index is an error (503), never a
    quiet fall back to loading the family.
    """
    key = _family(family)
    rows = _part_index(key).lookup(mpn)
    if manufacturer:
        rows = [r for r in rows if (r.get("manufacturer") or "").lower() == manufacturer.lower()]
    if not rows:
        return key, None, None, []
    row = rows[0]
    record = _eng_handle().fetch_record(key, row["srcOffset"], row["srcLength"])
    return key, row, record, rows[1:]


_part_indexes: dict[str, tuple[tuple, "_sitemaps.PartIndex"]] = {}
_part_indexes_lock = threading.Lock()


def _part_index(key: str):
    """The family's part index, opened once and reopened when a deploy replaces the file."""
    path = _sitemaps.part_index_path(_sitemaps.default_dir(), key)
    try:
        st = path.stat()
    except FileNotFoundError:
        raise _sitemaps.PartIndexError(_sitemaps.PartIndexProblem.MISSING,
                                       f"no part index for {key}; run mcp/sitemaps.py") from None
    signature = (str(path), st.st_ino, st.st_size, st.st_mtime_ns)
    with _part_indexes_lock:
        cached = _part_indexes.get(key)
        if cached and cached[0] == signature:
            return cached[1]
        index = _sitemaps.PartIndex(path)
        if index.data_version != _data_version():
            index.close()
            raise _sitemaps.PartIndexError(
                _sitemaps.PartIndexProblem.STALE,
                f"the {key} part index was built from another catalogue; rebuild the sitemaps")
        _part_indexes[key] = (signature, index)
        return index


# Substitutes are not listed on the part page: a cross-reference loads the whole family into the
# worker, and crawlers fetching part pages kept every family resident in it (ABT #1915's inline
# table retired 2026-12-09). The page links to the cross-reference API instead, which robots.txt
# keeps crawlers out of.
def _substitutes_html(key: str, row: dict, base: str) -> str:
    esc = _html.escape
    api = (f"{base}/api/v1/crossref/{_quote(key)}/{_quote(row['mpn'], safe='')}"
           f"?manufacturer={_quote(row.get('manufacturer') or '', safe='')}")
    link = f'<a href="{esc(api)}" rel="nofollow">full cross-reference as JSON</a>'
    return f"<h2>Substitutes</h2><p>Computed on request: {link}.</p>"


def _part_page(key: str, row: dict, record, others: list, base: str) -> str:
    numeric = kelvin.family_fields(key)["numeric"]
    strings = kelvin.family_fields(key)["string"]
    esc = _html.escape
    rows_html = "".join(
        f"<tr><th>{esc(n)}</th><td>{esc(f'{row[n]:.6g}')} <small>({esc(_eng(row[n]))})</small></td></tr>"
        for n in numeric if row.get(n) is not None)
    rows_html += "".join(
        f"<tr><th>{esc(n)}</th><td>{esc(str(row[n]))}</td></tr>"
        for n in strings if row.get(n))
    info = (record or {}).get("manufacturerInfo") or {}
    datasheet = _retagged(info.get("datasheetUrl") or "")
    title = f"{row['mpn']} — {row.get('manufacturer') or 'unknown manufacturer'} ({key})"
    ld = {"@context": "https://schema.org", "@type": "Product", "mpn": row["mpn"],
          "name": title, "category": f"Electronic components / {key}",
          "brand": {"@type": "Brand", "name": row.get("manufacturer") or ""},
          **({"url": datasheet} if datasheet.startswith("https://") else {})}
    also = "".join(
        f'<li><a href="{base}/part/{_quote(key)}/{_quote(o["mpn"], safe="")}'
        f'?manufacturer={_quote(o.get("manufacturer") or "", safe="")}">'
        f'{esc(o["mpn"])} — {esc(o.get("manufacturer") or "")}</a></li>' for o in others)
    return (
        "<!doctype html><html lang=en><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        f"<title>{esc(title)} — Kelvin</title>"
        f"<link rel=alternate type='application/json' href='{base}/api/v1/part/{_quote(key)}/"
        f"{_quote(row['mpn'], safe='')}?manufacturer={_quote(row.get('manufacturer') or '', safe='')}'>"
        f"<meta name=description content='{esc(title)}: specifications from the Kelvin open "
        f"power-electronics component catalogue.'>"
        f'<script type="application/ld+json">{json.dumps(ld).replace("</", "<\\/")}</script>'
        + _page_css("46rem") + "</head><body>"
        f"<h1>{esc(row['mpn'])}</h1><p>{esc(row.get('manufacturer') or '')} · {esc(key)}"
        f"{' · case ' + esc(str(row['caseCode'])) if row.get('caseCode') else ''}</p>"
        f"<table>{rows_html}</table>"
        + (f'<p><a href="{esc(datasheet)}" rel="nofollow">Datasheet</a></p>' if datasheet else "")
        + f'<p><a href="{esc(_report_url(key, row["mpn"], row.get("manufacturer")))}" '
          f'rel="nofollow">Report a problem with this part</a> (opens a public GitHub issue) · '
          f'<a href="{base}/quality">data quality</a></p>'
        + _substitutes_html(key, row, base)
        + (f"<p>Same MPN from other manufacturers:</p><ul>{also}</ul>" if also else "")
        + "<p>Values are SI base units; a spec not listed is not stated in the part's record "
          "(it is not zero). Machine access: MCP at <a href=\"/mcp\">/mcp</a>, "
          "<a href=\"/llms.txt\">/llms.txt</a>. Open catalogue — "
          f'<a href="{base}/">Kelvin</a>.</p></body></html>')


@mcp.custom_route("/part/{family}/{mpn:path}", methods=["GET"])
async def part_page(request):
    mpn = request.path_params["mpn"]
    as_json = mpn.endswith(".json")
    if as_json:
        mpn = mpn[:-5]
    manufacturer = request.query_params.get("manufacturer")
    try:
        key, row, record, others = await POOL_LIGHT.run(
            _part_lookup, request.path_params["family"], mpn, manufacturer)
    except Exception as error:                        # noqa: BLE001 — every failure is answered
        return page_error(error)
    if row is None:
        return JSONResponse({"error": f"no {key} with MPN {mpn!r}"}, status_code=404)
    base = "https://" + (_public_host or "kelvin.openconverters.com")
    _telemetry("mcp_part_page", key, {"channel": "web-part-page", "json": as_json}, f"/part/{key}")
    if as_json:
        return JSONResponse(_retagged({"family": key, "part": _row_candidate(row),
                                       "record": record,
                                       "sameMpnOtherManufacturers": [o.get("manufacturer")
                                                                     for o in others]}))
    return HTMLResponse(_part_page(key, row, record, others, base))


# --- sitemaps and family index pages (ABT #1915) -----------------------------------------------
# sitemap.xml and its children are built by sitemaps.py on each data deploy and served from
# KELVIN_SITEMAP_DIR. A directory built from another catalogue is refused rather than served: a
# sitemap that lists parts the deployed data no longer holds sends crawlers to 404s.
from starlette.responses import Response          # noqa: E402

INDEX_PAGE_SIZE = 200


@mcp.custom_route("/sitemap.xml", methods=["GET"])
async def sitemap_index(request):
    return await _sitemap_file("sitemap.xml")


@mcp.custom_route("/sitemap-{name}.xml", methods=["GET"])
async def sitemap_part(request):
    return await _sitemap_file(f"sitemap-{request.path_params['name']}.xml")


async def _sitemap_file(name: str):
    directory = _sitemaps.default_dir()
    try:
        built = json.loads((directory / "build.json").read_text())
    except (OSError, ValueError):
        return JSONResponse({"error": "sitemaps not built; run mcp/sitemaps.py"}, status_code=503)
    if built.get("dataVersion") != _data_version():
        return JSONResponse({"error": "sitemaps were built from a different catalogue; rebuild"},
                            status_code=503)
    path = directory / name
    if path.parent != directory or not path.is_file():           # no path tricks, no guessing
        return JSONResponse({"error": "no such sitemap"}, status_code=404)
    return Response(path.read_bytes(), media_type="application/xml",
                    headers={"Cache-Control": "public, max-age=3600"})


def _index_page(key: str, page_no: int, rows: list, total: int, base: str) -> str:
    esc = _html.escape
    items = "".join(
        f'<li><a href="{base}/part/{_quote(key)}/{_quote(r["mpn"], safe="")}'
        f'?manufacturer={_quote(r.get("manufacturer") or "", safe="")}">{esc(r["mpn"])}</a>'
        f' — {esc(r.get("manufacturer") or "")}</li>' for r in rows)
    last = max(1, -(-total // INDEX_PAGE_SIZE))
    nav = " ".join(
        f'<a href="{base}/part/{_quote(key)}?page={n}">{label}</a>'
        for n, label in ((page_no - 1, "previous"), (page_no + 1, "next"))
        if 1 <= n <= last)
    return ("<!doctype html><html lang=en><head><meta charset=utf-8>"
            "<meta name=viewport content='width=device-width,initial-scale=1'>"
            f"<title>{esc(key)} parts, page {page_no} of {last} — Kelvin</title>"
            f"<link rel=canonical href='{base}/part/{_quote(key)}?page={page_no}'>"
            + _page_css("46rem") + "</head><body>"
            f"<h1>{esc(key)}</h1><p>{total:,} parts, page {page_no} of {last}. {nav}</p>"
            f"<ul>{items}</ul><p>{nav}</p>"
            f'<p><a href="{base}/">Kelvin</a> — open power-electronics component catalogue.</p>'
            "</body></html>")


def _index_rows(family: str, page_no: int) -> tuple[str, list[dict], int]:
    """(family, the page's rows, the family's part count), from the part index like the part
    pages: a crawler walking these pages must not make the server load every family."""
    key = _family(family)
    index = _part_index(key)
    return key, index.page((page_no - 1) * INDEX_PAGE_SIZE, INDEX_PAGE_SIZE), index.count


@mcp.custom_route("/part/{family}", methods=["GET"])
async def family_index(request):
    try:
        page_no = max(1, int(request.query_params.get("page", "1")))
    except ValueError:
        return JSONResponse({"error": "page must be an integer"}, status_code=400)
    try:
        key, rows, total = await POOL_LIGHT.run(_index_rows, request.path_params["family"],
                                                page_no)
    except Exception as error:                        # noqa: BLE001 — every failure is answered
        return page_error(error)
    if not rows:
        return JSONResponse({"error": f"{key} has no page {page_no}"}, status_code=404)
    base = "https://" + (_public_host or "kelvin.openconverters.com")
    return HTMLResponse(_index_page(key, page_no, rows, total, base))


# --- data quality (ABT #1924) -----------------------------------------------------------------
# /quality is the catalogue's own measured quality, republished from the metrics run
# (web/scripts/build-quality.py -> quality.json, shipped with each data deploy). Nothing here is
# computed or rounded up: a number the metrics run did not produce does not appear.
QUALITY_FILE = Path(os.environ.get("KELVIN_QUALITY_FILE", "").strip()
                    or Path.home() / ".kelvin/quality.json")
_QUALITY_COLUMNS = (("existence", "Part exists"), ("traced", "Fields traced to a source"),
                    ("fields", "Core fields present"), ("curves", "Datasheet curves present"),
                    ("url", "Source URL alive"), ("valid", "Schema-valid, physics-plausible"))


def _quality_doc() -> dict | None:
    try:
        return json.loads(QUALITY_FILE.read_text())
    except (OSError, ValueError):
        return None


def _pct(v) -> str:
    return "n/a" if v is None else f"{v * 100:.1f} %"


def _quality_page(doc: dict, base: str) -> str:
    esc = _html.escape
    head = "".join(f"<th>{esc(label)}</th>" for _, label in _QUALITY_COLUMNS)
    body = "".join(
        f"<tr><th>{esc(fam)}</th><td>{f['live']:,}</td><td>{f['quarantined']:,}</td>"
        f"<td><b>{_pct(f['quality'])}</b></td><td>{_pct(f['coverage'])}</td>"
        + "".join(f"<td>{_pct(f['checks'].get(k))}</td>" for k, _ in _QUALITY_COLUMNS) + "</tr>"
        for fam, f in doc["families"].items())
    whole = doc["wholeDatabase"]
    return (
        "<!doctype html><html lang=en><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>Data quality — Kelvin</title>"
        "<meta name=description content='How good the Kelvin component catalogue measurably is, "
        "per family, from the latest quality run.'>"
        + _page_css("64rem") + "</head><body>"
        f"<h1>Data quality</h1><p>Measured {esc(doc['date'])}. Whole TAS database: quality "
        f"<b>{_pct(whole['quality'])}</b>, coverage <b>{_pct(whole['coverage'])}</b>. "
        "These are the numbers the quality run produced, unrounded by hand and not curated.</p>"
        "<table class=num><tr><th>Family</th><th>Live parts</th><th>Quarantined</th><th>Quality</th>"
        f"<th>Coverage</th>{head}</tr>{body}</table>"
        "<h2>What the numbers mean</h2><ul>"
        "<li><b>Quality</b> is a weighted checklist per part (the existence of the part, fields "
        "traced to the source they were read from, core fields present, datasheet curves present, "
        "a live source URL, schema validity and physics plausibility). It is a completeness and "
        "evidence score, <b>not an accuracy rate</b>: a part can score low because its record is "
        "sparse and still be correct.</li>"
        "<li><b>Quarantined</b> rows are held out of the live catalogue pending review and count "
        "as zero in the family's quality.</li>"
        "<li><b>Coverage</b> is live parts divided by the estimated number of in-scope parts in "
        "the datasheet archive the catalogue is measured against.</li>"
        "<li>&ldquo;Fields traced to a source&rdquo; is the honest provenance number: how much of "
        "each record is covered by a source it was actually read from, rather than a URL it "
        "merely cites.</li></ul>"
        "<h2>Controls</h2><ul>"
        "<li>A fabricated-parts check runs before every shard build and every data deploy; a "
        "failure blocks the build.</li>"
        "<li>The Blade Runner physics validator flags impossible and suspicious values; flagged "
        "parts lose quality and show as findings.</li>"
        "<li>Every part page links to a public issue form for reporting a wrong value; reports "
        "are mirrored into the fix loop.</li></ul>"
        f'<p>JSON: <a href="{base}/api/v1/quality">/api/v1/quality</a> · '
        f'<a href="{base}/">Kelvin</a></p></body></html>')


@mcp.custom_route("/quality", methods=["GET"])
async def quality_page(_request):
    doc = _quality_doc()
    if doc is None:
        return JSONResponse({"error": "no quality report published yet"}, status_code=503)
    return HTMLResponse(_quality_page(doc, "https://" + (_public_host or "kelvin.openconverters.com")))


# --- helpers ----------------------------------------------------------------

# --- the pipeline result contract (Moebius contracts/pipeline_result.json, ABT #685) --------
# Every tool result is a fixed DTO discriminated by `mode`, with one name per concept and no
# aliases. The rule that makes it worth the trouble: a consumer that sniffs for fields grows
# its own idea of what a payload means, and two pipelines then disagree. The schema is closed,
# so anything without a home in it must either earn a field or be dropped deliberately — never
# smuggled through under a second name.
#
# Only the STRUCTURED channel is constrained. The digest text stays free to say whatever the
# reader needs, which is where the nuance that has no DTO field (facet values, pool caps) goes.

# Candidate properties the contract names. Anything else on a candidate is pipeline-internal
# and travels with a leading underscore, which the contract reserves for exactly that.
_CANDIDATE_FIELDS = frozenset({
    "mpn", "manufacturer", "specs", "status", "grade", "penalty", "direction", "footprint",
    "params", "notes", "margins", "row", "sortKey", "evidence", "record",
})
# Row keys that identify or locate a part rather than describing it — never spec columns.
# orderCodes / matchedOrderCodes (shard v28) are the orderable codes the maker lists under the
# part and the ones a browse matched; matchedBy / matchedOrderCode say how part_details
# identified it (_exact_hits). Identity, not specs: they travel as `_`-keys on the candidate.
_ROW_INTERNALS = ("lineno", "line", "srcOffset", "srcLength", "orderCodes", "matchedOrderCodes",
                  "matchedBy", "matchedOrderCode", "orderCodeStatuses", "orderCodePackages")


def _no_nulls(obj: dict) -> dict:
    """Omit a field rather than sending null: absent means 'not applicable here', while null
    invites a consumer to render an empty value as if it were an answer. The second transistor
    of a pair (`other_die`) is a set of fields of its own and is read the same way."""
    return {k: _no_nulls(v) if k == "other_die" else v for k, v in obj.items() if v is not None}


def _verdict_text(p: dict) -> str:
    """One compared parameter and its verdict, with the transistor of a pair it is about."""
    die = f" ({p['die']})" if p.get("die") else ""
    return f"{p.get('name')}{die} {p.get('verdict')}"


def _candidate(row: dict, specs: dict | None = None) -> dict:
    """One catalogue row or ranked verdict as the contract's single candidate type.

    Parameters live under `specs` — never flat at candidate level, where they cannot be told
    apart from the engine's own judgement fields. Everything the contract does not name keeps
    its meaning under an underscore instead of being dropped.
    """
    out: dict = {"mpn": row.get("mpn")}
    if row.get("manufacturer") is not None:
        out["manufacturer"] = row["manufacturer"]
    if specs:
        out["specs"] = _no_nulls(specs)
    for key, value in row.items():
        if key in ("mpn", "manufacturer") or value is None:
            continue
        if key.startswith("_"):
            out[key] = value
        elif key in _CANDIDATE_FIELDS:
            out[key] = value
        else:
            out[f"_{key}"] = value
    return out


def _facets(page: dict) -> dict:
    """Facet counts in the contract's shape: value/count objects for categorical fields,
    min/max for numeric ones.

    The engine emits categorical facets as [value, count] pairs and numeric ones separately
    under `ranges`; both are one question to a caller ("what else is in this result set"), so
    they arrive as one map. An empty-string value is NOT padding — it is the engine saying the
    record does not state that field, and it is frequently the largest bucket, so it is passed
    through rather than filtered out.
    """
    out: dict = {}
    for name, facet in (page.get("facets") or {}).items():
        # An empty string is the engine saying the record does not state the field — often
        # the largest bucket in the result (187,217 of 217,864 capacitors state no dielectric
        # code). It travels as null so it cannot render as a blank chip a user might click.
        entry: dict = {"values": [{"value": v or None, "count": n}
                                  for v, n in facet.get("values") or []]}
        if facet.get("omitted"):
            entry["omitted"] = facet["omitted"]
        out[name] = entry
    for name, span in (page.get("ranges") or {}).items():
        # `present` is how many rows state the field at all: min=1e-13 max=3000 over 217,864
        # parts is a different statement from the same range over 12, and the reader cannot
        # tell which they have without it.
        if span.get("present"):
            out[name] = {"min": span.get("min"), "max": span.get("max"),
                         "present": span["present"]}
    return out


def _row_candidate(row: dict) -> dict:
    """A browse row: every field that is not identity or locator IS a spec."""
    specs = {k: v for k, v in row.items()
             if k not in ("mpn", "manufacturer") and k not in _ROW_INTERNALS}
    internals = {f"_{k}": row[k] for k in _ROW_INTERNALS if row.get(k) is not None}
    return _candidate({"mpn": row.get("mpn"), "manufacturer": row.get("manufacturer"),
                       **internals}, specs)


# The source tag on a Würth link, and what it is FOR.
#
# The catalogue's datasheet and distributor URLs arrive as
# `we-online.com/redexpert/spec/744232090?ad`. That query string is not
# decoration: Würth's own reverse proxy reads it (`njs/bet.js` sends it on as
# `{s: "<tag>"}` to their analytics), and `ad` means Altium Designer. So every
# link this server hands out has been telling Würth that Altium sent the
# visitor — including the ones an engineer clicks in a chat.
#
# The tag is applied on the way out rather than rewritten in the catalogue,
# because one shared NDJSON feeds the Kelvin website, this server and whatever
# else reads it — retagging the file would put one surface's label on all of
# them, and it would come back with the next import anyway.
#
# `oc` — OpenConverters — is the default: that is who the referral is, whichever
# of our surfaces the engineer clicked from. KELVIN_LINK_TAG overrides it for a
# deployment that wants to be counted separately.
LINK_TAG = os.environ.get("KELVIN_LINK_TAG", "oc").strip().lstrip("?")
_WE_LINK = re.compile(r"(https://(?:www\.)?we-online\.com/redexpert/[^\s\"']*)")


def _retag(url: str) -> str:
    """One Würth link, carrying this surface's source tag instead of the data's."""
    base = url.split("?", 1)[0].split("#", 1)[0]
    return f"{base}?{LINK_TAG}" if LINK_TAG else base


def _retagged(value):
    """Every Würth link in a payload, retagged. Walks rather than reaching for known
    fields: the URLs sit inside the engine's own records (`manufacturerInfo.datasheetUrl`,
    `distributorsInfo[].link`, and any envelope carrying them), and a field list here would
    silently miss the next place the catalogue puts one."""
    if isinstance(value, str):
        return _WE_LINK.sub(lambda m: _retag(m.group(1)), value)
    if isinstance(value, dict):
        return {k: _retagged(v) for k, v in value.items()}
    if isinstance(value, list):
        return [_retagged(v) for v in value]
    return value


def _result(summary: str, payload: dict) -> CallToolResult:
    """Two channels: a compact digest for the model, the payload for a widget.

    Returning a plain dict from a FastMCP tool emits NO structuredContent and
    serialises the WHOLE payload into `content` — a 200-row catalogue page into
    the context window on one search. Every tool here builds its result
    explicitly, which FastMCP passes through verbatim.

    Both channels are retagged, because the model quotes the URL into its answer
    and the widget renders it as a link: tagging only one of them would leave the
    wrong attribution on whichever the engineer actually clicked.
    """
    summary = _cite(summary, payload)
    return CallToolResult(content=[TextContent(type="text", text=_retagged(summary))],
                          structuredContent=_retagged(payload))


# --- citation (ABT #1919) ----------------------------------------------------------------
# An assistant that relies on an answer must be able to show its user why: every part in a
# catalogue result carries its permalink and the version of the catalogue it was computed from.
# The structured fields are underscore-prefixed because the pipeline contract is closed and
# reserves `_` for exactly this; the text digest — the only channel the model reads — quotes the
# links itself.
_CITED_MODES = ("details", "search", "recommend", "crossref")
_DATA_VERSION: str | None = None
_data_version_lock = threading.Lock()   # tools run in threads; hash the catalogue once


def _data_version() -> str:
    """Identifies the catalogue an answer was computed from.

    sha256 over each family file's name and size (symlinks followed) plus the shard manifest —
    it changes whenever a data deploy changes any family file. No mtimes: the same data must
    give the same version on the machine that builds the sitemaps and on the one that serves
    them. Computed once per process: the catalogue is replaced by a restart, not under a
    running server.
    """
    global _DATA_VERSION
    with _data_version_lock:
        if _DATA_VERSION is None:
            _DATA_VERSION = _data_version_compute()
    return _DATA_VERSION


def _data_version_compute() -> str:
    h = hashlib.sha256()
    for f in sorted(Path(_data_dir()).glob("*.ndjson")):
        st = f.stat()
        h.update(f"{f.name}:{st.st_size}\n".encode())
    shard_dir = (os.environ.get("KELVIN_SHARD_DIR", "").strip()
                 or str(_REPO / "web" / "public" / "kelvin"))
    try:
        h.update((Path(shard_dir) / "manifest.json").read_bytes())
    except OSError:
        pass                                          # no manifest: the family files still count
    return h.hexdigest()[:16]


def _permalink(family: str, mpn: str, manufacturer: str | None = None) -> str:
    from urllib.parse import quote
    url = (f"https://{_public_host or 'kelvin.openconverters.com'}"
           f"/part/{quote(family)}/{quote(mpn, safe='')}")
    return url + (f"?manufacturer={quote(manufacturer, safe='')}" if manufacturer else "")


# One stylesheet for every public page. It declares both colour schemes itself: left to the
# browser, a forced dark mode paints black text on grey with hard white rules.
def _page_css(width: str) -> str:
    return ("<style>:root{color-scheme:light dark;--bg:#fff;--fg:#1d2127;--muted:#5b6470;"
            "--rule:#e1e5ea;--link:#0b5cad;--head:#f4f6f8}"
            "@media (prefers-color-scheme:dark){:root{--bg:#161a1f;--fg:#d9dee4;--muted:#9aa4b1;"
            "--rule:#2b323a;--link:#6cb0ff;--head:#1d232a}}"
            f"body{{font:16px/1.55 system-ui,sans-serif;max-width:{width};margin:2rem auto;"
            "padding:0 1rem;background:var(--bg);color:var(--fg)}"
            "a{color:var(--link)}table{border-collapse:collapse;display:block;overflow-x:auto}"
            "th{text-align:left;font-weight:600;color:var(--muted);padding:.3rem 1rem .3rem 0}"
            "td{padding:.3rem .6rem .3rem 0}tr+tr>*{border-top:1px solid var(--rule)}"
            "table.num td,table.num th{text-align:right}table.num th:first-child{text-align:left}"
            "table.num th{background:var(--head);padding:.3rem .6rem}small{color:var(--muted)}"
            "</style>")


REPORT_REPO = "OpenConverters/Kelvin"


def _report_url(family: str, mpn: str, manufacturer: str | None) -> str:
    """A prefilled PUBLIC GitHub issue for a wrong part (ABT #1924). Public on purpose: the fix
    loop reads it from there (web/scripts/triage-reports.py mirrors it into the private
    tracker), and the reporter sees what happened to the report."""
    from urllib.parse import urlencode
    body = (f"Part: {_permalink(family, mpn, manufacturer)}\n"
            f"Catalogue version: {_data_version()}\n\n"
            "What is wrong (the field, the value Kelvin shows, the value on the datasheet, and "
            "the datasheet page or link):\n\n")
    return (f"https://github.com/{REPORT_REPO}/issues/new?"
            + urlencode({"labels": "data-quality", "title": f"Wrong data: {mpn} ({family})",
                         "body": body}))


def _cited_parts(payload: dict) -> list[dict]:
    parts = [payload.get("part"), payload.get("original"), *(payload.get("candidates") or [])]
    return [p for p in parts if isinstance(p, dict) and p.get("mpn")]


def _cite(summary: str, payload: dict) -> str:
    """Stamp a catalogue result with its data version and per-part permalinks (in place on
    `payload`); return the digest with the top links quoted."""
    family = payload.get("family")
    if payload.get("mode") not in _CITED_MODES or not family:
        return summary
    version = _data_version()
    parts = _cited_parts(payload)
    for p in parts:
        # On the part, not the result: the pipeline contract is closed at the result level and
        # reserves a leading underscore only on a candidate.
        p["_permalink"] = _permalink(family, p["mpn"], p.get("manufacturer"))
        p["_dataVersion"] = version
        # The record is {<family>: {manufacturerInfo: {datasheetUrl}}}; the URL as stored.
        body = next(iter(p["record"].values()), {}) if isinstance(p.get("record"), dict) else {}
        datasheet = ((body or {}).get("manufacturerInfo") or {}).get("datasheetUrl")
        if datasheet:
            p["_sourceUrl"] = datasheet
    if payload.get("mode") == "details" and isinstance(payload.get("part"), dict):
        part = payload["part"]
        part["_reportUrl"] = _report_url(family, part["mpn"], part.get("manufacturer"))
        summary += f"\nWrong data? Report it (public issue): {part['_reportUrl']}"
    quoted = "\n".join(f"  {p['mpn']}: {p['_permalink']}" for p in parts[:6])
    return summary + (f"\nLinks (catalogue data version {version}):\n{quoted}" if quoted else "")


def _eng(value, unit: str = "") -> str:
    """Engineering notation, e.g. 4.7 nF / 100 k. Absent stays '-', never 0."""
    if value is None:
        return "-"
    value = float(value)
    if value == 0.0:
        return f"0 {unit}".strip()
    a = abs(value)
    for factor, prefix in ((1e-12, "p"), (1e-9, "n"), (1e-6, "µ"), (1e-3, "m"), (1.0, "")):
        if a < factor * 1000.0:
            return f"{value / factor:.4g} {prefix}{unit}".strip()
    if a < 1e6:
        return f"{value / 1e3:.4g} k{unit}".strip()
    if a < 1e9:
        return f"{value / 1e6:.4g} M{unit}".strip()
    return f"{value / 1e9:.4g} G{unit}".strip()


def _family(name: str) -> str:
    """Normalise + validate a family name against the engine's own list (case and a plural
    only; the synonym table is _family_noted's, for the tools)."""
    key = (name or "").strip().lower()
    known = kelvin.family_names()
    if key in known:
        return key
    if key.endswith("s") and key[:-1] in known:      # 'capacitors' -> 'capacitor'
        return key[:-1]
    raise KelvinError(Reason.UNKNOWN_FAMILY, _unknown_family_message(name, known))


def _unknown_family_message(name, known) -> str:
    key = (name or "").strip().lower() if isinstance(name, str) else ""
    stem = key[:-1] if key.endswith("s") else key
    could = _aliases.FAMILY_AMBIGUOUS.get(key) or _aliases.FAMILY_AMBIGUOUS.get(stem)
    hint = ""
    if could:
        hint = f" {name!r} could be {' or '.join(could)}: name one."
    elif (alias := _aliases.FAMILY_ALIASES.get(key) or _aliases.FAMILY_ALIASES.get(stem)):
        hint = f" (did you mean {alias!r}?)"
    else:
        close = _aliases.suggest(key, list(known))
        if close:
            hint = f" (did you mean {' or '.join(repr(c) for c in close)}?)"
    return (f"unknown family {name!r} -- one of: {', '.join(known)}.{hint} "
            f"list_families says what each holds.")


def _family_noted(name: str, notes: list[str]) -> str:
    """_family for a tool call: also reads the fixed synonym table (inductor -> magnetic), and
    says so in `notes` — an alias is never applied silently."""
    try:
        return _family(name)
    except KelvinError:
        key = (name or "").strip().lower() if isinstance(name, str) else ""
        stem = key[:-1] if key.endswith("s") else key
        target = _aliases.FAMILY_ALIASES.get(key) or _aliases.FAMILY_ALIASES.get(stem)
        if target is None or target not in kelvin.family_names():
            raise
        notes.append(f"read family {name!r} as {target!r}")
        return target


def _data_dir() -> str:
    """The TAS NDJSON catalogue directory.

    Raises rather than returning an empty string: an engine with no catalogue
    reports "no candidates", which reads as "nothing fits" when the truth is
    "nobody looked".
    """
    resolved = os.environ.get("KELVIN_TAS_DATA_DIR", "").strip()
    if not resolved:
        raise KelvinError(
            Reason.CONFIGURATION,
            "no parts catalogue: set KELVIN_TAS_DATA_DIR to the directory holding the TAS NDJSON "
            "catalogues (capacitors.ndjson, mosfets.ndjson, ...)")
    if not Path(resolved).is_dir():
        raise KelvinError(Reason.CONFIGURATION,
                          f"KELVIN_TAS_DATA_DIR {resolved!r} is not a directory")
    return resolved


def _index_dir() -> str:
    """Where the native engine keeps (and may rebuild) its .kidx shards.

    Deliberately NOT web/public/kelvin: those shards are the deployed site's and
    are shared with Kirchhoff, and a rebuild triggered by a data dir this server
    happens to point at would overwrite them.
    """
    resolved = os.environ.get("KELVIN_INDEX_DIR", "").strip() or str(Path.home() / ".kelvin/index")
    Path(resolved).mkdir(parents=True, exist_ok=True)
    return resolved


# --- one memory budget for the engine and the cross-reference workers --------------------------
# KELVIN_ENGINE_MAX_FAMILIES and KELVIN_XREF_MAX_FAMILIES each limit ONE holder. Nothing limited
# their sum: on 2026-12-25 the engine opened capacitor (1.88 GB) beside a worker that held another
# large family (1.24 GB) and the public server was OOM-killed at its 3 GB cap (ABT #4093).

# Resident bytes per byte of shard file, from that kill: engine 1.88 GB / 323 MB capacitor.kidx =
# 5.8, rounded up. The kernel does not say which family the worker held; 1.24 GB is 3.3 times
# resistor.kidx (373 MB) and 2.8 times capacitor.kidx with its curves (441 MB), so 3.5.
ENGINE_BYTES_PER_SHARD_BYTE = 6.0
XREF_BYTES_PER_SHARD_BYTE = 3.5
# A family that had to push another out is left alone this long after its first call, so callers
# alternating between two large families are served in turns, not with a cold load per call.
MEMORY_HOLD_SECONDS = 10.0
_MEMORY_POLL_SECONDS = 0.1


class _Memory:
    """Who holds how many (estimated) bytes of families, and who may load the next one.

    A holder is the engine or one worker. Before it loads a family it reserves the family's bytes;
    while the sum would pass `limit`, idle holders are emptied first and holders in use are waited
    for, up to the caller's deadline, then NOT_READY.

    No deadlock: whoever waits in reserve() holds no bytes (reserve() refuses otherwise), so
    nobody holds what another waits for while waiting itself; a holder in use is only computing,
    and its end needs no memory. `_cv` is a leaf lock: no other lock is taken under it, and
    reserve() is called with neither the engine's nor a worker's condition held.
    No starvation: waiters are served in order, and must_yield() keeps new calls out of a holder
    that a waiter needs, once its hold time is over."""

    def __init__(self, limit: int | None):
        self.limit = limit                      # bytes; None = no budget, every method is a no-op
        self._cv = threading.Condition()
        self._held: dict[str, int] = {}
        self._waiting: list[tuple[str, int]] = []        # at most one per holder, first come first
        self._fresh: set[str] = set()                    # pushed another out, first call not over
        self._keep_until: dict[str, float] = {}
        self._evict: dict[str, object] = {}

    def register(self, holder: str, evict) -> None:
        """`evict()` empties the holder if it is idle and says whether it did; it never waits."""
        self._evict[holder] = evict

    def held(self) -> dict[str, int]:
        with self._cv:
            return dict(self._held)

    def _fits(self, holder: str, need: int, ahead: list[tuple[str, int]]) -> bool:
        return (need + sum(b for h, b in self._held.items() if h != holder)
                + sum(b for h, b in ahead if h != holder)) <= self.limit

    def _kept(self, holder: str) -> bool:
        return holder in self._fresh or time.monotonic() < self._keep_until.get(holder, 0.0)

    def grow(self, holder: str, total: int) -> bool:
        """Raise a holder in use to `total` bytes if that fits now; never waits or evicts."""
        if self.limit is None:
            return True
        with self._cv:
            if not self._fits(holder, total, self._waiting):
                return False
            self._held[holder] = total
            return True

    def reserve(self, holder: str, need: int, until: float | None) -> None:
        """Book `need` bytes for a holder that holds none, waiting until `until` (None: as long as
        it takes)."""
        if self.limit is None:
            return
        if need > self.limit:
            raise KelvinError(
                Reason.CONFIGURATION,
                f"the {holder} needs about {need / 1e6:,.0f} MB for this call, more than "
                f"KELVIN_MEMORY_BUDGET_MB allows in all ({self.limit / 1e6:,.0f} MB)")
        ticket = (holder, need)
        contended = False
        with self._cv:
            if holder in self._held:
                raise RuntimeError(f"{holder} must drop its families before it reserves memory")
            self._waiting.append(ticket)
        try:
            while True:
                with self._cv:
                    place = self._waiting.index(ticket)
                    if self._fits(holder, need, self._waiting[:place]):
                        self._held[holder] = need
                        if contended:
                            self._fresh.add(holder)
                        return
                    others = sorted((h for h in self._held if not self._kept(h)),
                                    key=self._held.get, reverse=True)
                contended = True
                # Only the first in line empties others, or two waiters would undo each other.
                if place == 0 and any(self._evict[h]() for h in others):
                    continue
                remaining = math.inf if until is None else until - time.monotonic()
                if remaining <= 0:
                    raise KelvinError(
                        Reason.NOT_READY,
                        "the server's memory is taken by another component family that is in use; "
                        "retry in a few seconds.")
                with self._cv:
                    self._cv.wait(min(remaining, _MEMORY_POLL_SECONDS))
        finally:
            with self._cv:
                self._waiting.remove(ticket)
                self._cv.notify_all()

    def release(self, holder: str) -> None:
        """The holder's families are gone (engine dropped, process ended)."""
        with self._cv:
            self._held.pop(holder, None)
            self._fresh.discard(holder)
            self._keep_until.pop(holder, None)
            self._cv.notify_all()

    def call_ended(self, holder: str) -> None:
        with self._cv:
            if holder in self._fresh:
                self._fresh.discard(holder)
                self._keep_until[holder] = time.monotonic() + MEMORY_HOLD_SECONDS
            self._cv.notify_all()

    def must_yield(self, holder: str) -> bool:
        """Should a new call stay out of this holder, so that a waiter can empty it?"""
        if self.limit is None:
            return False
        with self._cv:
            return (holder in self._held and not self._kept(holder)
                    and any(h != holder for h, _ in self._waiting))

    def poll(self, remaining: float | None) -> float | None:
        """How long a queue may sleep before it asks must_yield() again."""
        if self.limit is None:
            return remaining
        return _MEMORY_POLL_SECONDS if remaining is None else min(remaining, _MEMORY_POLL_SECONDS)


def _memory_budget() -> int | None:
    """Bytes of families the engine and the workers may hold together (KELVIN_MEMORY_BUDGET_MB,
    in 10^6 bytes; unset = no limit). Set it below the service's memory cap: the interpreter, the
    Node runtimes and the results are not counted."""
    raw = os.environ.get("KELVIN_MEMORY_BUDGET_MB", "").strip()
    if not raw:
        return None
    if not raw.isdigit() or int(raw) < 1:
        raise KelvinError(Reason.CONFIGURATION,
                          f"KELVIN_MEMORY_BUDGET_MB must be a whole number of megabytes, at least "
                          f"1, got {raw!r}")
    if not hasattr(ctypes.CDLL(None), "malloc_trim"):
        raise KelvinError(Reason.CONFIGURATION,
                          "KELVIN_MEMORY_BUDGET_MB needs glibc (malloc_trim): without it a dropped "
                          "engine's memory is not given back to the system")
    return int(raw) * 1_000_000


_memory = _Memory(_memory_budget())


def _shard_bytes(families, *, curves: bool) -> int:
    """The size of these families' shard files (0 without a budget: nobody asks)."""
    if _memory.limit is None:
        return 0
    shard_dir = Path(os.environ.get("KELVIN_SHARD_DIR", "").strip()
                     or _REPO / "web" / "public" / "kelvin")
    if _ALL_FAMILIES in families:
        return sum(p.stat().st_size for p in shard_dir.glob("*.kidx"))
    total = 0
    for family in families:
        base = shard_dir / f"{family}.kidx"
        if not base.is_file():
            raise KelvinError(Reason.DATA_ERROR, f"no shard for {family!r} in {shard_dir}")
        total += base.stat().st_size
        extra = shard_dir / f"{family}.curves.kidx"        # not every family has measured curves
        if curves and extra.is_file():
            total += extra.stat().st_size
    return total


def _engine_bytes(families) -> int:
    return int(_shard_bytes(families, curves=False) * ENGINE_BYTES_PER_SHARD_BYTE)


def _xref_bytes(families) -> int:
    return int(_shard_bytes(families, curves=True) * XREF_BYTES_PER_SHARD_BYTE)


_engine = None
_engine_lock = threading.Lock()


def _eng_handle():
    """The process-wide engine. Shards load lazily, once, on first use of a family."""
    global _engine
    with _engine_lock:
        if _engine is None:
            _engine = kelvin.Engine(_data_dir(), _index_dir(), False)
            _engine_families.clear()
        return _engine


def _engine_max_families() -> int | None:
    """How many families the in-process engine may hold before a call for another one gets a
    fresh engine (KELVIN_ENGINE_MAX_FAMILIES, unset = no limit). The engine keeps every family it
    has opened; capacitors, resistors and connectors together are ~3.7 GB, over the public
    server's 3 GB cap, and every kill re-verified multi-GB catalogue files on the next start.
    Replacing the engine is the only way to drop a family: it has no unload."""
    raw = os.environ.get("KELVIN_ENGINE_MAX_FAMILIES", "").strip()
    if not raw:
        return None
    if not raw.isdigit() or int(raw) < 1:
        raise KelvinError(Reason.CONFIGURATION,
                          f"KELVIN_ENGINE_MAX_FAMILIES must be a whole number of families, at least "
                          f"1, got {raw!r}")
    return int(raw)


ENGINE_MAX_FAMILIES = _engine_max_families()
_engine_families: list[str] = []   # the families the current engine has opened


# Callers that opened a family and are still using the engine. A swap waits until this is 0, so
# the old engine (and the families it loaded) is gone before the new one loads anything: two
# engines alive at once was the public server's OOM (resistor + capacitor > the 3 GB cap).
_engine_cv = threading.Condition(_engine_lock)
_engine_users = 0
_swaps_waiting = 0          # callers waiting to swap; new callers queue behind them (no starvation)
ENGINE_SWAP_WAIT_SECONDS = 30.0
_ENGINE = "engine"          # its name in the memory budget
_engine_loading = False     # a caller waits for memory for the engine, which holds no family


def _engine_drop() -> None:
    """Free the engine and its families. Under _engine_cv, with no caller using it."""
    global _engine
    _engine = None
    _engine_families.clear()
    if _memory.limit is not None:
        ctypes.CDLL(None).malloc_trim(0)      # freed is not yet given back to the system
    _memory.release(_ENGINE)


def _engine_evict() -> bool:
    """Empty the engine for another holder of the memory budget, if no call is using it."""
    with _engine_cv:
        if _engine_users or _engine_loading or not _engine_families:
            return False
        print(f"kelvin: dropped the idle engine's {', '.join(_engine_families)} to make room for "
              f"a cross-reference", file=sys.stderr)
        _engine_drop()
        _engine_cv.notify_all()
        return True


_memory.register(_ENGINE, _engine_evict)


def _engine_reserve(family: str, deadline: float) -> None:
    """Book the memory for `family` in an engine that holds none. Called under _engine_cv, which
    is let go meanwhile; _engine_loading keeps every other caller out until it is back."""
    global _engine_loading
    need = _engine_bytes([family])
    if _memory.limit is None:
        return
    _engine_loading = True
    _engine_cv.release()
    try:
        _memory.reserve(_ENGINE, need, deadline)
    finally:
        _engine_cv.acquire()
        _engine_loading = False
        _engine_cv.notify_all()


@contextlib.contextmanager
def _engine_session(family: str):
    """The engine for a call that opens `family` (browse, select), held for the whole call.

    At the family limit, a family the engine does not hold gets a fresh engine, but only once
    every caller of the current one has finished: the swap drops the old engine first, then
    builds the new one, so at most one engine's families are ever resident. A swap that cannot
    happen within ENGINE_SWAP_WAIT_SECONDS is refused with Reason.NOT_READY (retry shortly)
    instead of risking the memory cap. The family's memory is booked in `_memory` first, which may
    empty an idle cross-reference worker, or refuse with NOT_READY while one is in use. Record
    fetches by byte range open no family and use _eng_handle()."""
    global _engine, _engine_users, _swaps_waiting
    deadline = time.monotonic() + ENGINE_SWAP_WAIT_SECONDS
    queued = False
    with _engine_cv:
        try:
            while True:
                if _engine is None:
                    _engine = kelvin.Engine(_data_dir(), _index_dir(), False)
                    _engine_families.clear()
                opening = family not in _engine_families
                swap = (ENGINE_MAX_FAMILIES is not None and opening
                        and len(_engine_families) >= ENGINE_MAX_FAMILIES)
                if not swap and not _engine_loading and (queued or _swaps_waiting == 0):
                    if not opening:
                        if not _memory.must_yield(_ENGINE):
                            break
                    elif not _engine_families:
                        _engine_reserve(family, deadline)
                        break
                    elif _memory.grow(_ENGINE, _engine_bytes([*_engine_families, family])):
                        break
                    else:
                        swap = True                  # both families together pass the budget
                if swap and _engine_users == 0 and not _engine_loading:
                    print(f"kelvin: replaced the engine to open {family} (it held "
                          f"{', '.join(_engine_families)}; at most {ENGINE_MAX_FAMILIES})",
                          file=sys.stderr)
                    _engine_drop()                   # free the old engine BEFORE building the new
                    _engine_reserve(family, deadline)
                    break
                if swap and not queued:
                    queued = True
                    _swaps_waiting += 1
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise KelvinError(
                        Reason.NOT_READY,
                        f"the server is busy with another component family"
                        + (f" ({', '.join(_engine_families)})" if _engine_families else "")
                        + f" and holds one at a time; retry the call for {family} in a few "
                          f"seconds.")
                _engine_cv.wait(_memory.poll(remaining))
        finally:
            if queued:
                _swaps_waiting -= 1
                _engine_cv.notify_all()
        if _engine is None:                          # dropped above, or by _engine_evict
            _engine = kelvin.Engine(_data_dir(), _index_dir(), False)
        if family not in _engine_families:
            _engine_families.append(family)
        _engine_users += 1
        engine = _engine
    try:
        yield engine
    finally:
        with _engine_cv:
            _engine_users -= 1
            _memory.call_ended(_ENGINE)
            _engine_cv.notify_all()


def _eng_for(family: str):
    """The engine for `family`, for a caller that does not hold it across a call (tests, quick
    lookups). Calls that load a family and use it must take _engine_session() instead, or a swap
    cannot see them and two engines can be alive at once."""
    with _engine_session(family) as engine:
        return engine


def _catalogue_drift(family: str, rows: int) -> str | None:
    """Does the cross-reference's shard set describe the same catalogue as the native engine?

    Two engines read two directories (see the README); if they disagree about how many parts a
    family holds, search_parts and cross_reference silently answer about different catalogues.
    Say so, in the result and on stderr, instead of letting the two quietly diverge.
    """
    shard_dir = (os.environ.get("KELVIN_SHARD_DIR", "").strip()
                 or str(_REPO / "web" / "public" / "kelvin"))
    try:
        manifest = json.loads((Path(shard_dir) / "manifest.json").read_text())
        theirs = manifest["families"][family]["rows"]
    except (OSError, ValueError, KeyError):
        return None                      # no manifest to compare with: nothing to assert
    if theirs == rows:
        return None
    message = (f"catalogue mismatch for {family}: search/lookup see {rows:,} parts but the "
               f"cross-reference shards describe {theirs:,} — point KELVIN_TAS_DATA_DIR and "
               f"KELVIN_SHARD_DIR at the same catalogue.")
    print(f"kelvin: {message} (shards: {shard_dir})", file=sys.stderr)
    return message


def _browse(family: str, query: dict) -> dict:
    """The engine's browse(). The tools check field names and value forms BEFORE this
    (_checked_filters, _checked_sort, _checked_numeric_field), so a caller's mistake is refused
    with its reason and the family's vocabulary; what the engine still refuses comes back as its
    own InvalidOptions (its reason from the engine's InvalidReason; ENGINE_REJECTED when the
    engine did not classify it)."""
    with _engine_session(family) as engine:
        return engine.browse(family, query)


def _select(family: str, requirements: dict, options: dict) -> dict:
    """The engine's select(), in a function of its own like _browse: a caller that kept `engine`
    in a local while it wrote its answer kept a dropped engine's families in memory."""
    with _engine_session(family) as engine:
        return engine.select(family, requirements, options)


# --- the search vocabulary, checked before the engine ----------------------------------------
# The engine's errors name the offending key and nothing else ("unknown filter field 'x'"), and
# the old enrichment decided what to add by matching that message — a decision on text. These
# checks run first, on the family's own field table, so each refusal carries its Reason and says
# what to send instead.
_ALWAYS_FILTERS = {"mpn": "substring of the part number, e.g. \"mpn\": \"IRF540\"",
                   "manufacturer": "list of names, e.g. \"manufacturer\": [\"Vishay\"]"}
_SORT_SPECIAL = ("mpn", "manufacturer", "lineno", "random")


def _vocabulary(family: str) -> dict:
    f = kelvin.family_fields(family)
    return {"numeric": list(f["numeric"]), "categorical": list(f["string"]) + list(f["list"]),
            "boolean": list(f["boolean"])}


def _vocabulary_text(family: str, vocab: dict) -> str:
    return (f"{family} filters on — numeric, as {{\"min\": x, \"max\": y}} in SI base units: "
            f"{', '.join(vocab['numeric'])}; categorical, as a list of values: "
            f"{', '.join(vocab['categorical']) or '(none)'}; boolean, as true/false: "
            f"{', '.join(vocab['boolean']) or '(none)'}; plus mpn (substring) and manufacturer "
            f"(list of names). describe_family({family!r}) shows the same list.")


def _did_you_mean(family: str, name: str, known: list[str]) -> str:
    close = _aliases.suggest(name, known, _aliases.FIELD_ALIASES.get(family),
                             _aliases.FIELD_HINTS.get(family))
    return f" Did you mean {' or '.join(repr(c) for c in close)}?" if close else ""


def _resolve_field(family: str, name, allowed: list[str], role: str, notes: list[str],
                   vocab: dict) -> str:
    """A field name as the engine knows it: itself, or an exact alias (noted), else an error
    naming the closest fields."""
    if not isinstance(name, str) or not name:
        raise KelvinError(Reason.INVALID_VALUE,
                          f"a {role} field must be a field name (a string), got {name!r}. "
                          + _vocabulary_text(family, vocab))
    canon, how = _aliases.resolve_name(name, allowed, _aliases.FIELD_ALIASES.get(family, {}),
                                       "snake")
    if canon is None:
        everything = vocab["numeric"] + vocab["categorical"] + vocab["boolean"]
        raise KelvinError(Reason.UNKNOWN_FIELD,
                          f"unknown {role} field {name!r} for {family}."
                          + _did_you_mean(family, name, [a for a in allowed if a in everything]
                                          or everything)
                          + " " + _vocabulary_text(family, vocab))
    if how:
        notes.append(f"read {role} field {name!r} as {canon!r}")
    return canon


def _is_number(v) -> bool:
    """A finite number: JSON lets a caller send NaN, 1e999 and integers no double holds."""
    if not isinstance(v, (int, float)) or isinstance(v, bool):
        return False
    try:
        return math.isfinite(v)
    except OverflowError:
        return False


def _checked_filters(family: str, filters, notes: list[str]) -> dict | None:
    """The filters with every name resolved and every value in the form the engine takes."""
    if filters is None or filters == {}:
        return None
    vocab = _vocabulary(family)
    if not isinstance(filters, dict):
        raise KelvinError(Reason.INVALID_VALUE,
                          f"filters must be an object of field -> condition, got {filters!r}. "
                          + _vocabulary_text(family, vocab))
    allowed = list(_ALWAYS_FILTERS) + vocab["numeric"] + vocab["categorical"] + vocab["boolean"]
    out: dict = {}
    for name, value in filters.items():
        field = _resolve_field(family, name, allowed, "filter", notes, vocab)
        if field in out:
            raise KelvinError(Reason.INVALID_VALUE,
                              f"filter {field!r} is given twice (once as {name!r}); give it once")
        if field == "mpn":
            if not isinstance(value, str):
                raise KelvinError(Reason.INVALID_VALUE,
                                  f"filter 'mpn' is a {_ALWAYS_FILTERS['mpn']}; got {value!r}")
        elif field == "manufacturer" or field in vocab["categorical"]:
            if not (isinstance(value, list) and all(isinstance(v, str) for v in value)):
                example = json.dumps([value] if isinstance(value, str) else ["..."])
                raise KelvinError(
                    Reason.INVALID_VALUE,
                    f"filter {field!r} is categorical: pass a list of values, e.g. "
                    f"\"{field}\": {example}; got {value!r}."
                    + ("" if field == "manufacturer" else
                       f" search_parts(family={family!r}, with_facets=true) lists the values."))
        elif field in vocab["boolean"]:
            if not isinstance(value, bool):
                raise KelvinError(Reason.INVALID_VALUE,
                                  f"filter {field!r} is boolean: pass true or false; got {value!r}")
        else:                                            # numeric
            if _is_number(value):
                raise KelvinError(
                    Reason.INVALID_VALUE,
                    f"filter {field!r} is a numeric range: pass {{\"min\": x, \"max\": y}} "
                    f"(either may be left out), e.g. \"{field}\": {{\"min\": {value!r}, "
                    f"\"max\": {value!r}}} for exactly {value!r}. {UNITS_NOTE}")
            if not isinstance(value, dict):
                raise KelvinError(
                    Reason.INVALID_VALUE,
                    f"filter {field!r} is a numeric range {{\"min\": x, \"max\": y}} of plain "
                    f"numbers in SI base units (100 V is 100, 4.7 uF is 4.7e-6), got {value!r}. "
                    f"{UNITS_NOTE}")
            extra = sorted(set(value) - {"min", "max"})
            if extra:
                raise KelvinError(
                    Reason.INVALID_VALUE,
                    f"filter {field!r} takes only \"min\" and \"max\", got {', '.join(extra)} "
                    f"(e.g. \"{field}\": {{\"min\": 100}} means at least 100)")
            for bound, number in value.items():
                if not _is_number(number):
                    raise KelvinError(
                        Reason.INVALID_VALUE,
                        f"filter {field!r}.{bound} must be a plain number in SI base units "
                        f"(100 V is 100, 4.7 uF is 4.7e-6), got {number!r}. {UNITS_NOTE}")
        out[field] = value
    return out


def _checked_sort(family: str, sort, notes: list[str]) -> dict | None:
    if sort is None or sort == {}:
        return None
    vocab = _vocabulary(family)
    if not isinstance(sort, dict) or "field" not in sort:
        raise KelvinError(Reason.INVALID_VALUE,
                          f"sort is {{\"field\": \"<numeric field>|mpn|manufacturer\", "
                          f"\"dir\": \"asc\"|\"desc\"}}, got {sort!r}")
    name = sort.get("field")
    if isinstance(name, str) and name in vocab["categorical"] + vocab["boolean"]:
        raise KelvinError(Reason.INVALID_VALUE,
                          f"sort field {name!r} is not numeric; sort takes a numeric field "
                          f"({', '.join(vocab['numeric'])}) or {', '.join(_SORT_SPECIAL)}")
    field = _resolve_field(family, name, list(_SORT_SPECIAL) + vocab["numeric"], "sort", notes,
                           vocab)
    if "dir" in sort and sort["dir"] not in ("asc", "desc"):
        raise KelvinError(Reason.INVALID_VALUE,
                          f"sort dir must be \"asc\" or \"desc\", got {sort['dir']!r}")
    return {**sort, "field": field}


def _checked_numeric_field(family: str, field, notes: list[str]) -> str:
    vocab = _vocabulary(family)
    if isinstance(field, str) and field in vocab["categorical"] + vocab["boolean"]:
        raise KelvinError(
            Reason.INVALID_VALUE,
            f"{field!r} is a categorical field; spec_distribution buckets a NUMERIC one "
            f"({', '.join(vocab['numeric'])}). For the counts of each {field} value use "
            f"search_parts(family={family!r}, with_facets=true, limit=0).")
    return _resolve_field(family, field, vocab["numeric"], "distribution", notes, vocab)


def _with_notes(result: CallToolResult, notes: list[str]) -> CallToolResult:
    """Put every alias the call applied where the reader sees it: first in the text, and in the
    contract's `caveat` where the result shape has one."""
    if not notes:
        return result
    line = "Note: " + "; ".join(notes) + "."
    text = result.content[0].text
    result.content[0] = TextContent(type="text", text=line + "\n" + text)
    payload = result.structuredContent
    if isinstance(payload, dict) and payload.get("mode") in ("search", "recommend", "crossref"):
        payload["caveat"] = line + (" " + payload["caveat"] if payload.get("caveat") else "")
    return result


def _candidate_brief(row: dict) -> str:
    """One cross-reference verdict as an engineer would write it in a note.

    Names and scores alone are relayable but not reason-able: "penalty 0.14" does
    not tell a caller that the swap triples the gate charge, or that a parameter
    came back unverified because neither record states it. The concerns and the
    ranker's own prose are the part worth reading.
    """
    head = f"  {row.get('mpn')} ({row.get('manufacturer') or 'unknown maker'}): {row.get('status')}"
    if row.get("grade"):
        head += f" / {row['grade']}"
    if row.get("direction"):
        head += f" / {row['direction']}"
    if isinstance(row.get("penalty"), (int, float)):
        head += f", penalty {row['penalty']:.3f}"
    lines = [head]
    concerns = [_verdict_text(p) for p in row.get("params") or []
                if isinstance(p, dict) and p.get("verdict") in ("fail", "warn", "unverified")]
    if concerns:
        lines.append(f"      concerns: {', '.join(concerns)}")
    for note in (row.get("notes") or [])[:2]:
        lines.append(f"      note: {str(note)[:300]}")
    return "\n".join(lines)


def _row_digest(row: dict, numeric_fields: list[str], count: int = 4) -> str:
    """One catalogue row as a line: identity, then the family's leading specs; of a pair of
    transistors in one package, each one's under its polarity."""
    def leading(die: dict) -> str:
        specs = []
        for name in numeric_fields:
            if len(specs) >= count:
                break
            value = die.get(name)
            if value is not None:
                specs.append(f"{name} {_eng(value)}")
        return ", ".join(specs)

    head = f"  {row.get('mpn')} — {row.get('manufacturer')}"
    other = row.get("other_die")
    if other:
        return head + "".join(f" | {die.get('channel') or die.get('polarity')}: {leading(die)}"
                              for die in (row, other))
    specs = leading(row)
    return head + (f" | {specs}" if specs else "")


# --- the cross-reference workers --------------------------------------------
# Long-lived Node processes holding the WASM engine and the loaded shards. Started on first
# use (nothing pays for one that is never called) and restarted if they die, so one bad
# request cannot take the tool out for the session. See xref.mjs for why cross-reference goes
# through Node at all.
#
# TWO workers, not one. A worker answers one request at a time, and a whole BOM is minutes of
# work: a 1,908-line quote kept the single worker at 98 % CPU for over six minutes on the
# 4-core demo host, and every single-part cross_reference queued behind it for the whole run.
# So BOM work has a worker of its own (`batch`) and the interactive tools keep theirs. Two,
# never more: each holds every shard (~600 MB on the demo host, which has 8 GB).
#
# Within the batch worker a synchronous (small) BOM goes ahead of a background job's next
# chunk, so a short BOM waits at most one chunk of a long one, never the whole of it.

# The worker's source: its own file plus the cross-reference pipeline it imports.
_XREF_SOURCES = (Path(__file__).parent / "xref.mjs",
                 _REPO / "web" / "src" / "crossref.js",
                 # The WASM engine is the third thing the worker holds, and the one that goes
                 # stale most destructively: a shard-format bump makes a worker built against
                 # the old engine reject every shard ("unsupported shard format version"), and
                 # it will keep rejecting until something restarts it. Caught exactly that way
                 # when the safety-class work bumped v10 -> v11 (ABT #557).
                 _REPO / "web" / "public" / "kelvin.js")


def _xref_source_fingerprint() -> str:
    """A hash of the code the worker SHOULD be running.

    A long-lived worker restarted only when it dies keeps serving the code it was started
    with, so an edit to the pipeline takes effect at some unrelated future restart and every
    answer until then is quietly stale — and the failure is invisible, because a stale worker
    answers perfectly well, just from the old rules. (Caught exactly this way: a worker 7.5
    hours older than the fix it was supposed to be running still returned the old payload,
    while a fresh one in a test returned the new one, and the two checks disagreed.)
    """
    digest = hashlib.sha256()
    for path in _XREF_SOURCES:
        digest.update(path.read_bytes())
    return digest.hexdigest()[:16]


# How long a caller may be kept by a cross-reference worker. A worker that hangs used to hold its
# queue, and every caller in it, for ever: readline() has no timeout of its own (ABT #3931).
XREF_START_SECONDS = 90.0          # a new process's handshake
XREF_REPLY_SECONDS = 90.0          # one part, cold shard load included
XREF_QUEUE_SECONDS = 30.0          # waiting for the interactive worker; then NOT_READY
XREF_BATCH_REPLY_SECONDS = 600.0   # one chunk of BOM lines, every family cold
XREF_BATCH_QUEUE_SECONDS = 600.0   # a BOM answered in its call: at most one chunk of a job ahead


class _Deadline:
    """Kills `proc` unless the block ends within `seconds`. A read blocked on the process's output
    then returns, and `expired` says why."""

    def __init__(self, proc: subprocess.Popen, seconds: float):
        self.expired = False
        self._proc = proc
        self._over = False
        self._lock = threading.Lock()
        self._timer = threading.Timer(seconds, self._fire)
        self._timer.daemon = True

    def _fire(self) -> None:
        with self._lock:
            if not self._over:
                self.expired = True
                self._proc.kill()

    def __enter__(self) -> "_Deadline":
        self._timer.start()
        return self

    def __exit__(self, *_exc) -> None:
        with self._lock:                # from here on the timer can no longer kill the process
            self._over = True
        self._timer.cancel()


def _xref_kill(proc: subprocess.Popen) -> None:
    proc.kill()
    with contextlib.suppress(subprocess.TimeoutExpired):
        proc.wait(timeout=10)


def _xref_start() -> subprocess.Popen:
    shard_dir = (os.environ.get("KELVIN_SHARD_DIR", "").strip()
                 or str(_REPO / "web" / "public" / "kelvin"))
    if not list(Path(shard_dir).glob("*.kidx")):
        raise KelvinError(
            Reason.CONFIGURATION,
            f"no prebuilt shards in {shard_dir} -- cross_reference runs the web app's own "
            f"pipeline over them. Build them (web/scripts/build-kelvin-shards.sh) or point "
            f"KELVIN_SHARD_DIR at a directory holding <family>.kidx + <family>.ndjson.")
    proc = subprocess.Popen(
        ["node", str(Path(__file__).parent / "xref.mjs"), "--shards", shard_dir],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=None,
        text=True, bufsize=1)
    with _Deadline(proc, XREF_START_SECONDS) as deadline:
        hello = proc.stdout.readline()
    try:
        handshake = json.loads(hello) if hello else {}
    except ValueError:
        handshake = {}
    if deadline.expired or not handshake.get("ready"):
        _xref_kill(proc)
        if deadline.expired:
            raise KelvinRuntimeError(Reason.WORKER_TIMEOUT,
                                     f"the cross-reference worker did not start within "
                                     f"{XREF_START_SECONDS:g} s and was stopped")
        raise KelvinRuntimeError(Reason.WORKER_ERROR,
                                 "the cross-reference worker did not start (see its stderr above)")
    # The worker hashes its own source; we hash what is on disk. A disagreement means the
    # files changed while it was starting, and the worker we just got is not the one we
    # think we started.
    expected = _xref_source_fingerprint()
    if handshake.get("fingerprint") != expected:
        _xref_kill(proc)
        raise KelvinRuntimeError(
            Reason.WORKER_ERROR,
            f"the cross-reference worker reports source {handshake.get('fingerprint')!r} but "
            f"the files on disk hash to {expected!r} -- they changed mid-start; try again")
    return proc


def _xref_stop(proc: subprocess.Popen) -> None:
    proc.terminate()
    try:
        proc.wait(timeout=10)
    except subprocess.TimeoutExpired:               # pragma: no cover
        proc.kill()
        proc.wait()


def _xref_idle_seconds() -> float:
    """How long a worker may sit unused before it is stopped (KELVIN_XREF_IDLE_SECONDS, unset =
    600). A worker's WASM memory only grows — every family it ever cross-referenced stays loaded,
    ~2.6 GB for all of them — and ending the process is the only way to give it back."""
    raw = os.environ.get("KELVIN_XREF_IDLE_SECONDS", "").strip()
    if not raw:
        return 600.0
    value = float(raw)
    if not value > 0:
        raise KelvinError(Reason.CONFIGURATION,
                          f"KELVIN_XREF_IDLE_SECONDS must be a positive number of seconds, got {raw!r}")
    return value


XREF_IDLE_SECONDS = _xref_idle_seconds()


def _xref_max_families() -> int | None:
    """How many families one worker may hold before a request for another one gets a fresh
    worker (KELVIN_XREF_MAX_FAMILIES, unset = no limit). WASM memory cannot be handed back, so
    replacing the process is the only way to drop a family. The public server sets 1: crawlers
    walking the part pages' cross-reference links kept every family resident (~1 GB for
    capacitors alone) and the service died at its memory cap. A deployment that serves BOMs
    leaves it unset, so its families stay warm across lines."""
    raw = os.environ.get("KELVIN_XREF_MAX_FAMILIES", "").strip()
    if not raw:
        return None
    if not raw.isdigit() or int(raw) < 1:
        raise KelvinError(Reason.CONFIGURATION,
                          f"KELVIN_XREF_MAX_FAMILIES must be a whole number of families, at least 1, "
                          f"got {raw!r}")
    return int(raw)


XREF_MAX_FAMILIES = _xref_max_families()

# Families a worker holds after a request that may have opened all of them (a BOM). Under a memory
# budget it counts as all of them, so a budget smaller than that refuses BOMs (CONFIGURATION).
_ALL_FAMILIES = "*"


class _XrefWorker:
    """One Node worker and the queue in front of it."""

    def __init__(self, name: str, max_families: int | None = None, *,
                 reply_seconds: float = XREF_REPLY_SECONDS,
                 queue_seconds: float = XREF_QUEUE_SECONDS):
        self.name = name
        self.max_families = max_families
        self.reply_seconds = reply_seconds    # a request unanswered this long ends the process
        self.queue_seconds = queue_seconds    # an urgent caller waits this long for its turn
        self.families: set[str] = set()   # what the running process has loaded
        self.proc: subprocess.Popen | None = None
        self.fingerprint: str | None = None
        self._next_id = 0
        self._cv = threading.Condition()
        self._busy = False
        self._urgent = 0             # callers waiting that go ahead of background chunks
        self._last_used = time.monotonic()
        _memory.register(name, self._evict)

    def _acquire(self, urgent: bool, until: float) -> None:
        """Wait for the worker: an urgent caller up to `until`, a background one (nobody is
        waiting for that call to return) for as long as it takes."""
        with self._cv:
            if urgent:
                self._urgent += 1
            try:
                while (self._busy or (not urgent and self._urgent)
                       or _memory.must_yield(self.name)):
                    remaining = until - time.monotonic() if urgent else None
                    if remaining is not None and remaining <= 0:
                        raise KelvinError(
                            Reason.NOT_READY,
                            f"the {self.name} cross-reference worker has been busy with other "
                            f"requests for {self.queue_seconds:g} s; retry in a few seconds.")
                    self._cv.wait(_memory.poll(remaining))
            finally:
                if urgent:
                    self._urgent -= 1
            self._busy = True

    def _release(self) -> None:
        with self._cv:
            self._busy = False
            self._last_used = time.monotonic()
            _memory.call_ended(self.name)
            self._cv.notify_all()

    def _forget(self) -> None:
        """The process is gone, and with it every family it held."""
        self.families = set()
        _memory.release(self.name)

    def _evict(self) -> bool:
        """Stop the worker for another holder of the memory budget, if no request is using it.
        Callers queued behind the waiter (must_yield) start a new process afterwards."""
        with self._cv:
            if self._busy or self.proc is None:
                return False
            self._busy = True
            proc, self.proc = self.proc, None
            held = ", ".join(sorted(self.families))
        try:
            _xref_stop(proc)
            self._forget()
        finally:
            self._release()
        print(f"kelvin: stopped the idle {self.name} cross-reference worker (pid {proc.pid}, it "
              f"held {held}) to make room for another family", file=sys.stderr)
        return True

    def reap_if_idle(self, idle_seconds: float) -> bool:
        """Stop the worker if it has served nothing for `idle_seconds`; True when it did.

        The reaper takes the worker exactly as a request does (the `_busy` flag, under the same
        condition), so it never stops a process a request is using, and a request arriving
        meanwhile waits for the stop and then starts a fresh process through call()'s ordinary
        first-start path. A queued caller always wins: with anyone waiting it does nothing.
        """
        with self._cv:
            if (self._busy or self._urgent or self.proc is None or self.proc.poll() is not None
                    or time.monotonic() - self._last_used < idle_seconds):
                return False
            self._busy = True
            proc, self.proc = self.proc, None
        try:
            _xref_stop(proc)
            self._forget()
        finally:
            self._release()
        print(f"kelvin: stopped the idle {self.name} cross-reference worker (pid {proc.pid}, "
              f"unused for {idle_seconds:g} s); the next request starts a new one", file=sys.stderr)
        return True

    def _discard(self) -> None:
        proc, self.proc = self.proc, None
        _xref_kill(proc)
        self._forget()

    def call(self, request: dict, *, urgent: bool = True) -> dict:
        """One request/response round-trip, restarting the worker if it died. A request not
        answered within reply_seconds ends the process and fails with WORKER_TIMEOUT.

        The worker is also restarted when its SOURCE changes. Without that, a fix to xref.mjs
        or to the crossref pipeline it imports only lands whenever the worker next happens to
        die, and until then the tool keeps answering from the old code — correctly-shaped
        answers from superseded rules, which is the hardest kind of wrong to notice.
        """
        until = time.monotonic() + self.queue_seconds
        self._acquire(urgent, until)
        try:
            current = _xref_source_fingerprint()
            if self.proc is not None and self.proc.poll() is None and self.fingerprint != current:
                _xref_stop(self.proc)
                self.proc = None
            family = request.get("family") if request.get("op") == "crossref" else _ALL_FAMILIES
            if (self.proc is not None and self.proc.poll() is None and self.max_families is not None
                    and family not in self.families
                    and (family == _ALL_FAMILIES or _ALL_FAMILIES in self.families
                         or len(self.families) >= self.max_families)):
                _xref_stop(self.proc)
                self.proc = None
                print(f"kelvin: replaced the {self.name} cross-reference worker to load {family} "
                      f"(it held {', '.join(sorted(self.families))}; at most "
                      f"{self.max_families} per worker)", file=sys.stderr)
            if (self.proc is not None and self.proc.poll() is None and family not in self.families
                    and not _memory.grow(self.name, _xref_bytes({*self.families, family}))):
                _xref_stop(self.proc)              # both together pass the memory budget
                self.proc = None
            if self.proc is None or self.proc.poll() is not None:
                self.proc = None
                self._forget()                     # hold nothing while waiting for memory
                _memory.reserve(self.name, _xref_bytes({family}), until if urgent else None)
                try:
                    self.proc = _xref_start()
                except BaseException:
                    self._forget()
                    raise
                self.fingerprint = current
                _xref_reaper_start()
            self.families.add(family)
            self._next_id += 1
            request = {**request, "id": self._next_id}
            line, broken = "", None
            deadline = _Deadline(self.proc, self.reply_seconds)
            try:
                with deadline:
                    self.proc.stdin.write(json.dumps(request) + "\n")
                    self.proc.stdin.flush()
                    line = self.proc.stdout.readline()
            except (OSError, ValueError) as error:
                broken = error
            whole = line.endswith("\n")            # a process that dies mid-write leaves a part
            if deadline.expired or not whole:
                self._discard()
            if not whole and deadline.expired:
                raise KelvinRuntimeError(Reason.WORKER_TIMEOUT,
                                         f"the {self.name} cross-reference worker did not answer "
                                         f"within {self.reply_seconds:g} s and was stopped; the "
                                         f"next request starts a new one") from broken
            if not whole:
                raise KelvinRuntimeError(Reason.WORKER_ERROR,
                                         f"the {self.name} cross-reference worker died "
                                         f"mid-request") from broken
            try:
                reply = json.loads(line)
            except ValueError as error:
                self._discard()                   # what else it has written is unknown
                raise KelvinRuntimeError(Reason.WORKER_ERROR,
                                         f"the {self.name} cross-reference worker's answer is not "
                                         f"JSON") from error
        finally:
            self._release()
        if not reply.get("ok"):
            # The worker sets `reason` where it throws (xref.mjs); a reply without one is a
            # failure nobody classified, so it is a WORKER_ERROR, never a guess from the text.
            try:
                reason = Reason(reply.get("reason"))
            except ValueError:
                reason = Reason.WORKER_ERROR
            raise KelvinError(reason, reply.get("error") or "cross-reference failed",
                              reply.get("choices") or ())
        return reply["result"]


XREF_INTERACTIVE = _XrefWorker("interactive", XREF_MAX_FAMILIES)
XREF_BATCH = _XrefWorker("batch", XREF_MAX_FAMILIES, reply_seconds=XREF_BATCH_REPLY_SECONDS,
                         queue_seconds=XREF_BATCH_QUEUE_SECONDS)
XREF_WORKERS = (XREF_INTERACTIVE, XREF_BATCH)
_xref_reaper_lock = threading.Lock()
_xref_reaper_thread: threading.Thread | None = None


def _xref_reaper() -> None:
    period = min(60.0, XREF_IDLE_SECONDS / 4)
    while True:
        time.sleep(period)
        for worker in XREF_WORKERS:
            try:
                worker.reap_if_idle(XREF_IDLE_SECONDS)
            except Exception as error:                  # noqa: BLE001 — keep reaping the others
                print(f"kelvin: could not stop the idle {worker.name} cross-reference worker: "
                      f"{type(error).__name__}: {error}", file=sys.stderr)


def _xref_reaper_start() -> None:
    """Start the idle reaper once, when the first worker process starts."""
    global _xref_reaper_thread
    with _xref_reaper_lock:
        if _xref_reaper_thread is None:
            _xref_reaper_thread = threading.Thread(target=_xref_reaper, name="kelvin-xref-reaper",
                                                   daemon=True)
            _xref_reaper_thread.start()


def _xref(request: dict) -> dict:
    """A request on the interactive worker — single parts, answered in well under a second."""
    return XREF_INTERACTIVE.call(request)


# --- tools ------------------------------------------------------------------

def _require_in_schema(tool: str, *names: str) -> None:
    """Advertise `names` as required in a tool's input schema. For an argument that must keep a
    Python default only because an OPTIONAL one precedes it (part_details' family before mpn,
    kept in that order for every positional caller); the body refuses it missing with
    MISSING_ARGUMENT, so the advertised schema states what the tool really requires."""
    params = mcp._tool_manager.get_tool(tool).parameters
    params["required"] = sorted(set(params.get("required") or []) | set(names))


def _sync_tool(pool: Pool, **options):
    """@mcp.tool for a plain (sync) tool body: register it to run in a worker thread.

    FastMCP (mcp 1.27) calls a sync tool function directly ON the event loop. A cold shard
    load is 20 s and more, and for all of it the loop served nothing: not other tools, not
    tools/list, and not /health — so prod's health timer (two failures 20 s apart) restarted
    the service mid-call (2026-11-15 20:34 and 20:36). What FastMCP registers here is an async
    twin that hands the body to a thread of `pool`; the engine calls release the GIL (src/bindings.cpp),
    so the loop keeps answering while the thread works.

    The twin carries the body's name, docstring and signature (functools.wraps; FastMCP reads
    the schema through __wrapped__), so the advertised tool is unchanged. The module keeps the
    SYNC function under the tool's name, because api.py, smoke.py and the tests call it
    directly.
    """
    def register(fn):
        @functools.wraps(fn)
        async def off_loop(*args, **kwargs):
            return await pool.run(functools.partial(fn, *args, **kwargs))

        mcp.tool(**options)(off_loop)
        return fn
    return register


@_sync_tool(
    POOL_LIGHT,
    annotations=_READ_NOTES,
    title="List catalogue families",
    description=(
        "The component families in the catalogue (MOSFETs, diodes, capacitors, resistors, "
        "magnetics, controller ICs, IGBTs, BJTs, varistors, analog ICs, crystals / oscillators, "
        "connectors), what each holds, and whether recommend_parts and cross_reference cover it. "
        "Start here when the family of a part or question is unclear."
    ),
    structured_output=False,
)
def list_families() -> CallToolResult:
    """The catalogue's table of contents.

    Deliberately does NOT report part counts: the count lives in a family's index
    shard, and reading all twelve to answer "what is there?" would load ~800 MB
    for a question that never needed it. describe_family loads the one asked for.
    """
    families = []
    lines = []
    for name in kelvin.family_names():
        note, requires = FAMILY_NOTES.get(name, ("", []))
        families.append({"family": name, "holds": note,
                         "selector": name not in BROWSE_ONLY,
                         "crossReference": name in XREF_FAMILIES,
                         "requirementKeys": requires})
        lines.append(f"  {name}: {note}"
                     + ("" if name not in BROWSE_ONLY else "  [browse only]")
                     + ("" if name in XREF_FAMILIES else "  [no cross_reference]"))
    return _result(
        f"{len(families)} component families:\n" + "\n".join(lines)
        + "\n\ndescribe_family gives one family's part count and the exact fields it can be "
          "searched on.\n" + UNITS_NOTE,
        {"mode": "catalogue", "families": families, "units": UNITS_NOTE})


@_sync_tool(
    POOL_ENGINE,
    annotations=_READ_NOTES,
    title="Describe a family's query vocabulary",
    description=(
        "One family's exact vocabulary: the snake_case fields search_parts and spec_distribution "
        "filter, sort and bucket on (mosfet vds_rated, id_continuous, rds_on; capacitor "
        "capacitance, v_rated), and the camelCase requirement keys recommend_parts reads, which of "
        "them are required, and an example call. Call it before search_parts or recommend_parts "
        "on an unfamiliar family rather than guessing names."
    ),
    structured_output=False,
)
def describe_family(family: str) -> CallToolResult:
    """The browse vocabulary of one family.

    Args:
        family: 'capacitor', 'mosfet', 'magnetic', ... (see list_families).
    """
    notes: list[str] = []
    key = _family_noted(family, notes)
    fields = kelvin.family_fields(key)
    note, requires = FAMILY_NOTES.get(key, ("", []))
    page = _browse(key, {"limit": 0})
    drift = _catalogue_drift(key, page.get("rowCount"))
    required = _aliases.REQUIRED_REQUIREMENTS.get(key, [])
    required_opts = _aliases.REQUIRED_OPTIONS.get(key, [])
    example_req, example_opts = _aliases.REQUIREMENT_EXAMPLES[key]
    return _with_notes(_result(
        (f"WARNING: {drift}\n" if drift else "")
        + f"{key} — {note}, {page.get('rowCount'):,} parts.\n"
        f"search_parts / spec_distribution field names (snake_case):\n"
        f"  numeric (filter {{min,max}}, sort, distribution): {', '.join(fields['numeric'])}\n"
        f"  categorical (filter as a list of values, facetable): "
        f"{', '.join(fields['string'] + fields['list']) or '(none)'}\n"
        f"  boolean: {', '.join(fields['boolean']) or '(none)'}\n"
        f"  always available: mpn (substring match), manufacturer (list of names)\n"
        + (("recommend_parts requirement keys (camelCase, a different vocabulary): "
            + ", ".join(requires) + "\n"
            + ("  required: " + ", ".join(f"{k} ({unit})" for k, _, unit in required) + "\n"
               if required else "  required: none\n")
            + ("  required in options: " + ", ".join(f"{k} ({unit})" for k, _, unit in required_opts)
               + "\n" if required_opts else "")
            + f"  example: {_recommend_example(key, example_req, example_opts)}\n")
           if requires else "  no selector — this family is browse-only.\n")
        + UNITS_NOTE,
        # `string` and `list` fields are one thing to a caller — both are filtered with an
        # array of values and both are facetable — so the contract's `categorical` covers
        # them. The scalar/list distinction is an implementation detail of the shard.
        {"mode": "fields", "family": key,
         "fields": {"numeric": fields["numeric"],
                    "categorical": fields["string"] + fields["list"],
                    "boolean": fields["boolean"]},
         "requires": requires, "selector": key not in BROWSE_ONLY,
         "crossReference": key in XREF_FAMILIES,
         **({"caveat": drift} if drift else {}),
         "catalogueTotal": page.get("rowCount"), "units": UNITS_NOTE}), notes)


def _recommend_example(family: str, requirements: dict, options: dict) -> str:
    return (f"recommend_parts(family={json.dumps(family)}, requirements={json.dumps(requirements)}"
            + (f", options={json.dumps(options)}" if options else "") + ")")


@_sync_tool(
    POOL_ENGINE,
    annotations=_READ_NOTES,
    title="Search the parts catalogue",
    description=(
        "Parametric catalogue search over one family — 'what 100 V 20 A MOSFETs exist', "
        "'1 uF X7R MLCCs rated 50 V or more', 'parts whose MPN contains ...'. Filters: a numeric "
        "field as {\"min\": x, \"max\": y} in SI base units (100 V is 100, 4.7 uF is 4.7e-6), a "
        "categorical field as a list of values, a boolean as true/false, mpn as a substring, "
        "manufacturer as a list of names. Field names are the family's snake_case fields from "
        "describe_family (mosfet vds_rated, id_continuous, rds_on; capacitor capacitance, "
        "v_rated, dielectric_code). with_facets=true adds the values and ranges left to narrow on. "
        "Needs no design and no limit you have not chosen — the catalogue question, where "
        "recommend_parts is the ranking against a complete requirement."
    ),
    meta=UI_PICKER_META,
    structured_output=False,
)
def search_parts(family: str, filters: dict | None = None, sort: dict | None = None,
                 limit: int = 25, offset: int = 0, with_facets: bool = False) -> CallToolResult:
    """Parametric catalogue search.

    Args:
        family: 'capacitor', 'mosfet', 'magnetic', ... (see list_families).
        filters: {"<numeric field>": {"min": x, "max": y}, "<categorical field>": ["v1","v2"],
            "<boolean field>": true, "mpn": "substring", "manufacturer": ["Vishay"]}.
            Field names come from describe_family; an unknown one is an error, never ignored.
        sort: {"field": "<numeric field>|mpn|manufacturer|lineno", "dir": "asc"|"desc"}.
        with_facets: also return the value counts of every categorical field and the min/max of
            every numeric one, each counted over all the OTHER filters (so narrowing one facet
            never empties its own option list).
    """
    notes: list[str] = []
    key = _family_noted(family, notes)
    filters = _checked_filters(key, filters, notes)
    sort = _checked_sort(key, sort, notes)
    if int(offset) >= 2**31:                         # more than the engine's integers hold
        raise KelvinError(Reason.INVALID_VALUE, f"offset is too large ({key} has fewer parts)")
    query: dict = {"limit": max(0, min(int(limit), 200)), "offset": max(0, int(offset))}
    if PUBLIC_MODE and query["offset"] + query["limit"] > PUBLIC_MAX_WINDOW:
        raise KelvinError(
            Reason.PUBLIC_LIMIT,
            f"this public server returns at most the first {PUBLIC_MAX_WINDOW} matches of a "
            f"search (offset + limit); narrow the filters instead of paging. with_facets=true "
            f"shows which values and ranges are left to filter on, and spec_distribution shows "
            f"how a spec is spread.")
    if filters:
        query["filters"] = filters
    if sort:
        query["sort"] = sort
    if with_facets:
        query["withFacets"] = True
        query["facetTop"] = 25
    page = _browse(key, query)
    numeric = kelvin.family_fields(key)["numeric"]
    rows = page.get("rows") or []
    shown = f"{len(rows)} shown" if len(rows) < page["total"] else "all shown"
    summary = (f"{page['total']:,} {key}(s) match ({shown}, from {page['rowCount']:,} in the "
               f"catalogue):\n" + "\n".join(_row_digest(r, numeric) for r in rows[:40]))
    if not rows:
        summary = (f"No {key} matches those filters (the family holds {page['rowCount']:,} "
                   f"parts). A part whose record does not state a field you filtered on is "
                   f"excluded by that filter — widen it, or drop it and read the facet counts.")
    if with_facets:
        # The result contract has no field for facet counts, so they are reported in full
        # HERE rather than quietly dropped: the values and their counts are the whole point
        # of asking for them, and a reader who cannot see them cannot narrow the search.
        for name, facet in sorted((page.get("facets") or {}).items()):
            values = facet.get("values") or []
            if not values:
                continue
            unstated = sum(n for v, n in values if v in (None, ""))
            stated = [(v, n) for v, n in values if v not in (None, "")]
            shown_values = 7 if unstated else 8
            summary += (f"\n{name}: "
                        # An empty value is "the record does not state this field", and it is
                        # frequently the LARGEST bucket — printed as it is, it reads as a value
                        # one could filter on.
                        + ", ".join(([f"not stated ({unstated:,})"] if unstated else [])
                                    + [f"{v} ({n:,})" for v, n in stated[:shown_values]])
                        + (f", +{len(stated) - shown_values} more"
                           if len(stated) > shown_values else "")
                        + (f" [{facet['omitted']:,} rarer values omitted]"
                           if facet.get("omitted") else ""))
    return _with_notes(_result(summary, _no_nulls({
        "mode": "search",
        "family": key,
        "candidates": [_row_candidate(r) for r in rows],
        "total": page.get("total"),                 # matched this query
        "catalogueTotal": page.get("rowCount"),     # the family's size — a different fact
        "shown": len(rows),
        "filters": filters or None,                 # as applied: field names after any alias
        "facets": _facets(page) or None,
    })), notes)


# --- the family of an MPN, from the exact-MPN part indexes ------------------------------------
# "Find a replacement for IRF540N" rarely comes with a family, and a required `family` failed
# those calls before any lookup. The part index sitemaps.py writes per family (mmapped, a lookup
# touches a few pages) answers "which families hold this exact MPN" without loading any shard.
# Exact matches only, and every resolution is reported; a substring or an orderable code still
# needs the family, because only the family's shard can search those.

def _families_holding(mpn: str) -> list[str]:
    found = []
    for fam in kelvin.family_names():
        try:
            rows = _part_index(fam).lookup(mpn)
        except _sitemaps.PartIndexError as error:
            raise KelvinError(Reason.INDEX_UNAVAILABLE,
                              f"name the family: this server cannot look a part number up across "
                              f"families ({error})") from error
        if rows:
            found.append(fam)
    return found


def _family_for_mpn(family, mpn, tool: str, notes: list[str]) -> str:
    if isinstance(family, str) and family.strip():
        return _family_noted(family, notes)
    if not isinstance(mpn, str) or not mpn.strip():
        raise KelvinError(Reason.MISSING_ARGUMENT,
                          f"{tool} needs `mpn`, e.g. {tool}(mpn=\"IRF540N\")")
    fams = _families_holding(mpn.strip())
    if not fams:
        raise KelvinError(
            Reason.NOT_FOUND,
            f"no part numbered exactly {mpn!r} in any family (exact match, case ignored). A "
            f"partial number or an orderable code needs the family — {tool}(family=\"capacitor\", "
            f"mpn={mpn!r}) matches substrings within it; list_families names the families.")
    if len(fams) > 1:
        raise KelvinError(
            Reason.AMBIGUOUS,
            f"{mpn!r} is a part number in {' and '.join(fams)}: name the family, e.g. "
            f"{tool}(family={fams[0]!r}, mpn={mpn!r})")
    notes.append(f"family {fams[0]!r} found from the exact part number {mpn.strip()!r}")
    return fams[0]


def _elsewhere_hint(key: str, mpn: str) -> str:
    """For a NOT_FOUND: the other families that hold this exact MPN. Only a hint — when the
    part indexes cannot answer, the hint is left out and the NOT_FOUND stands on its own."""
    try:
        others = [f for f in _families_holding(mpn.strip()) if f != key]
    except KelvinError:
        return ""
    return (f" It IS in {' and '.join(others)}: call again with family={others[0]!r}."
            if others else "")


# How a part_details exact hit identified its row (the candidate's `_match`). An enum, so a
# caller branches on it and never on the text.
MATCH_MPN = "mpn"
MATCH_ORDER_CODE = "orderCode"


def _exact_hits(rows: list[dict], wanted: str) -> list[dict]:
    """The rows `wanted` names exactly: by MPN, or by one of the orderable codes the maker lists
    under the part (shard v28 orderCodes). Case is ignored; punctuation is not, because a hyphen
    can be identity (LM324N is an orderable code of LM324, LM324-N another device).

    Every row that claims the key is returned: an MPN hit does not outrank a code hit, and two
    parts listing the same code stay two answers (ambiguous, never one picked). Each hit is
    tagged `matchedBy` (MATCH_MPN / MATCH_ORDER_CODE) and, for a code, `matchedOrderCode`, the
    code as printed."""
    want = wanted.strip().lower()
    hits = []
    for r in rows:
        if (r.get("mpn") or "").lower() == want:
            hits.append({**r, "matchedBy": MATCH_MPN})
            continue
        code = next((c for c in r.get("orderCodes") or [] if c.lower() == want), None)
        if code is not None:
            hits.append({**r, "matchedBy": MATCH_ORDER_CODE, "matchedOrderCode": code})
    return hits


def _fold_maker(name: str | None) -> str:
    """A maker name for comparing: case and accents ignored ("wurth" is "Würth"), everything else
    kept, so a name in another script never folds to nothing. foldMaker in xref.mjs is the same."""
    text = unicodedata.normalize("NFKD", name or "")
    return "".join(c for c in text if not unicodedata.combining(c)).lower().strip()


_EXACT_LIMIT = 1000        # the engine's page cap; no part number is shared by that many rows
_ALL_FACETS = 1_000_000    # every distinct maker: a facet cut short would hide one


def _exact_rows(key: str, mpn: str) -> list[dict]:
    """Every row `mpn` names exactly, asked of the engine (`mpnExact`: MPN or orderable code) and
    not picked out of a page of substring hits: BC847 has a hundred longer part numbers before
    it (ABT #3927)."""
    page = _browse(key, {"filters": {"mpnExact": mpn}, "limit": _EXACT_LIMIT,
                         "sort": {"field": "lineno", "dir": "asc"}})
    hits = _exact_hits(page["rows"], mpn)
    if len(hits) != page["total"]:
        raise KelvinRuntimeError(
            Reason.DATA_ERROR, f"the engine counts {page['total']} {key} row(s) numbered exactly "
                               f"{mpn!r} and {len(hits)} could be read")
    return hits


def _partial_rows(key: str, mpn: str, manufacturer: str | None) -> tuple[list[dict], int, int]:
    """(first rows, total, total before the maker filter) of the parts whose MPN contains `mpn`.
    The maker is filtered by the engine, over every hit and not over the first page."""
    query = {"filters": {"mpn": mpn}, "limit": 50, "sort": {"field": "lineno", "dir": "asc"}}
    if not manufacturer:
        page = _browse(key, query)
        return page["rows"], page["total"], page["total"]
    page = _browse(key, {"filters": {"mpn": mpn}, "limit": 0, "withFacets": True,
                         "facetTop": _ALL_FACETS})
    want = _fold_maker(manufacturer)
    names = [n for n, _ in page["facets"]["manufacturer"]["values"] if want in _fold_maker(n)]
    if not names:
        return [], 0, page["total"]
    query["filters"]["manufacturer"] = names
    named = _browse(key, query)
    return named["rows"], named["total"], page["total"]


@_sync_tool(
    POOL_ENGINE,
    annotations=_READ_NOTES,
    title="Look up one part",
    description=(
        "One part by MPN, or by an orderable code its maker lists under it (the base part "
        "comes back with the code that matched): its extracted specs and, optionally, the full "
        "TAS catalogue record behind them (datasheet URL, lifecycle status, mechanical drawing, "
        "provenance). The family may be left out for an exact part number — it is found from the "
        "number and the result says so; a partial number or an orderable code needs the family."
    ),
    structured_output=False,
)
def part_details(family: str | None = None, mpn: str = "", manufacturer: str | None = None,
                 include_record: bool = True) -> CallToolResult:
    """One part, by MPN.

    Args:
        family: 'capacitor', 'mosfet', 'magnetic', ... (see list_families). Optional for an
            exact MPN: left out, the family is found from the exact part number (and the
            result says so). A partial MPN or an orderable code needs it.
        mpn: the manufacturer part number, or one of the orderable codes the maker lists
            under it (substring match; an exact hit on an MPN or a code wins).
        manufacturer: needed only when two vendors ship the same MPN string.
        include_record: include the raw TAS record, not just the extracted specs.
    """
    notes: list[str] = []
    key = _family_for_mpn(family, mpn, "part_details", notes)
    if not isinstance(mpn, str) or not mpn.strip():
        raise KelvinError(Reason.MISSING_ARGUMENT,
                          f"part_details needs `mpn`, e.g. part_details(family={key!r}, "
                          f"mpn=\"IRF540N\")")
    mpn = mpn.strip()
    exact = _exact_rows(key, mpn)
    if exact:
        rows = exact
        if manufacturer:
            want = _fold_maker(manufacturer)
            rows = [r for r in exact if want in _fold_maker(r.get("manufacturer"))]
            if not rows:
                # Never a longer MPN of the named maker instead: the number exists, elsewhere.
                makers = sorted({r.get("manufacturer") or "(maker not stated)" for r in exact})
                raise KelvinError(
                    Reason.NOT_FOUND,
                    f"no {key} numbered exactly {mpn!r} from a manufacturer matching "
                    f"{manufacturer!r}: that part number is in the catalogue from "
                    f"{', '.join(makers)}")
        total = len(rows)
    else:
        rows, total, before = _partial_rows(key, mpn, manufacturer)
        if not rows:
            raise KelvinError(
                Reason.NOT_FOUND,
                f"no {key} whose MPN contains {mpn!r}"
                + (f" from a manufacturer matching {manufacturer!r}" if manufacturer else "")
                + f" ({before} row(s) matched the MPN before any manufacturer filter)."
                + (_elsewhere_hint(key, mpn) if not before else "")
                + (" A packaging or reel suffix the catalogue does not list stops a match: try "
                   "the part number's stem." if not before else ""))
    if total > 1:
        # An ambiguous MPN is a short search, not a broken lookup — so it comes back as one,
        # with the same candidate type, instead of a bespoke {ambiguous: true} shape the
        # caller would have to learn. Every exact hit is listed: a maker left out would read as
        # one that does not ship the part.
        listed = rows if exact else rows[:15]
        listing = "\n".join(f"  {r['mpn']} — {r['manufacturer']}"
                            + (f" (orderable code {r['matchedOrderCode']})"
                               if r.get("matchedOrderCode") else "")
                            for r in listed)
        return _with_notes(_result(
            (f"{total} {key}s are numbered exactly {mpn!r} — name the manufacturer:\n" if exact
             else f"{total} {key}s match {mpn!r} — name the exact MPN (or the manufacturer):\n")
            + listing,
            {"mode": "search", "family": key,
             "candidates": [_row_candidate(r) for r in listed],
             "total": total, "shown": len(listed)}), notes)

    row = rows[0]
    numeric = kelvin.family_fields(key)["numeric"]
    record = (_eng_handle().fetch_record(key, row["srcOffset"], row["srcLength"])
              if include_record else None)
    part = _row_candidate(row)
    if record is not None:
        part["record"] = record
    payload = {"mode": "details", "family": key, "part": part}
    specs = "\n".join(f"  {n}: {_eng(row.get(n))}" for n in numeric if row.get(n) is not None)
    cats = ", ".join(f"{n}={row[n]}" for n in kelvin.family_fields(key)["string"] if row.get(n))
    return _with_notes(_result(
        f"{row['mpn']} ({row['manufacturer']}) — {key}"
        + (f" (orderable code {row['matchedOrderCode']})" if row.get("matchedOrderCode") else "")
        + f"\n{specs}"
        + (f"\n  {cats}" if cats else "")
        + (f"\n  case {row.get('caseCode')}" if row.get("caseCode") else "")
        + ("\n(the full TAS record is in the structured output)" if include_record else ""),
        payload), notes)


def _watts(w) -> str:
    return f"{w * 1e3:.3g} mW" if w < 1 else f"{w:.3g} W"


def _mosfet_extras(c: dict) -> str:
    """One text segment per MOSFET extra: operating-point loss (each term or UNVERIFIED),
    gross over-rating, board area and price — what the structured fields carry."""
    out = ""
    loss = c.get("loss")
    if loss:
        terms = []
        for k, label in (("conduction", "cond"), ("switching", "sw"), ("gateDrive", "gate"),
                         ("coss", "Coss")):
            t = (loss.get("terms") or {}).get(k) or {}
            terms.append(f"{label} {_watts(t['watts'])}" if t.get("watts") is not None
                         else f"{label} UNVERIFIED ({'; '.join(t.get('missing') or [])})")
        total = (f"total {_watts(loss['total'])}" if loss.get("total") is not None
                 else f"total >= {_watts(loss.get('computedSum') or 0)} (incomplete)")
        out += f" | loss {total}: " + ", ".join(terms)
    over = (c.get("overRating") or {}).get("axes") or []
    if over:
        out += f" | over-rated {'/'.join(over)} (>3x the requirement)"
    area = c.get("boardArea")
    if area:
        out += (f" | board {area['mm2']:.1f} mm2" if area.get("mm2") is not None
                else " | board area not stated")
    price = c.get("price")
    if price:
        q = (price.get("quotes") or [None])[0]
        out += (f" | unit cost {q['unitCost']:.2f} {q['currency']} ({q['distributor']}; price at "
                f"quantity not stated)" if q else " | price not stated")
    return out


def _capacitor_extras(c: dict) -> str:
    """One text segment per capacitor extra (owner 2026-11-14): the operating-point ESR loss (or
    UNVERIFIED with what is missing), Ceff, the ripple voltage against its limit, the
    ripple-current rating at the operating point, over-rating, board area, volume and price."""
    out = ""
    loss = c.get("loss")
    if loss:
        t = (loss.get("terms") or {}).get("esrLoss") or {}
        out += (f" | ESR loss {'<= ' if t.get('upperBound') else ''}{_watts(t['watts'])}"
                if t.get("watts") is not None
                else f" | ESR loss UNVERIFIED ({'; '.join(t.get('missing') or [])})")
        out += f" at I_ripple {loss.get('rippleCurrent', 0):.3g} A"
        ch = loss.get("checks") or {}
        ce = ch.get("effectiveCapacitance") or {}
        out += (f" | Ceff {ce['farads'] * 1e6:.3g} uF" if ce.get("farads") is not None
                else f" | Ceff UNVERIFIED ({'; '.join(ce.get('missing') or [])})")
        rv = ch.get("rippleVoltage")
        if rv is not None:
            if rv.get("volts") is not None:
                out += f" | ripple {rv['volts'] * 1e3:.3g} mV"
                if rv.get("limit") is not None:
                    out += (f" OVER the {rv['limit'] * 1e3:.3g} mV limit" if rv.get("overLimit")
                            else f" (limit {rv['limit'] * 1e3:.3g} mV)")
            else:
                out += f" | ripple UNVERIFIED ({'; '.join(rv.get('missing') or [])})"
        rr = ch.get("rippleCurrentRating") or {}
        if rr.get("amperes") is not None:
            out += (f" | ripple rating {rr['amperes']:.3g} A at the operating point"
                    + ("" if rr.get("meets") else f" BELOW the {rr.get('needed', 0):.3g} A needed"))
        else:
            out += f" | ripple rating UNVERIFIED ({'; '.join(rr.get('missing') or [])})"
    over = (c.get("overRating") or {}).get("axes") or []
    if over:
        out += f" | over-rated {'/'.join(over)} (>3x the requirement)"
    area = c.get("boardArea")
    if area:
        out += (f" | board {area['mm2']:.1f} mm2" if area.get("mm2") is not None
                else " | board area not stated")
    vol = c.get("volume")
    if vol:
        out += (f" | volume {vol['mm3']:.0f} mm3" if vol.get("mm3") is not None
                else " | volume not stated")
    price = c.get("price")
    if price:
        q = (price.get("quotes") or [None])[0]
        out += (f" | unit cost {q['unitCost']:.2f} {q['currency']} ({q['distributor']}; price at "
                f"quantity not stated)" if q else " | price not stated")
    return out


def _diode_extras(c: dict) -> str:
    """The diode's operating-point loss segment (conduction, switching, leakage: each in watts
    or UNVERIFIED with what is missing), then the over-rating, board area and price segments
    exactly as _mosfet_extras writes them."""
    out = ""
    loss = c.get("loss")
    if loss:
        terms = []
        for k, label in (("conduction", "cond"), ("switching", "sw"), ("leakage", "leak")):
            t = (loss.get("terms") or {}).get(k) or {}
            terms.append(f"{label} {_watts(t['watts'])}" if t.get("watts") is not None
                         else f"{label} UNVERIFIED ({'; '.join(t.get('missing') or [])})")
        total = (f"total {_watts(loss['total'])}" if loss.get("total") is not None
                 else f"total >= {_watts(loss.get('computedSum') or 0)} (incomplete)")
        out += f" | loss {total}: " + ", ".join(terms)
    return out + _mosfet_extras({k: v for k, v in c.items() if k != "loss"})


def _magnetic_extras(c: dict) -> str:
    """One text segment per magnetic operating-point extra (owner 2026-11-14): the derived
    L at Ipk / ripple / Ipk / Irms, the DCR and core-loss terms (or UNVERIFIED), the
    saturation and thermal checks, over-rating, board area and price."""
    out = ""
    loss = c.get("loss")
    if loss:
        out += f" | {loss.get('conductionMode', '?').upper()}"
        out += (f" | L@Ipk {loss['inductanceAtPeak'] * 1e6:.4g} uH, dI {loss['ripplePeakToPeak']:.3g} A"
                f", Ipk {loss['peakCurrent']:.3g} A, Irms {loss['rmsCurrent']:.3g} A")
        terms = []
        for k, label in (("dcr", "DCR"), ("coreLoss", "core")):
            t = (loss.get("terms") or {}).get(k) or {}
            terms.append(f"{label} {_watts(t['watts'])}" if t.get("watts") is not None
                         else f"{label} UNVERIFIED ({'; '.join(t.get('missing') or [])})")
        total = (f"total {_watts(loss['total'])}" if loss.get("total") is not None
                 else f"total >= {_watts(loss.get('computedSum') or 0)} (incomplete)")
        out += f" | loss {total}: " + ", ".join(terms)
        checks = []
        for k in ("inductance", "saturation", "thermal"):
            ch = (loss.get("checks") or {}).get(k) or {}
            checks.append(f"{k} {ch.get('status')}" if ch.get("status") != "unverified"
                          else f"{k} UNVERIFIED ({'; '.join(ch.get('missing') or [])})")
        out += " | " + ", ".join(checks)
    over = (c.get("overRating") or {}).get("axes") or []
    cur = [a for a in over if a != "inductance"]
    if cur:
        out += f" | over-rated {'/'.join(cur)} (>3x the operating point's need; flag only)"
    if "inductance" in over:
        out += " | over-sized L (>2x the required; flag only)"
    area = c.get("boardArea")
    if area:
        out += (f" | board {area['mm2']:.1f} mm2" if area.get("mm2") is not None
                else " | board area not stated")
    # Volume has equal billing with the board area (owner 2026-11-14).
    vol = c.get("volume")
    if vol:
        out += (f" | volume {vol['mm3']:.0f} mm3" if vol.get("mm3") is not None
                else " | volume not stated")
    price = c.get("price")
    if price:
        q = (price.get("quotes") or [None])[0]
        out += (f" | unit cost {q['unitCost']:.2f} {q['currency']} ({q['distributor']}; price at "
                f"quantity not stated)" if q else " | price not stated")
    return out


def _spec_extras(c: dict) -> str:
    """Timing / analog candidate: the requirements its record does not state (UNVERIFIED, the
    first ranking key) and its board area."""
    out = ""
    unverified = c.get("unverified") or []
    if unverified:
        out += f" | UNVERIFIED: {', '.join(unverified)}"
    flags = c.get("flags") or []
    if "programmable" in flags:
        out += " | PROGRAMMABLE: order or program it for the asked frequency"
    for o in c.get("overRated") or []:
        out += f" | over-rated {o['key']} {o['ratio']:.1f}x (flag only)"
    area = c.get("boardArea")
    if area:
        out += (f" | board {area['mm2']:.1f} mm2" if area.get("mm2") is not None
                else " | board area not stated")
    return out


@_sync_tool(
    POOL_ENGINE,
    annotations=_READ_NOTES,
    title="Recommend parts for a requirement",
    description=(
        "Kelvin's deterministic selector: rank real parts against a complete requirement block "
        "and return the candidates with the margins that ranked them (no LLM judgement, "
        "reproducible; the selector Kirchhoff and Heaviside use). `requirements` takes camelCase "
        "designRequirements keys in SI base units — not search_parts' field names — and every key "
        "the family requires must be given; nothing is defaulted. Required: "
        + "; ".join(f"{fam} " + ", ".join(k for k, _, _ in keys)
                    for fam, keys in _aliases.REQUIRED_REQUIREMENTS.items() if keys)
        + "; controller options.topology, options.inputVoltage, options.switchingFrequency; "
        "magnetic and connector require none (magnetic ranks on magnetizingInductance, connector "
        "on positions / minimumCurrentPerContact). describe_family shows each family's keys with "
        "an example. To see what exists without fixing every limit (e.g. a MOSFET with no "
        "on-resistance limit in mind), use search_parts instead."
    ),
    meta=UI_PICKER_META,
    structured_output=False,
)
def recommend_parts(family: str, requirements: dict, options: dict | None = None,
                    max_results: int = 12, include_envelope: bool = False) -> CallToolResult:
    """Ranked candidates for one component requirement.

    Args:
        requirements: that family's designRequirements block, SI units. The keys each family
            reads are listed by describe_family (e.g. mosfet: ratedDrainSourceVoltage,
            ratedContinuousDrainCurrent, maximumOnResistance). A key the family's selector does
            not read is refused, never ignored, so a limit cannot silently drop out (besides the
            labels name, role and deviceType). resistor: tolerance (fraction) is a limit only
            when given; powerRating (W) rejects a part whose stated rating is lower or whose
            record states none. The resistor value window is a fixed ranking policy: parts
            within 20 % of the nominal resistance are candidates, nearest first (pass
            options.maxValueDeviation for a tighter window); it is a matching window, not a
            stand-in for a missing limit. diode maximumForwardVoltage (V, at
            ratedForwardCurrent): a part passes only when its stated Vf is at or under the limit
            at a test current at or above ratedForwardCurrent (Vf rises with current); a part
            stating no Vf, or no test current, or one on another basis, is rejected under its
            own bucket (vf_unstated, vf_basis_unstated, vf_basis_mismatch). diode
            maximumReverseRecoveryTime (s), capacitor maximumEsr (ohm, compared as stated) and
            mosfet maximumJunctionTemperature (degC, against the part's stated Tj max) reject a
            part over the limit, and one whose record states no value (trr_unstated,
            esr_unstated, tj_max_unstated).
        options: selector options — tiebreaker, excludeDiscontinued (default true, every
            family that takes it: a stated non-production lifecycle status drops a part; a
            record stating none is kept, "status" joins its unverified list with a 'status not
            stated' note, and it counts one more UNVERIFIED item. The UNVERIFIED count is the
            FIRST sort key, so a status-less part ranks after the parts that state production,
            whatever its other merits),
            manufacturerAllowlist,
            maxManufacturerFraction, switchingFrequency, and per-family extras (mosfet qgMax /
            technologyAllowed, diode qrrMax, capacitor capacitanceMin|Max, resistor
            maxValueDeviation|maxTolerance, controller topology + inputVoltage +
            switchingFrequency, magnetic peakCurrent|rmsCurrent).
            controller options.selector 'gateDriver' (Shannon D23) selects gate drivers instead,
            from requirements (all optional; a part whose record does not state a filtered
            field is excluded, never read as 0): channelConfiguration (singleLow, singleHigh,
            dualLow, dualHigh, halfBridge; string or list, any of), isolated (bool),
            minimumIsolationClass (functional < basic = supplementary < double = reinforced),
            minimumIsolationWithstandVoltageRms, minimumIsolationWorkingVoltage (V peak),
            minimumIsolationWorkingVoltageRms (V),
            minimumSourceCurrentPeak, minimumSinkCurrentPeak (A), gateDriveRail {high, low} (V
            vs the switch source, low <= 0: covered by the stated driveVoltage range; a negative
            low needs a stated negativeBiasMin, or an isolated part whose output return sits on
            the negative rail, then high - low must lie in the range), minimumChannelCount,
            maximumPropagationDelay (s), outputLevelsKind, outputKind. Order: lifecycle status
            stated first, then USD unit cost (priced first, cheapest first), then part number.
            No tiebreaker option.
            mosfet lossOperatingPoint {position: 'buckHighSide', inputVoltage, outputCurrent,
            switchingFrequency, dutyCycle | outputVoltage, inductorRippleCurrent?,
            gateDriveVoltage?, gateDriveCurrent?, junctionTemperature?} ranks by the switch loss
            at that point (tiebreaker lowest_operating_point_loss): conduction, switching, gate
            drive and Coss terms from datasheet values only, each with its basis; a term whose
            input is missing is UNVERIFIED (never estimated) and ranks after complete ones; a
            board area that cannot be determined counts one more UNVERIFIED item (mosfet and
            diode alike).
            mosfet priceQuantity: the quantity the price is asked at. Every mosfet candidate
            carries ratings, overRating (Vds/Id > 3x the requirement: noted; ranked lower except
            under lowest_operating_point_loss and the Vds/Id margin rankings),
            boardArea {mm2, basis} and price {quantity, atQuantity (the headline unit
            price, null unless atQuantityOutcome is tierFound), currency, atQuantityDistributor,
            atQuantityTier, atQuantityOutcome, quotes (unit costs, no quantity), breaks (each
            distributor's tiers and its own outcome at the quantity), basis}.
            capacitor lossOperatingPoint {position: 'buckOutput' | 'buckInput', inputVoltage,
            outputVoltage, outputCurrent, switchingFrequency, inductorRippleCurrent (buckOutput),
            maxRippleVoltage?, ambientTemperature?} ranks by the ESR loss
            I_ripple^2 * ESR(fs) (tiebreaker lowest_operating_point_loss; I_ripple = dIpp/sqrt(12)
            at the output, Iout*sqrt(D(1-D)) at the input), ESR off the record's ESR(f) curve or
            the stated ESR with its frequency named (a stated ESR with no frequency is
            ignored); a record with no ESR read gets
            ESR = tan(delta)/(2*pi*f*C) at tan(delta)'s own frequency, an upper bound at fs
            (labelled <=; no stated frequency, or fs below it: UNVERIFIED). Checks: effective capacitance at
            the DC voltage (DC-bias curve; a class-II ceramic without one is UNVERIFIED, never
            derated by a guessed factor), ripple voltage (output dIpp*ESR + dIpp/(8*fs*Ceff);
            input Iout*D*(1-D)/(fs*Ceff) + Iout*ESR) and the ripple-current rating moved to fs /
            the ambient on the record's own tables (never extrapolated; stated at or above the
            ambient with no temperature table: a conservative lower bound). Order: UNVERIFIED
            count (a board area or volume that cannot be determined counts one more, as in every
            family's operating-point ranking), then over the ripple-voltage limit OR under the
            ripple-current rating (ranked after those that pass, still listed), then a rated
            voltage > 3x the need (capacitor size and cost scale with voltage), then the loss.
            Every capacitor candidate carries ratings, overRating (rated voltage > 3x the need),
            boardArea, volume {mm3, basis} and price.
            diode lossOperatingPoint {position: 'buckFreewheel', inputVoltage, outputCurrent,
            switchingFrequency, dutyCycle | outputVoltage, inductorRippleCurrent?,
            junctionTemperature?} ranks by the freewheel diode's loss at that point (tiebreaker
            lowest_operating_point_loss): conduction (Vf at the current it conducts x If(avg)),
            switching (Qrr*Vin*fs for PN / fast recovery; 1/2*Qc*Vin*fs for Schottky / SiC with
            Qc from the Cj(Vr) curve) and leakage (Ir*Vin*D), each with its basis; a missing
            input is UNVERIFIED, never estimated. diode priceQuantity as for mosfet. Every diode
            candidate carries ratings, overRating (Vrrm/If(avg) > 3x the requirement: noted;
            ranked lower except under lowest_operating_point_loss and the Vrrm/If margin
            rankings), boardArea and price.
            magnetic lossOperatingPoint {position: 'buckInductor', conductionMode: 'ccm' | 'dcm' |
            'crm' (required, no default), inputVoltage, outputVoltage, outputCurrent,
            ambientTemperature?; ccm: switchingFrequency and the required inductance
            (requirements.magnetizingInductance, nominal >= it); dcm: switchingFrequency and
            minimumInputVoltage (the part's nominal x (1 + tol+) must not exceed 0.9 x L_crit,
            L_crit = Vout*(1 - Vout/Vin_min)/(2*Iout*fs), the CCM/DCM boundary at full load; the
            requested L is no floor, its distance is a note); crm: minimumInductance and
            maximumInductance (the tolerance band must lie inside; no switchingFrequency)} ranks
            power inductors by loss at that point (tiebreaker lowest_operating_point_loss). The
            waveform uses the part's tolerance-minimum L, read at Ipk off its L(I) curve at the
            ambient (else at 20/25 degC or unstated) when it has one. Saturation: the current at
            a 20 % L drop (that L(I) curve decides when present, else the stated Isat points at
            the ambient, else at 20/25 degC or unstated, interpolated, never extrapolated) must
            exceed Ipk. Thermal: the rated current at a 40 K rise (from the record's
            rated-current points per rise) must cover Irms. Both are hard gates; a check the
            record cannot settle is UNVERIFIED and ranks after, as does a part whose board area
            or volume is not stated (one more UNVERIFIED item). The DCR loss Irms^2*DCR orders;
            core loss is UNVERIFIED (no catalogue model; not counted in the order). Each
            candidate carries ratings, overRating (Isat or rated current > 3x the need; ccm: L
            above 2x the required: flag only), boardArea, volume and price.
            timing requirements: frequency (Hz) and maximumFrequencyDeviation (fraction; 0 =
            exact) are required — a part must state a frequency within that deviation; a
            programmable blank stating only a range matches when the range contains the
            frequency (flag 'programmable': it must be ordered or programmed for it). Optional:
            maximumFrequencyTolerance / maximumFrequencyStability (fractions, 20 ppm = 20e-6;
            an oscillator stating only an all-inclusive stability is judged on it against the
            tolerance limit), loadCapacitance (F, equal; asks for a crystal, so oscillators
            are rejected), supplyVoltage (V, inside the part's supply range; asks for an
            oscillator, so passive crystals / resonators are rejected),
            minimumOperatingTemperature / maximumOperatingTemperature (degC, covered by the
            part's range), maximumLength + maximumWidth (m, together, rotation-free),
            maximumHeight (m), technology, outputType (exact). analog requirements: deviceType
            (required: operationalAmplifier, comparator, instrumentationAmplifier,
            programmableGainAmplifier, differenceAmplifier, buffer, multiplier, adc, dac,
            analogSwitch, multiplexer) and per type numberOfChannels (exact), supplyVoltage,
            maximumInputOffsetVoltage, maximumInputBiasCurrent, minimumGainBandwidthProduct,
            minimumSlewRate, minimumCommonModeRejectionRatio (dB), minimumResolution (bits),
            minimumSampleRate, maximumOnResistance, architecture, inputStage; a key that does not
            apply to the type is refused. For both: a value the record states and fails rejects
            the part; one it does not state passes UNVERIFIED and ranks after every part with
            fewer UNVERIFIED items (a size that cannot be determined counts one more, and so
            does a lifecycle status the record does not state; only a stated non-production
            status drops a part). Then timing: nearest frequency, tightest stated stability,
            smallest board area; analog: the type's key figure (op-amp / comparator / in-amp /
            PGA lowest |Vos|, ADC highest sample rate, DAC highest resolution, switch / mux
            lowest on-resistance; not stated sorts last), smallest board area; then file
            order. An analog GBW, slew rate or sample rate more than 3x the requirement is
            flagged overRated (no effect on order). Each candidate carries checks [{key,
            verdict, required, stated}], unverified, flags, notes and boardArea. No
            tiebreaker option.
        include_envelope: attach each candidate's full datasheet record (large).
    """
    notes: list[str] = []
    key = _family_noted(family, notes)
    if key in BROWSE_ONLY:
        raise KelvinError(
            Reason.NOT_SUPPORTED,
            f"'{key}' has no selector — it is a browse-only family (no requirements emitter "
            f"exists for it yet). Use search_parts.")
    requirements = _checked_requirements(key, requirements, options, notes)
    opts = dict(options or {})
    opts["maxCandidates"] = max(1, min(int(max_results), 50))
    opts["includeEnvelope"] = bool(include_envelope)
    try:
        result = _select(key, requirements, opts)
    except kelvin.NoCandidates as error:
        # The rejection histogram is the answer to "why nothing?" — it says which gate did the
        # rejecting, so the caller can relax THAT one instead of guessing.
        detail = json.loads(str(error).split("\n")[0]) if str(error).startswith("{") else {}
        buckets = detail.get("rejections") or {}
        raise KelvinError(
            Reason.NO_CANDIDATES,
            f"no {key} satisfies those requirements "
            f"({detail.get('totalRowsConsidered', '?')} parts considered). Rejections by gate: "
            + (", ".join(f"{k}={v}" for k, v in sorted(buckets.items(), key=lambda kv: -kv[1]))
               or "(none recorded)")) from error
    cands = result.get("candidates") or []
    lines = []
    # Timing / analog print their whole unverified list (_spec_extras); every other family says
    # here when its record states no lifecycle status, the reason it ranks after the parts that
    # state production (owner 2026-11-15).
    def _status_extra(c: dict) -> str:
        if key in ("timing", "analog") or "status" not in (c.get("unverified") or []):
            return ""
        return " | STATUS NOT STATED (one more UNVERIFIED item: ranks after parts stating production)"
    for c in cands[:15]:
        # A margin the record could not state is null, not 0 — it has no place in a
        # "tightest margin" comparison, and ranking it as the smallest would report an
        # absent datum as the binding constraint.
        margins = [(n, v) for n, v in (c.get("margins") or {}).items()
                   if isinstance(v, (int, float))]
        worst = min(margins, key=lambda kv: kv[1]) if margins else None
        # A multi-die package is offered, labelled: its ratings are per die (owner 2026-11-13).
        ev = c.get("evidence") or {}
        dies = "/".join(v for v in (ev.get("dieConfiguration"), ev.get("internalConnection")) if v)
        if ev.get("die"):  # of a pair, the transistor that meets the request
            dies = f"{dies}, chosen on its {ev['die']} transistor" if dies else ev["die"]
        lines.append(f"  {c.get('mpn')} — {c.get('manufacturer')}"
                     + (f" [{dies}, ratings per die]" if dies else "")
                     + (f" | tightest margin {worst[0]} {worst[1]:.2f}x" if worst else "")
                     + (_capacitor_extras(c) if key == "capacitor" else
                        _diode_extras(c) if key == "diode" else
                        _magnetic_extras(c) if key == "magnetic" else
                        _spec_extras(c) if key in ("timing", "analog") else _mosfet_extras(c))
                     + _status_extra(c))
    rejected = result.get("rejections") or {}
    return _with_notes(_result(
        f"{len(cands)} {key} candidate(s), best first "
        f"(tiebreaker {result.get('tiebreaker', 'n/a')}). "
        f"{result.get('alternativesConsidered', 0):,} of "
        f"{result.get('totalRowsConsidered', 0):,} parts satisfied the requirements"
        + (", rejections by gate: "
           + ", ".join(f"{k}={v}" for k, v in sorted(rejected.items(), key=lambda kv: -kv[1])[:6])
           if rejected else "")
        + ":\n" + "\n".join(lines),
        _no_nulls({
            "mode": "recommend",
            "family": key,
            "candidates": [_candidate(c) for c in cands],
            # `total` is what matched the requirements; the whole family is a separate fact
            # under a name that says which is which.
            "total": result.get("alternativesConsidered"),
            "catalogueTotal": result.get("totalRowsConsidered"),
            "shown": len(cands),
            "tiebreaker": result.get("tiebreaker"),
            # Why a part is NOT here, per gate. `total` already says how many survived, so
            # the two are complementary rather than two names for one count.
            "rejections": rejected or None,
        })), notes)


def _recommend_hint(family: str) -> str:
    """The family's required keys and one call the selector accepts."""
    required = _aliases.REQUIRED_REQUIREMENTS.get(family, [])
    required_opts = _aliases.REQUIRED_OPTIONS.get(family, [])
    example_req, example_opts = _aliases.REQUIREMENT_EXAMPLES[family]
    parts = []
    if required:
        parts.append(f"{family} requires " + ", ".join(f"{k} ({unit})" for k, _, unit in required))
    if required_opts:
        parts.append(f"{family} requires in options "
                     + ", ".join(f"{k} ({unit})" for k, _, unit in required_opts))
    parts.append("example: " + _recommend_example(family, example_req, example_opts))
    return ". ".join(parts) + "."


# For a requirement block with the voltage and current but no on-resistance limit — "what 100 V
# 20 A MOSFETs exist" — the selector has no answer (it needs every key) and Kelvin picks no limit
# for the caller; the catalogue question is search_parts', so the refusal says how to ask it.
_SEARCH_INSTEAD = {
    "mosfet": ('search_parts(family="mosfet", filters={"vds_rated": {"min": 100}, '
               '"id_continuous": {"min": 20}}, sort={"field": "rds_on", "dir": "asc"})'),
    "diode": 'search_parts(family="diode", filters={"vrrm_rated": {"min": 100}, "if_avg_rated": {"min": 3}})',
    "capacitor": ('search_parts(family="capacitor", filters={"capacitance": {"min": 1e-5}, '
                  '"v_rated": {"min": 50}})'),
    "igbt": 'search_parts(family="igbt", filters={"vces_rated": {"min": 1200}, "ic_continuous": {"min": 40}})',
    "bjt": 'search_parts(family="bjt", filters={"vceo_rated": {"min": 45}, "ic_continuous": {"min": 0.1}})',
}


def _checked_requirements(family: str, requirements, options, notes: list[str]) -> dict:
    """The requirements block with exact aliases applied (noted) and every REQUIRED key present
    in a form the selector reads. Nothing is filled in: a missing key is MISSING_ARGUMENT."""
    if requirements is None:
        requirements = {}
    if not isinstance(requirements, dict):
        raise KelvinError(Reason.INVALID_VALUE,
                          f"requirements must be an object of designRequirements keys -> values, "
                          f"got {requirements!r}. " + _recommend_hint(family))
    required = _aliases.REQUIRED_REQUIREMENTS.get(family, [])
    known = [k for k, _, _ in required] + list(FAMILY_NOTES.get(family, ("", []))[1])
    table = _aliases.REQUIREMENT_ALIASES.get(family, {})
    out: dict = {}
    for name, value in requirements.items():
        canon, how = _aliases.resolve_name(name, known, table, "camel") if isinstance(name, str) \
            else (None, None)
        if canon is None:
            canon = name             # a key the selector may read optionally: passed as given
        elif how:
            notes.append(f"read requirement {name!r} as {canon!r}")
        if canon in out:
            raise KelvinError(Reason.INVALID_VALUE,
                              f"requirement {canon!r} is given twice (once as {name!r}); give it once")
        out[canon] = value
    for key, kind, unit in required:
        value = out.get(key)
        if value is None:
            close = _aliases.suggest(key, [k for k in requirements if isinstance(k, str)])
            hinted = [k for k in requirements if isinstance(k, str)
                      and key in _aliases.REQUIREMENT_HINTS.get(family, {}).get(k, [])]
            unread = hinted or close
            spoke = (f" You sent {', '.join(repr(k) for k in unread)} — the key is {key!r}."
                     if unread else "")
            instead = (f" Kelvin picks no limit for you; to list what exists without one, ask the "
                       f"catalogue: {_SEARCH_INSTEAD[family]}." if family in _SEARCH_INSTEAD else "")
            raise KelvinError(
                Reason.MISSING_ARGUMENT,
                f"designRequirements missing {'numeric ' if kind == 'num' else ''}{key!r} "
                f"({unit}).{spoke} " + _recommend_hint(family) + instead)
        if kind == "num" and not _is_number(value):
            raise KelvinError(
                Reason.INVALID_VALUE,
                f"designRequirements {key!r} is one plain number in SI base units ({unit}) — "
                f"the rating the part must meet, not a range — got {value!r}. "
                + _recommend_hint(family))
        bounds = ("nominal", "minimum", "maximum")
        if kind == "dim" and not (_is_number(value) or (
                isinstance(value, dict) and any(b in value for b in bounds)
                and all(_is_number(value[b]) for b in bounds if b in value))):
            raise KelvinError(
                Reason.INVALID_VALUE,
                f"designRequirements {key!r} is a number in SI base units ({unit}) or "
                f"{{\"nominal\"|\"minimum\"|\"maximum\": number}}, got {value!r}. "
                + _recommend_hint(family))
        if kind == "str" and not (isinstance(value, str) and value):
            raise KelvinError(Reason.INVALID_VALUE,
                              f"designRequirements {key!r} is a string ({unit}), got {value!r}")
    opts = options if isinstance(options, dict) else {}
    for key, kind, unit in _aliases.REQUIRED_OPTIONS.get(family, []):
        value = opts.get(key)
        if key == "switchingFrequency" and value is None:
            value = opts.get("opFsw", (opts.get("operatingPoint") or {}).get("fsw")
                             if isinstance(opts.get("operatingPoint"), dict) else None)
        ok = (_is_number(value) if kind == "num" else isinstance(value, str) and bool(value))
        if not ok:
            raise KelvinError(
                Reason.MISSING_ARGUMENT if value is None else Reason.INVALID_VALUE,
                f"{family} select needs options.{key} ({unit})"
                + ("" if value is None else f", got {value!r}") + ". " + _recommend_hint(family))
    return out


@_sync_tool(
    POOL_ENGINE,
    annotations=_READ_NOTES,
    title="Distribution of a spec",
    description=(
        "The distribution of one numeric spec across a family or a filtered slice of it — 'how is "
        "Rds(on) spread across 100 V MOSFETs', 'which capacitances exist at 450 V'. Bucket counts "
        "(log or linear) plus how many parts state the value at all. `field` is one of the "
        "family's numeric snake_case fields (describe_family); for the value counts of a "
        "categorical field use search_parts with with_facets=true."
    ),
    structured_output=False,
)
def spec_distribution(family: str, field: str, filters: dict | None = None,
                      buckets: int = 20, log: bool = True) -> CallToolResult:
    """Histogram of one numeric field over a filtered set.

    Args:
        field: a numeric field of that family (see describe_family).
        log: log10 buckets (right for capacitance, resistance, inductance); False for linear
            (right for voltage, temperature, position count).
    """
    notes: list[str] = []
    key = _family_noted(family, notes)
    field = _checked_numeric_field(key, field, notes)
    filters = _checked_filters(key, filters, notes)
    query: dict = {"limit": 0, "histogram": {"field": field, "buckets": max(1, min(buckets, 60)),
                                             "log": bool(log)}}
    if filters:
        query["filters"] = filters
    page = _browse(key, query)
    hist = page.get("histogram") or {}
    edges, counts = hist.get("edges") or [], hist.get("counts") or []
    lines = []
    peak = max(counts) if counts else 0
    for i, n in enumerate(counts):
        if not n:
            continue
        bar = "#" * max(1, round(20 * n / peak)) if peak else ""
        lines.append(f"  {_eng(edges[i])} .. {_eng(edges[i + 1])}: {n:>7,} {bar}")
    return _with_notes(_result(
        f"{field} across {page['total']:,} matching {key}(s): {hist.get('present', 0):,} state it, "
        f"{hist.get('absent', 0):,} do not "
        f"({'log' if hist.get('log') else 'linear'} buckets)\n" + "\n".join(lines),
        _no_nulls({
            "mode": "distribution",
            "family": key,
            "field": field,
            "histogram": {k: v for k, v in hist.items() if k not in ("present", "absent")},
            "present": hist.get("present"),
            "absent": hist.get("absent"),
            "filters": filters or None,
        })), notes)


@_sync_tool(
    POOL_XREF,
    annotations=_READ_NOTES,
    title="Cross-reference a part",
    description=(
        "Find a replacement, second source or drop-in substitute for a part number — the "
        "deterministic cross-reference the Kelvin web app runs: pre-gate the catalogue at the "
        "ranker's own reject edges, then score every candidate on value, ratings, footprint and "
        "mount type, with per-parameter verdicts. No LLM judgement. An original whose own specs "
        "are incomplete can never yield a clean 'recommended'. The family may be left out for an "
        "exact part number (found from the number, and said so). Families covered: "
        + ", ".join(XREF_FAMILIES) + ". For a BOM file use crossref_bom where this server "
        "offers it; otherwise call this once per BOM line."
    ),
    meta=UI_PICKER_META,
    structured_output=False,
)
def cross_reference(family: str | None = None, mpn: str = "", manufacturer: str | None = None,
                    target_manufacturers: list[str] | None = None,
                    same_type: bool = True, max_results: int = 12) -> CallToolResult:
    """Scored substitutes for one catalogue part.

    Args:
        family: the original's family (see list_families). Optional for an exact MPN: left
            out, it is found from the exact part number (and the result says so).
        mpn: the original part number (it must be in the catalogue — look it up with
            part_details first if unsure).
        target_manufacturers: restrict substitutes to these vendors (matched to the catalogue's
            spelling, case and accents ignored; a name that matches nothing is reported);
            omitted, every OTHER vendor in the family is a target.
        same_type: keep candidates of the original's own type (technology / device type /
            connector family). False widens the search across types.
    """
    notes: list[str] = []
    key = _family_for_mpn(family, mpn, "cross_reference", notes)
    if key not in XREF_FAMILIES:
        raise KelvinError(
            Reason.NOT_SUPPORTED,
            f"no cross-reference model for {key!r} — the ranker covers {', '.join(XREF_FAMILIES)}. "
            f"For a {key}, compare candidates yourself: part_details for the original's specs, then "
            f"search_parts(family={key!r}, filters=...) on the specs that matter.")
    if not isinstance(mpn, str) or not mpn.strip():
        raise KelvinError(Reason.MISSING_ARGUMENT,
                          f"cross_reference needs `mpn`, e.g. cross_reference(family={key!r}, "
                          f"mpn=\"IRF540N\")")
    try:
        result = _xref({"op": "crossref", "family": key, "mpn": mpn, "manufacturer": manufacturer,
                    "manufacturers": target_manufacturers or [],
                        "sameType": bool(same_type), "maxResults": max(1, min(max_results, 40))})
    except KelvinError as error:
        if error.reason is Reason.NOT_FOUND:
            raise KelvinError(Reason.NOT_FOUND, str(error) + "." + _elsewhere_hint(key, mpn)
                              + " part_details(family, mpn) shows what the catalogue holds under "
                                "a partial number.") from error
        raise
    unmatched = result.get("unmatchedManufacturers") or []
    if unmatched:
        notes.append(f"not a manufacturer of {key} parts in the catalogue, so not searched: "
                     f"{', '.join(repr(m) for m in unmatched)}")
    for r in result.get("readManufacturers") or []:
        notes.append(f"read target {r['asked']!r} as {', '.join(repr(n) for n in r['names'])}")
    original = result["original"]
    ranked = result.pop("ranked")
    lines = []
    for c in ranked:
        # The worker carries each candidate's shard row alongside the verdict; the maker
        # lives there, not in the ranker's output.
        c.setdefault("manufacturer", (c.get("row") or {}).get("manufacturer"))
        lines.append(_candidate_brief(c))
    header = (f"{len(ranked)} substitute(s) for {original['mpn']} ({original['manufacturer']}), "
              f"best first — {result['poolScored']:,} of {result['poolTotal']:,} pre-gated "
              f"candidates scored")
    if result["poolScored"] < result["poolTotal"]:
        header += f" (pool capped at {result['poolLimit']:,})"

    # The honesty cap is the single most important thing this tool says, so it must survive
    # into the DTO and not only into the prose. The contract has one field for a standing
    # warning — `caveat` — so the cap goes there, ahead of the family's own caveat, rather
    # than being dropped for want of a dedicated flag.
    caveats = []
    if not result["origVerified"]:
        caveats.append(
            f"The original's own record does not state {', '.join(result['missing'])}, so no "
            f"candidate can be graded 'recommended' (the honesty cap).")
    if result.get("caveat"):
        caveats.append(result["caveat"])
    if result["poolScored"] < result["poolTotal"]:
        caveats.append(f"{result['poolScored']:,} of {result['poolTotal']:,} pre-gated "
                       f"candidates were scored (pool capped at {result['poolLimit']:,}).")
    if caveats:
        header += "\n" + "\n".join(caveats)
    if result.get("targetsFromFacet"):
        header += f"\nTargets: every other vendor in the family ({len(result['targets'])})."

    return _with_notes(_result(header + ":\n" + "\n".join(lines), _no_nulls({
        "mode": "crossref",
        "family": key,
        "candidates": [_candidate(c) for c in ranked],
        # The unmatched target names travel on the original: the contract is closed at the result
        # level and reserves a leading underscore only on a candidate.
        "original": {**_row_candidate(original),
                     **({"_unmatchedManufacturers": unmatched} if unmatched else {})},
        "originalSpecs": _no_nulls(result.get("origSpec") or {}) or None,
        "total": result.get("poolTotal"),
        "shown": len(ranked),
        # `preGated` is deliberately NOT sent: it is the same number as `total`, and one fact
        # under two names is what this contract exists to prevent.
        "pool": {"scored": result["poolScored"],
                 **({"cap": result["poolLimit"]}
                    if result["poolScored"] < result["poolTotal"] else {})},
        # The honesty cap, machine-readable: a consumer that refuses to present an unverified
        # cross-reference can now tell by inspection instead of parsing the caveat.
        "originalVerified": result.get("origVerified"),
        "missingSpecs": result.get("missingKeys") or None,
        "caveat": " ".join(caveats) or None,
    })), notes)


_require_in_schema("part_details", "mpn")
_require_in_schema("cross_reference", "mpn")


# --- a bill of materials, cross-referenced ------------------------------------
# A BOM spreadsheet is N questions with one answer each, so it answers as the contract's `bom`
# branch: one line per reference designator, every line with its own status. The file is read
# here (bomfile.py); identification and ranking happen in the cross-reference worker, which
# runs the web app's own runCrossRef (see xref.mjs, op `bom`).
#
# What a whole-BOM answer carries inline. Every line in full is too much for one result: the
# board version of this tool (Faraday's crossref_board) came back at 691,751 characters for
# 189 parts, two thirds of it spec tables, parameter verdicts and ranker notes, and clients
# refuse a result that size outright. So the payload carries every LINE in a compact form, and
# the full lines are stored under a handle: crossref_bom_line(crossref, ref) returns one line
# exactly as it was computed. Nothing is recomputed to answer that, so the detail cannot
# disagree with the summary.

CROSSREF_INLINE_ROWS = 3        # unranked catalogue rows per line
CROSSREF_INLINE_RANKED = 2      # ranked candidates per line: the best + one alternate
CROSSREF_INLINE_CHARS = 45_000  # Claude Code reads a result inline up to ~50k characters
CROSSREF_PAGE_LINES = 50        # crossref_bom_lines' default page
CROSSREF_CHUNK = 250            # BOM groups per worker request, answering in the call
CROSSREF_JOB_CHUNK = 50         # ... in a job: small, so a synchronous BOM can get in between
# Distinct BOM lines answered inside the call; above it crossref_bom submits a job. 150 lines
# take ~10 s on one core here, ~30 s on the 4-core demo host — about what a chat turn tolerates.
BOM_SYNC_MAX_LINES = int(os.environ.get("KELVIN_BOM_SYNC_MAX_LINES", "150"))
BOM_SUFFIXES = (".csv", ".txt", ".tsv", ".xlsx")

_IDENTIFICATION_WORDS = {
    "exact": "identified exactly by part number",
    "ambiguous": "part number carried by several catalogue parts",
    "substring": "only partial part-number matches",
    "value-package": "identified only by value and package",
    "none": "not in the catalogue",
    "unlookupable": "the BOM does not say what it is",
    "not-a-part": "not a catalogue part",
}


def _work_dir() -> Path:
    """Where stored BOM cross-references live, for crossref_bom_line to read back."""
    resolved = os.environ.get("KELVIN_WORK_DIR", "").strip() or str(Path.home() / ".kelvin/work")
    return Path(resolved)


def _crossref_dir(crossref: str) -> Path:
    if not re.fullmatch(r"[0-9a-f]{12}", crossref or ""):
        raise KelvinError(Reason.INVALID_VALUE,
                          f"{crossref!r} is not a crossref_bom handle (12 hex characters)")
    return _work_dir() / f"bom-{crossref}"


# --- what a BOM run leaves on disk ----------------------------------------------
# bom-<handle>/crossref.json is a finished cross-reference, jobs/<job>.json a job's state and
# result. Both are kept WORK_RETENTION_SECONDS after they were last USED (written or read back),
# then deleted: nothing did, and 380 MB a day filled the production disk (ABT #2463, #3930).
#
# Deleting is by exact name, never by pattern over a tree: only the files listed here, only
# regular files, only directly inside this server's own work directory. A bom- directory holding
# anything else is left alone, and a link is never followed.

WORK_RETENTION_SECONDS = 48 * 3600
WORK_SWEEP_SECONDS = 3600
_BOM_DIR_NAME = re.compile(r"bom-([0-9a-f]{12})")
_JOB_FILE_NAME = re.compile(r"([0-9a-f]{12})\.(?:json|tmp)")
_BOM_FILES = frozenset({"crossref.json", "crossref.tmp"})


class _WorkFiles:
    """Which stored results are in use in this process, and the removal of the expired rest."""

    def __init__(self):
        self._lock = threading.Lock()
        self._used: dict[tuple[str, str], int] = {}      # (kind, id) -> users right now
        self._sweeper: threading.Thread | None = None

    @contextlib.contextmanager
    def using(self, *keys: tuple[str, str]):
        """Hold ("bom", handle) / ("job", id) entries: a sweep does not touch them meanwhile."""
        with self._lock:
            for key in keys:
                self._used[key] = self._used.get(key, 0) + 1
        try:
            yield
        finally:
            with self._lock:
                for key in keys:
                    self._used[key] -= 1
                    if not self._used[key]:
                        del self._used[key]

    @staticmethod
    def touch(path: Path) -> None:
        """Restart a stored file's retention. Its bom- directory's time goes with it, because
        production's own cleanup looks at that one."""
        try:
            os.utime(path)
            if _BOM_DIR_NAME.fullmatch(path.parent.name):
                os.utime(path.parent)
        except FileNotFoundError:
            pass                                    # the caller's read says it is gone
        except OSError as error:
            print(f"kelvin: could not mark {path.name} as used: {type(error).__name__}: {error}",
                  file=sys.stderr)

    def sweep(self, now: float | None = None) -> list[str]:
        """Remove what expired; the names removed, relative to the work directory."""
        root = _work_dir()
        oldest = (time.time() if now is None else now) - WORK_RETENTION_SECONDS
        removed: list[str] = []
        for entry in self._entries(root):
            if m := _BOM_DIR_NAME.fullmatch(entry.name):
                self._expire(("bom", m.group(1)), entry, self._remove_bom, oldest, removed)
        for entry in self._entries(root / "jobs"):
            if m := _JOB_FILE_NAME.fullmatch(entry.name):
                self._expire(("job", m.group(1)), entry, self._remove_job, oldest, removed)
        return removed

    @staticmethod
    def _entries(folder: Path) -> list[Path]:
        try:
            # The work directory itself may be a link (a deployment's choice); jobs may not.
            if folder.name == "jobs" and folder.is_symlink():
                return []
            return list(folder.iterdir())
        except (FileNotFoundError, NotADirectoryError):
            return []
        except OSError as error:
            print(f"kelvin: could not list the stored BOM results: {type(error).__name__}: "
                  f"{error}", file=sys.stderr)
            return []

    def _expire(self, key, path: Path, remove, oldest: float, removed: list[str]) -> None:
        # Under the lock that using() takes: a reader or writer is either seen here, or starts
        # after the removal and finds the entry gone.
        with self._lock:
            if key in self._used:
                return
            try:
                if remove(path, oldest):
                    removed.append(path.name if key[0] == "bom" else f"jobs/{path.name}")
            except OSError as error:
                print(f"kelvin: could not remove the expired {path.name}: "
                      f"{type(error).__name__}: {error}", file=sys.stderr)

    @staticmethod
    def _remove_job(path: Path, oldest: float) -> bool:
        info = path.lstat()
        if not stat.S_ISREG(info.st_mode) or info.st_mtime >= oldest:
            return False
        path.unlink()
        return True

    @staticmethod
    def _remove_bom(folder: Path, oldest: float) -> bool:
        info = folder.lstat()
        if not stat.S_ISDIR(info.st_mode):
            return False
        files = list(folder.iterdir())
        if any(f.name not in _BOM_FILES or not stat.S_ISREG(f.lstat().st_mode) for f in files):
            return False
        if max([info.st_mtime, *(f.lstat().st_mtime for f in files)]) >= oldest:
            return False
        for f in files:
            f.unlink()
        folder.rmdir()
        return True

    def start_sweeper(self) -> None:
        """Sweep every hour from now on, so results expire on a server nobody sends BOMs to."""
        def run() -> None:
            while True:
                time.sleep(WORK_SWEEP_SECONDS)
                try:
                    self.sweep()
                except Exception as error:              # noqa: BLE001 — try again next hour
                    print(f"kelvin: the sweep of stored BOM results failed: "
                          f"{type(error).__name__}: {error}", file=sys.stderr)

        with self._lock:
            if self._sweeper is None:
                self._sweeper = threading.Thread(target=run, name="kelvin-work-sweeper",
                                                 daemon=True)
                self._sweeper.start()


WORK = _WorkFiles()


def _store_json(path: Path, doc: dict) -> None:
    """Write a result whole or not at all, so a reader never sees half a file."""
    tmp = path.with_suffix(".tmp")
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        tmp.write_text(json.dumps(doc), encoding="utf-8")
        tmp.replace(path)
    except OSError as error:
        with contextlib.suppress(OSError):          # the failure to report is the one above
            tmp.unlink(missing_ok=True)
        raise KelvinRuntimeError(Reason.STORAGE_ERROR,
                                 f"Kelvin could not store {path.name} on its disk "
                                 f"({type(error).__name__}, errno {error.errno})") from error


def _load_json(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        raise
    except (OSError, ValueError) as error:
        raise KelvinRuntimeError(Reason.STORAGE_ERROR,
                                 f"the stored {path.name} is not readable "
                                 f"({type(error).__name__})") from error


def _line_delta(line: dict, first: dict, index: int) -> dict:
    """What `line` says beyond `first`, the stored line (number `index`) with the same answer.
    Two thousand designators on one BOM row share one candidate list, about 30 kB of it."""
    return {"_storedAs": index, "_absent": [k for k in first if k not in line],
            **{k: v for k, v in line.items()
               if k not in first or (first[k] is not v and first[k] != v)}}


def _full_line(lines: list[dict], line: dict) -> dict:
    """A stored line as it was computed: _line_delta undone. (A line stored before results
    were shared carries everything itself.)"""
    if "_storedAs" not in line:
        return line
    whole = {k: v for k, v in lines[line["_storedAs"]].items() if k not in line["_absent"]}
    whole.update((k, v) for k, v in line.items() if k not in ("_storedAs", "_absent"))
    return whole


def _stored_crossref(crossref: str) -> dict:
    """A finished BOM cross-reference, read back. Reading it, or a page of it, keeps it and the
    job that made it for another WORK_RETENTION_SECONDS."""
    path = _crossref_dir(crossref) / "crossref.json"
    with WORK.using(("bom", crossref)):
        WORK.touch(path)
        try:
            stored = _load_json(path)
        except FileNotFoundError:
            raise KelvinError(Reason.NOT_FOUND,
                              f"no BOM cross-reference {crossref!r} — it was never run here, or "
                              f"it expired ({WORK_RETENTION_SECONDS // 3600} h after its last "
                              f"use). Run crossref_bom again.") from None
    if stored.get("job"):
        WORK.touch(_Jobs._path(stored["job"]))
    return stored


def _is_local_reference(bom: str) -> bool:
    return urllib.parse.urlparse(str(bom).strip()).scheme in ("", "file")


def _read_bom(bom: str) -> tuple[dict, str]:
    """The BOM file, parsed, and the name to call it by in an answer."""
    from artifacts import ArtifactError, ArtifactTooLarge, display_name, resolved
    from bomfile import LIMITS, BomLimit, BomTooLarge, read_bom_file

    if PUBLIC_MODE and not str(bom).strip().startswith("artifact://"):
        raise KelvinError(Reason.NOT_SUPPORTED,
                          "this public server reads a BOM only as artifact://<id>; a path on the "
                         "server or an arbitrary URL is not accepted")
    try:
        name = display_name(bom)
        with resolved(bom, "KELVIN", "BOM", max_bytes=LIMITS[BomLimit.FILE_BYTES]) as path:
            if path.is_dir():
                raise KelvinError(Reason.BOM_UNREADABLE,
                                  f"{bom} is a directory; crossref_bom reads one BOM file "
                                  f"({', '.join(BOM_SUFFIXES)})")
            # A refusal quotes the file's first rows, so a local file that is not a BOM by its
            # name (a .env, a key) is refused before it is opened.
            if _is_local_reference(bom) and (path.suffix.lower() not in BOM_SUFFIXES
                                             or not path.is_file()):
                raise KelvinError(Reason.BOM_UNREADABLE,
                                  f"{name} is not a BOM file: crossref_bom reads "
                                  f"{', '.join(BOM_SUFFIXES)}")
            try:
                return read_bom_file(path, name), name
            except BomTooLarge:
                raise
            except ValueError as error:      # bomfile's refusals: the file is not a readable BOM
                raise KelvinError(Reason.BOM_UNREADABLE, str(error)) from error
    except (BomTooLarge, ArtifactTooLarge) as error:
        raise KelvinError(Reason.BOM_TOO_LARGE, str(error)) from error
    except ArtifactError as error:
        raise KelvinError(Reason.BOM_UNREADABLE, str(error)) from error


def _ranked_inline(c: dict, best: bool) -> dict:
    out: dict = {"mpn": c["mpn"]}
    for key in ("manufacturer", "status", "grade"):
        if c.get(key) is not None:
            out[key] = c[key]
    if best:
        if c.get("direction") is not None:
            out["direction"] = c["direction"]
        if isinstance(c.get("penalty"), (int, float)):
            out["penalty"] = round(float(c["penalty"]), 3)
        params = c.get("params") or []
        failing = [p for p in params if p.get("verdict") != "pass"]
        if failing:
            out["params"] = failing
        out["_paramsPassed"] = len(params) - len(failing)
        if c.get("notes"):
            out["notes"] = _note_heads(c["notes"])
    return out


# A ranker note is a full sentence ("Footprint: SOD-523 vs SOD-923 — the substitute is ..."),
# and three of them made one BOM line of the summary payload 1,600 characters. The summary
# carries each note's short label; crossref_bom_line returns the sentences. The label is cut
# exactly as the web's cross-reference table cuts it (noteItems / noteHead / noteHeads in
# web/src/views/CrossRefView.vue), so the MCP and the web name a note the same way.
def _note_items(notes) -> list[str]:
    """The notes as separate items: a note may hold several joined with ' · '; repeats drop."""
    out: list[str] = []
    for note in notes or []:
        for part in str(note).split(" · "):
            item = part.strip()
            if item and item not in out:
                out.append(item)
    return out


def _note_head(item: str) -> str:
    """The short head of one note: up to its first ': ', ' — ' or '; ', at most ~60 chars."""
    head = re.split(r":\s| — |; ", item)[0].strip()
    if len(head) > 60:
        head = head[:head.rfind(" ", 0, 58)] + "…"
    return head


def _note_heads(notes) -> list[str]:
    out: list[str] = []
    for item in _note_items(notes):
        head = _note_head(item)
        if head not in out:
            out.append(head)
    return out


def _unranked(row: dict, match: str, family: str) -> dict:
    """A catalogue row the line MIGHT be — not ranked, so no `status`: the contract's statuses
    are the ranker's judgement, and nothing judged this row."""
    out = {"mpn": row.get("mpn") or "(unnamed)",
           "specs": {k: v for k, v in row.items()
                     if k not in ("mpn", "manufacturer") and v is not None},
           "_match": match, "_family": family}
    if row.get("manufacturer") is not None:
        out["manufacturer"] = row["manufacturer"]
    return out


def _bom_line(src: dict, g: dict) -> tuple[dict, list[str]]:
    """One designator's line, in full (as stored), from its BOM row and its group's answer. The
    lines of a group share one candidate list, kept on the group: it is most of a line's size."""
    match = g["match"]
    line: dict = {"ref": src["ref"], "status": "unsourced", "mpn": None}
    if src.get("value"):
        line["value"] = src["value"]
    if src.get("footprint"):
        line["specs"] = {"footprint": src["footprint"]}
    if src.get("partNumber"):
        line["originalMpn"] = src["partNumber"]
    ident: dict = {"certainty": match}
    for key in ("family", "query", "normalised", "outsideSuggestedFamilies", "parsedValue",
                "package", "tried", "families", "makerHint", "makerDisagrees",
                "mpnScanTruncated"):
        if g.get(key) not in (None, [], "", False):
            ident[key] = g[key]
    ident["bomRow"] = src["row"]
    if len(src.get("refs") or []) > 1:
        line["_refs"] = src["refs"]
        ident["bomRows"] = src["rows"]
    if src.get("quantity") is not None:
        line["_quantity"] = src["quantity"]
    line["_identification"] = ident
    if src.get("manufacturer"):
        line["_bomManufacturer"] = src["manufacturer"]
    if src.get("description"):
        line["_bomDescription"] = src["description"]
    if src.get("note"):
        # The BOM's own note for this position, verbatim. Per LINE, not per group: two
        # positions with the same part can carry different notes. Never read by the worker.
        line["_bomNote"] = src["note"]

    notes: list[str] = []
    diags: list[str] = []
    if match in ("exact",):
        orig = g["original"]
        line["originalMpn"] = orig["mpn"]
        line["kind"] = g["family"]
        line["_originalManufacturer"] = orig.get("manufacturer")
        how = ("ignoring case and punctuation" if g.get("normalised") else "exactly")
        notes.append(f"identification: exact — {orig['mpn']} ({orig.get('manufacturer')}, "
                     f"{g['family']}) matched {how} by part number"
                     + (f" from '{g['query']}'" if g.get("query") != src.get("partNumber") else "")
                     + (" — outside the families its designator and footprint suggest"
                        if g.get("outsideSuggestedFamilies") else ""))
        if g.get("makerDisagrees"):
            notes.append(f"the BOM names the maker '{g['makerDisagrees']}', the catalogue part "
                         f"is {orig.get('manufacturer')}'s")
        x = g.get("xref") or {}
        if g.get("xrefError"):
            notes.append(f"the cross-reference failed: {g['xrefError']}")
            diags.append(f"{src['ref']}: cross-reference failed: {g['xrefError']}")
        elif x.get("already"):
            line["status"] = "exact"
            line["mpn"] = orig["mpn"]
            line["manufacturer"] = orig.get("manufacturer")
            notes.append(f"already a {orig.get('manufacturer')} part — nothing to substitute")
        elif x.get("skipped") == "no-model":
            notes.append(f"not cross-referenced: {x['why']}")
        elif x.get("skipped"):
            # Established, not assumed: the catalogue was asked who makes this family.
            line["status"] = "no_substitute"
            notes.append(x["why"])
        else:
            ranked = x.get("ranked") or []
            for c in ranked:
                # the maker lives on the shard row, not in the ranker's verdict
                c.setdefault("manufacturer", (c.get("row") or {}).get("manufacturer"))
                if isinstance(c.get("specs"), dict):
                    c["specs"] = _no_nulls(c["specs"])
            if "_candidates" not in g:
                g["_candidates"] = [_candidate(c) for c in ranked]
            line["candidates"] = g["_candidates"]
            line["_crossref"] = {"poolTotal": x.get("poolTotal"),
                                 "poolScored": x.get("poolScored"),
                                 "targets": len(x.get("targets") or []),
                                 "targetsFromCatalogue": bool(x.get("targetsFromFacet")),
                                 "originalVerified": x.get("origVerified"),
                                 "missingKeys": x.get("missingKeys") or [],
                                 "originalSpecs": _no_nulls(x.get("origSpec") or {})}
            if x.get("caveat"):
                line["_crossref"]["caveat"] = x["caveat"]
            if not ranked:
                line["status"] = "no_substitute"
                notes.append(f"no candidate from {len(x.get('targets') or [])} target "
                             f"manufacturer(s) survived the ranker's pre-gate "
                             f"({x.get('poolTotal', 0)} in the pool)")
            else:
                best = ranked[0]
                line["status"] = best.get("status") or "no_substitute"
                if line["status"] in ("recommended", "partial"):
                    line["mpn"] = best["mpn"]
                    line["manufacturer"] = best.get("manufacturer")
            if x.get("origVerified") is False:
                notes.append(f"the original's own record does not state "
                             f"{', '.join(x.get('missing') or [])}, so no candidate can be "
                             f"'recommended'")
        if x.get("unknownTargets"):
            notes.append(f"not a manufacturer of {g['family']} parts in the catalogue: "
                         f"{', '.join(x['unknownTargets'])}")
    else:
        cands: list[dict] = []
        if match == "ambiguous":
            cands += [_unranked(r, "exact-ambiguous", g["family"]) for r in g.get("exactRows") or []]
        for h in g.get("near") or []:
            cands.append(_unranked(h["row"], "substring", h["family"]))
        by_value = g.get("byValue") or {}
        for row in by_value.get("rows") or []:
            cands.append(_unranked(row, "value-package", by_value["family"]))
        if cands:
            line["candidates"] = g.setdefault("_candidates", cands)
        if by_value:
            ident["byValue"] = {k: by_value[k] for k in
                                ("family", "field", "tol", "total", "scanned", "truncated",
                                 "matched", "matchedTarget", "unknownCase", "differs")
                                if k in by_value}
        if match == "value-package":
            line["kind"] = by_value["family"]
        if match in ("substring", "value-package"):
            bits = []
            if g.get("tried") and not g.get("near"):
                bits.append(f"no catalogue part carries "
                            f"{' or '.join(repr(t) for t in g['tried'])}, in any family")
            if g.get("near"):
                bits.append(f"{g.get('nearTotal')} catalogue part(s) contain "
                            f"{' or '.join(repr(t) for t in g.get('tried') or [])}")
            if by_value.get("matched"):
                bits.append(f"{by_value['matched']} {by_value['family']}(s) match its value "
                            f"and package"
                            + (f" ({by_value['matchedTarget']} from the target maker(s), "
                               f"listed first)" if by_value.get("matchedTarget") else ""))
            if by_value.get("truncated"):
                bits.append(f"only the first {by_value['scanned']:,} of {by_value['total']:,} "
                            f"parts of that value were checked")
            notes.append(f"identification: {match} — not cross-referenced, because the BOM "
                         f"does not say which part this is: " + "; ".join(bits)
                         + " (listed as candidates, unranked)")
        else:
            notes.append(f"identification: {match} — {_IDENTIFICATION_WORDS[match]}: "
                         f"{g.get('why')}")
    line["notes"] = "; ".join(notes)
    return line, diags


def _inline_line(line: dict, same_as: str | None) -> dict:
    """A stored line, compacted for the payload. A designator that shares its BOM row's answer
    with an earlier one carries the answer (status, part, identification certainty) but points
    at that line for the candidates instead of repeating them."""
    keep = ("ref", "status", "mpn", "manufacturer", "originalMpn", "kind", "value", "specs",
            "_refs", "_quantity")
    out = {k: line[k] for k in keep if k in line}
    ident = line["_identification"]
    out["_identification"] = {k: ident[k] for k in ("certainty", "family", "query", "normalised")
                              if k in ident and not (k == "family" and ident[k] == line.get("kind"))
                              and not (k == "query" and ident[k] == line.get("originalMpn"))}
    if line.get("_bomNote"):
        out["_bomNote"] = line["_bomNote"]
    if same_as:
        out["_sameAs"] = same_as
        out["notes"] = f"identification: {ident['certainty']} — as {same_as}"
        return out
    out["notes"] = line.get("notes") or ""
    if line.get("_crossref") and line["status"] == "no_substitute":
        out["_crossref"] = {k: line["_crossref"][k] for k in ("poolTotal", "targets")}
    cands = line.get("candidates") or []
    if cands and "status" in cands[0]:
        out["candidates"] = [_ranked_inline(c, i == 0)
                             for i, c in enumerate(cands[:CROSSREF_INLINE_RANKED])]
        if len(cands) > CROSSREF_INLINE_RANKED:
            out["_candidatesHeldBack"] = len(cands) - CROSSREF_INLINE_RANKED
    elif cands:
        out["candidates"] = [{k: c[k] for k in ("mpn", "manufacturer", "_match") if k in c}
                             for c in cands[:CROSSREF_INLINE_ROWS]]
        if len(cands) > CROSSREF_INLINE_ROWS:
            out["_rowsHeldBack"] = len(cands) - CROSSREF_INLINE_ROWS
    return out


def _xref_line(row: dict) -> dict:
    """What the worker reads of a BOM row. Its `ref` orders the family search by designator
    prefix (C -> capacitor), so a line id or a row number is not passed as one."""
    out = {k: row.get(k) for k in ("partNumber", "manufacturer", "value", "description",
                                     "footprint", "row")}
    out["ref"] = row["ref"] if row.get("refKind", "designator") == "designator" else ""
    return out


def _group_key(row: dict) -> str:
    """Lines that will get the same answer: same BOM text, same designator prefix (the prefix
    orders the family search, so C1 and R1 with one value string are different questions)."""
    prefix = (re.match(r"[A-Za-z_]*", row["ref"]).group(0).upper()
              if row.get("refKind", "designator") == "designator" else "")
    return json.dumps([prefix, row.get("partNumber"), row.get("manufacturer"), row.get("value"),
                       row.get("description"), row.get("footprint")])


# --- BOM jobs ----------------------------------------------------------------
# A large BOM is minutes of work (1,908 lines: ~2 min here, 6+ on the 4-core demo host), and a
# tool call that outlives its callers' timeouts is not slow, it is unreachable. So it runs as a
# job in the contract's shared `mode: "job"` envelope — the one Heaviside's submit_crossref
# answers in — and a host follows it with job_status / job_result. Moebius's job card does
# exactly that and mounts job_result's table when the job is done.
#
# One job runs at a time, on the batch worker: a second BOM queues behind the first rather
# than starting a third ~600 MB worker. The queue lives in THIS PROCESS: a restart fails a
# running job and drops queued ones (a finished one survives, on disk), and job_status says
# so rather than reporting the job as unknown.

class _Job:
    def __init__(self, job_id: str, label: str, state: str = "queued", **extra):
        self.id, self.label, self.state = job_id, label, state
        self.phase = extra.get("phase", "")
        self.submitted_at = extra.get("submittedAt") or _now()
        self.finished_at = extra.get("finishedAt")
        self.error = extra.get("error")
        self.digest = extra.get("digest")
        self.result = extra.get("result")
        self.crossref = extra.get("crossref")      # the handle its result is stored under
        self.reason = extra.get("reason")          # a failed job's Reason value

    def envelope(self, *, with_result: bool = False) -> dict:
        out = {"mode": "job", "job": self.id, "state": self.state,
               "submittedAt": self.submitted_at, "label": self.label}
        for key, value in (("phase", self.phase), ("finishedAt", self.finished_at),
                           ("error", self.error)):
            if value:
                out[key] = value
        if with_result and self.result is not None:
            out["result"] = self.result
        return out


def _now() -> str:
    from datetime import UTC, datetime
    return datetime.now(UTC).isoformat(timespec="seconds")


JOB_QUEUE_MAX = 10      # jobs waiting or running; each holds its parsed BOM in memory


class _Jobs:
    """The unfinished jobs, in memory; a finished one is on disk only."""

    def __init__(self):
        from concurrent.futures import ThreadPoolExecutor
        self._jobs: dict[str, _Job] = {}
        self._lock = threading.Lock()
        self._pool = ThreadPoolExecutor(max_workers=1, thread_name_prefix="kelvin-bom-job")

    @staticmethod
    def _path(job_id: str) -> Path:
        if not re.fullmatch(r"[0-9a-f]{12}", job_id or ""):
            raise KelvinError(Reason.INVALID_VALUE,
                              f"{job_id!r} is not a Kelvin job id (12 hex characters)")
        return _work_dir() / "jobs" / f"{job_id}.json"

    def _save(self, job: _Job) -> None:
        _store_json(self._path(job.id), {**job.envelope(with_result=True), "digest": job.digest,
                                         "crossref": job.crossref, "reason": job.reason})

    def submit(self, label: str, crossref: str, work) -> _Job:
        """Queue `work(job, progress) -> (digest, payload)`, which stores its result under the
        handle `crossref`; return the job at once."""
        job = _Job(uuid.uuid4().hex[:12], label, crossref=crossref)
        with self._lock:
            waiting = sum(j.state in ("queued", "running") for j in self._jobs.values())
            if waiting >= JOB_QUEUE_MAX:
                raise KelvinError(Reason.NOT_READY,
                                  f"{waiting} BOM jobs are already waiting or running; send this "
                                  f"BOM again when one of them has finished")
            self._jobs[job.id] = job
        # Held until the job ends, so neither its state file nor its result expires under it.
        held = WORK.using(("job", job.id), ("bom", crossref))
        held.__enter__()
        try:
            WORK.sweep()
            self._save(job)
            self._pool.submit(self._run, job, work, held)
        except BaseException:
            with self._lock:
                del self._jobs[job.id]
            held.__exit__(None, None, None)
            raise
        return job

    def _run(self, job: _Job, work, held) -> None:
        def progress(phase: str) -> None:
            job.phase = phase
            self._save(job)

        try:
            job.state = "running"
            progress("starting the batch cross-reference worker")
            job.digest, job.result = work(job, progress)
            job.finished_at = _now()
            job.state, job.phase = "done", ""
        except Exception as error:         # the job's outcome, said on the job — not swallowed
            self._failed(job, error)
        try:
            self._save(job)
        except Exception as error:         # noqa: BLE001
            # The state on disk is behind, so this job stays in memory, where job_status finds
            # it. A result that could not be stored is not "done": it would vanish on restart.
            if job.state == "done":
                self._failed(job, error)
            print(f"kelvin: the state of BOM job {job.id} could not be stored: {error}",
                  file=sys.stderr)
        else:
            with self._lock:
                del self._jobs[job.id]
        finally:
            held.__exit__(None, None, None)

    @staticmethod
    def _failed(job: _Job, error: Exception) -> None:
        job.digest = job.result = None
        reason = reason_of(error, kelvin)
        log_fault(error, reason)
        job.error = (public_message(error, reason) if PUBLIC_MODE
                     else f"{type(error).__name__}: {error}")
        job.reason = reason.value
        job.finished_at = _now()
        job.state = "failed"

    def get(self, job_id: str) -> _Job:
        """A job, from memory or disk. Reading a stored one keeps it, and the cross-reference it
        names, for another WORK_RETENTION_SECONDS."""
        path = self._path(job_id)
        with self._lock:
            job = self._jobs.get(job_id)
        if job is not None:
            return job
        with WORK.using(("job", job_id)):
            WORK.touch(path)
            try:
                stored = _load_json(path)
            except FileNotFoundError:
                raise KelvinError(Reason.NOT_FOUND,
                                  f"no Kelvin job {job_id!r} — it was never submitted here, or "
                                  f"it expired ({WORK_RETENTION_SECONDS // 3600} h after its "
                                  f"last use)") from None
            job = _Job(job_id, stored.get("label", ""), stored["state"],
                       **{k: stored.get(k) for k in ("phase", "submittedAt", "finishedAt", "error",
                                                     "digest", "result", "crossref", "reason")})
            if job.crossref:
                WORK.touch(_crossref_dir(job.crossref) / "crossref.json")
            if job.state in ("queued", "running"):
                # On disk as unfinished but not in this process: the server restarted under it.
                job.state, job.phase = "failed", ""
                job.error = ("Kelvin restarted while this job was " + stored["state"] + ", and a "
                             "job's queue lives in the server process, so the work was lost. "
                             "Nothing is wrong with the BOM; submitting it again starts over.")
                job.finished_at = job.finished_at or _now()
                try:
                    self._save(job)
                except KelvinRuntimeError as error:      # the answer stands; said again next time
                    print(f"kelvin: {error}", file=sys.stderr)
        return job


JOBS = _Jobs()


@_sync_tool(
    POOL_LIGHT,
    annotations=_BOM_NOTES,
    title="BOM job status",
    description=(
        "Where a crossref_bom job has got to: queued | running | done | failed, with what it "
        "is doing now. A large BOM is submitted as a job; poll this until 'done', then fetch "
        "job_result. 'failed' can mean Kelvin restarted under the job — read the error."
    ),
    structured_output=False,
)
def job_status(job: str) -> CallToolResult:
    """The state of a crossref_bom job.

    Args:
        job: the id crossref_bom returned.
    """
    handle = JOBS.get(job)
    return _result(f"job {handle.id}: {handle.state}"
                   + (f" — {handle.phase}" if handle.phase else "")
                   + (f" — {handle.error}" if handle.error else "")
                   + f" ({handle.label}, submitted {handle.submitted_at})",
                   handle.envelope())


@_sync_tool(
    POOL_LIGHT,
    annotations=_BOM_NOTES,
    title="BOM job result",
    description=(
        "The finished cross-reference of a crossref_bom job — the same answer and table "
        "crossref_bom gives a small BOM directly. Fails if the job is not done: it does not "
        "wait, because waiting is what the job exists to avoid."
    ),
    # The table hangs off the tool a host is told to call for the result, not only off
    # crossref_bom; the widget unwraps the job envelope.
    meta=UI_CROSSREF_META,
    structured_output=False,
)
def job_result(job: str) -> CallToolResult:
    """The result of a finished crossref_bom job.

    Args:
        job: the id crossref_bom returned.
    """
    handle = JOBS.get(job)
    if handle.state == "failed":
        raise KelvinError(Reason.JOB_FAILED,
                          f"job {job} failed and has no result — {handle.error}")
    if handle.state != "done":
        raise KelvinError(Reason.NOT_READY,
                          f"job {job} is {handle.state}, not done"
                          ". Poll job_status until it reports 'done'.")
    return _result(handle.digest or "", handle.envelope(with_result=True))


@mcp.tool(
    annotations=_BOM_NOTES,
    title="Cross-reference a BOM file",
    description=(
        "Cross-reference every line of a bill-of-materials spreadsheet (.csv, .txt, .xlsx) "
        "into a target manufacturer (e.g. Würth) — deterministic, no LLM. Each designator is "
        "identified in the Kelvin catalogue (part number first, exact or partial; value and "
        "package otherwise) and every exactly identified part is ranked by Kelvin's own "
        "cross-reference. Each line says how sure the identification is; lines Kelvin cannot "
        "identify are reported as unsourced with the reason, never dropped. Takes a PATH "
        "(local, file:// or artifact://), not the file's contents. The result renders for the "
        "user as a sortable, filterable table (one row per group of designators with the same "
        "answer), so a reply should summarise it — totals and the lines worth a look — not "
        "re-list it. A BOM of more than 150 distinct lines is NOT answered in the call: it "
        "returns a job (mode 'job') at once; job_status(job) follows it and job_result(job) "
        "returns the finished cross-reference. Until then nothing has been cross-referenced."
    ),
    structured_output=False,
    meta=UI_CROSSREF_META,
)
async def crossref_bom(bom: str, target_manufacturers: list[str] | None = None,
                       same_type: bool = True, max_results: int = 5,
                       top: int = 30) -> CallToolResult:
    """Every line of a BOM file, identified and cross-referenced.

    A BOM of more than BOM_SYNC_MAX_LINES distinct lines is not answered in the call: it is
    submitted as a job and the call returns the job (contract `mode: "job"`) at once. Poll
    job_status(job); job_result(job) is the same answer this tool gives a small BOM directly.

    Args:
        bom: the BOM file — a local path, file://, artifact://<id> (resolved against
            KELVIN_ARTIFACT_BASE) or https:// URL. .csv / .txt / .tsv (comma, semicolon or tab)
            or .xlsx; a title block above the header and grouped designators ("C1-C4",
            "R1, R2") are fine.
        target_manufacturers: substitutes only from these vendors, matched to the catalogue's
            own spelling with case and accents ignored ("wurth" finds "Würth Elektronik").
            Omitted: every vendor but the original's own.
        same_type: keep substitutes of the original's own type (technology / device type).
        max_results: ranked substitutes kept per line (stored in full; the payload carries the
            best two).
        top: how many BOM rows to name in the digest; the payload carries every line.
    """
    # In a thread, never on the event loop: FastMCP runs a plain function ON the loop, so a
    # BOM computed there froze the whole server — tools/list included — for as long as it ran,
    # and every host's health check of Kelvin hung with it.
    return await POOL_BOM.run(
        _crossref_bom_call, bom, target_manufacturers, same_type, max_results, top)


def _crossref_bom_call(bom, target_manufacturers, same_type, max_results, top) -> CallToolResult:
    """Read the file (so a bad one is refused in the call, not minutes later), then answer a
    small BOM directly and submit a large one as a job."""
    doc, name = _read_bom(bom)
    max_results = max(1, min(int(max_results), 12))
    targets = [t.strip() for t in (target_manufacturers or []) if t and t.strip()]
    distinct = len({_group_key(row) for row in doc["rows"]})
    # Chosen before the work: a job names the handle it will store its result under.
    crossref = uuid.uuid4().hex[:12]
    if distinct <= BOM_SYNC_MAX_LINES:
        digest, payload = _crossref_bom_compute(bom, doc, name, targets, bool(same_type),
                                                max_results, top, crossref=crossref, urgent=True)
        return _result(digest, payload)
    label = (f"{name}: {distinct:,} BOM lines into "
             + (", ".join(targets) if targets else "every vendor but the original's own"))
    job = JOBS.submit(label, crossref, lambda running, progress: _crossref_bom_compute(
        bom, doc, name, targets, bool(same_type), max_results, top, crossref=crossref,
        urgent=False, progress=progress, job_id=running.id))
    return _result(
        f"{name} has {distinct:,} distinct BOM lines ({len(doc['rows']):,} designator rows) — "
        f"too many to answer inside one call, so it was submitted as job {job.id} "
        f"({job.state}). It runs on Kelvin's batch worker, so other Kelvin tools stay "
        f"responsive meanwhile. Poll job_status(job='{job.id}'); job_result(job='{job.id}') "
        "returns the finished cross-reference (the same table crossref_bom draws for a small "
        "BOM). Nothing has been cross-referenced yet: do not report results until the job is "
        "done.",
        job.envelope())


def _crossref_bom_compute(bom, doc, name, targets, same_type, max_results, top, *,
                          crossref: str, urgent: bool, progress=None,
                          job_id: str | None = None) -> tuple[str, dict]:
    """The cross-reference of a parsed BOM, on the batch worker: (digest, `bom` payload). The
    full lines are stored under the handle `crossref`."""
    groups: dict[str, dict] = {}
    for row in doc["rows"]:
        groups.setdefault(_group_key(row), row)
    # Sent in chunks: the worker's per-request work is bounded by a chunk, not by the whole
    # BOM, and a synchronous BOM waiting for the batch worker gets in between two chunks of a
    # job instead of after all of them.
    keyed = [{"key": k, **_xref_line(r)} for k, r in groups.items()]
    chunk = CROSSREF_CHUNK if urgent else CROSSREF_JOB_CHUNK
    answers = {}
    for start in range(0, len(keyed), chunk):
        if progress:
            progress(f"identifying and ranking BOM lines {start + 1:,}–"
                     f"{min(start + chunk, len(keyed)):,} of {len(keyed):,}")
        result = XREF_BATCH.call({"op": "bom", "lines": keyed[start:start + chunk],
                                  "targets": targets, "sameType": same_type,
                                  "maxResults": max_results, "listed": max_results},
                                 urgent=urgent)
        answers.update({g["key"]: g for g in result["groups"]})
    missing = [k for k in groups if k not in answers]
    if missing:
        raise KelvinRuntimeError(Reason.WORKER_ERROR,
                                 f"the cross-reference worker answered {len(answers)} of "
                           f"{len(groups)} BOM groups; it lost {len(missing)}")
    if progress:
        progress(f"writing the cross-reference of {len(keyed):,} BOM lines")

    lines, stored_lines, diagnostics, first_of = [], [], [], {}
    index_of: dict[str, int] = {}          # group -> the number of its first line
    inline = []
    for row in doc["rows"]:
        key = _group_key(row)
        g = answers[key]
        line, diags = _bom_line(row, g)
        if g.get("xref"):
            g["xref"].pop("originalRaw", None)
        if key in index_of:
            stored_lines.append(_line_delta(line, lines[index_of[key]], index_of[key]))
        else:
            index_of[key] = len(lines)
            stored_lines.append(line)
        lines.append(line)
        diagnostics += diags
        inline.append(_inline_line(line, first_of.get(key)))
        first_of.setdefault(key, row["ref"])

    # A target named by the caller that makes none of the families the lines were identified
    # in is said once, at the top: per line it reads as noise, and missing it reads as "Würth
    # has nothing to offer" when the truth is "nobody called Würth was found".
    asked = [g for g in answers.values()
             if g.get("match") == "exact" and "unknownTargets" in (g.get("xref") or {})]
    if targets and asked:
        never = [t for t in targets
                 if all(t in (g["xref"].get("unknownTargets") or []) for g in asked)]
        if never:
            diagnostics.append(
                f"no manufacturer in the catalogue matches {', '.join(repr(t) for t in never)} "
                f"in any family these lines were identified in")

    certainty: dict[str, int] = {}
    statuses: dict[str, int] = {}
    for line in lines:
        c = line["_identification"]["certainty"]
        certainty[c] = certainty.get(c, 0) + 1
        statuses[line["status"]] = statuses.get(line["status"], 0) + 1
    sourced = sum(1 for line in lines if line["mpn"])

    # What the file itself could not say, said up front: an unread column may be where the
    # part numbers were, and a Windows-1252 read may have changed a µ or an Ω.
    file_notes = list(doc["notes"])
    if doc["unreadColumns"]:
        file_notes.append(f"columns not read: {', '.join(repr(c) for c in doc['unreadColumns'])}")
    if doc["ignoredColumns"]:
        file_notes.append(f"duplicate columns ignored: {'; '.join(doc['ignoredColumns'])}")
    if doc["skipped"]:
        file_notes.append("rows skipped: " + ", ".join(f"{n} {why}" for why, n in doc["skipped"].items()))
    diagnostics = list(doc["notes"]) + [f"{name}: {n}" for n in file_notes[len(doc["notes"]):]] \
        + diagnostics

    caveat = (
        (" ".join(f"{name}: {n}." for n in doc["notes"]) + " " if doc["notes"] else "")
        + "Deterministic catalogue cross-reference (Kelvin's ranker, run as the Kelvin web app "
        "runs it). Only lines identified EXACTLY by part number were cross-referenced; a line "
        "matched by value and package, or by a partial part number, lists the catalogue parts "
        "it might be — unranked — because the BOM does not say which one it is. 'mpn' on a "
        "line is the best-ranked substitute when Kelvin rates it recommended or partial, or "
        "the original itself (status 'exact') when it already comes from a target maker. "
        f"COMPACT: each line keeps at most {max_results} ranked candidates in the stored "
        f"cross-reference, and this payload carries the best {CROSSREF_INLINE_RANKED} "
        "(the rest counted in _candidatesHeldBack); the best candidate's passed checks are "
        "counted in _paramsPassed (its `params` lists only those that did not pass) and its "
        "`notes` are short labels (each note's head, repeats collapsed; the sentences are held "
        "back); "
        "candidates' spec tables, the alternates' checks and notes, and unranked catalogue "
        f"rows beyond {CROSSREF_INLINE_ROWS} per line (_rowsHeldBack) are held back; a "
        "designator sharing its BOM row's answer with an earlier one points at it with "
        f"_sameAs. crossref_bom_line(crossref='{crossref}', ref=<ref>) returns any line in "
        "full.")
    payload: dict = {"mode": "bom", "lines": inline, "total": len(lines), "sourced": sourced,
                     "caveat": caveat.strip()}
    if len(targets) == 1:
        payload["targetManufacturer"] = targets[0]
    if diagnostics:
        payload["diagnostics"] = diagnostics

    stored = {
        "crossref": crossref, "job": job_id, "bom": str(bom), "name": name, "targets": targets,
        "sameType": same_type, "maxResults": max_results,
        "file": {k: doc[k] for k in ("format", "columns", "unreadColumns", "ignoredColumns",
                                     "skipped", "notes", "headerRow")},
        "full": {**payload, "lines": stored_lines,
                 "caveat": caveat.split(" COMPACT:")[0].strip()},
        "inline": inline,
    }
    with WORK.using(("bom", crossref)):
        WORK.sweep()
        _store_json(_crossref_dir(crossref) / "crossref.json", stored)

    # A BOM of thousands of lines does not fit inline even compacted (2,101 quote lines are
    # ~1 MB), and Claude Code saves a result above ~50k characters to a file the model then
    # greps piecemeal. Then the payload carries the totals and no lines; the table widget
    # loads every line through crossref_bom_lines, and so can the model, a status at a time.
    if len(json.dumps(payload, ensure_ascii=False)) > CROSSREF_INLINE_CHARS:
        payload["lines"] = []
        payload["caveat"] = (
            f"LINES HELD BACK: this BOM has {len(lines)} lines, too many to carry inline; "
            "this payload carries the totals only, the table drawn for the user shows every "
            "line, and crossref_bom_lines(crossref='" + crossref + "', status=<status>, "
            "offset=<n>) pages them (compact). Identification: "
            + ", ".join(f"{n} {_IDENTIFICATION_WORDS[c]}" for c, n in sorted(certainty.items()))
            + ". Status: " + ", ".join(f"{n} {st}" for st, n in sorted(statuses.items()))
            + ". " + payload["caveat"])

    order = ("exact", "ambiguous", "value-package", "substring", "none", "unlookupable",
             "not-a-part")
    head = (f"{len(lines)} line(s) in {name} ({doc['format']}, header on row "
            f"{doc['headerRow']}): "
            + ", ".join(f"{certainty[m]} {_IDENTIFICATION_WORDS[m]}" for m in order
                        if certainty.get(m))
            + f".\nCross-reference: {sourced} of {len(lines)} line(s) carry a part ("
            + ", ".join(f"{n} {s}" for s, n in sorted(statuses.items())) + ")"
            + (f", targets {', '.join(targets)}" if targets
               else ", targets: every vendor but the original's own") + ".")
    if doc["notes"]:
        head += "\n" + "\n".join(f"! {n}" for n in doc["notes"])
    rows_digest = []
    seen_keys: list[str] = []
    refs_of: dict[str, list[str]] = {}
    for row, line in zip(doc["rows"], lines):
        key = _group_key(row)
        if key not in refs_of:
            seen_keys.append(key)
            refs_of[key] = []
        refs_of[key].append(row["ref"])
    by_ref = {line["ref"]: line for line in lines}
    for key in seen_keys[:max(1, int(top))]:
        refs = refs_of[key]
        line = by_ref[refs[0]]
        said = line.get("originalMpn") or line.get("value") or "(nothing)"
        verdict = (f"{line['mpn']} ({line.get('manufacturer')}) {line['status']}"
                   if line.get("mpn") else line["status"])
        best = (line.get("candidates") or [{}])[0]
        if best.get("grade") and line.get("mpn"):
            verdict += f"/{best['grade']}"
        rows_digest.append(
            f"  {','.join(refs[:6])}{'…' if len(refs) > 6 else ''} ({len(refs)}): {said} — "
            f"{line['_identification']['certainty']} -> {verdict}"
            # the reason, for a line that got no part; the identification itself is already
            # in the row's certainty word
            + (f" | {line['notes'].split(' — ', 1)[-1][:180]}"
               if line["status"] in ("unsourced", "no_substitute") else ""))
    digest = (head + "\n" + "\n".join(rows_digest)
              + (f"\n  … {len(seen_keys) - len(rows_digest)} more BOM row(s) in the payload"
                 if len(seen_keys) > len(rows_digest) else "")
              + ("\n" + "\n".join(f"  ! {d}" for d in diagnostics[:10]) if diagnostics else "")
              + f"\n(crossref {crossref} — crossref_bom_line(crossref, ref) returns one line in "
                f"full: every candidate's spec table, every check, every note)")
    return digest, payload


@_sync_tool(
    POOL_LIGHT,
    annotations=_BOM_NOTES,
    title="One BOM cross-reference line in full",
    description=(
        "One line of a completed crossref_bom, exactly as it was computed: every ranked "
        "candidate's spec table, every parameter check and note, and how the line was "
        "identified. crossref_bom's payload is compact on purpose; this is where its detail "
        "lives."
    ),
    structured_output=False,
)
def crossref_bom_line(crossref: str, ref: str) -> CallToolResult:
    """One designator of a stored BOM cross-reference.

    Args:
        crossref: the id crossref_bom returned.
        ref: the reference designator, e.g. 'C12'.
    """
    stored = _stored_crossref(crossref)
    full = stored["full"]
    found = [_full_line(full["lines"], line) for line in full["lines"]
             if line["ref"] == ref or ref in (line.get("_refs") or ())]
    if not found:
        refs = [line["ref"] for line in full["lines"]]
        raise KelvinError(Reason.NOT_FOUND,
                          f"no line {ref!r} in BOM cross-reference {crossref} — it holds "
                          f"{len(refs)} line(s): {', '.join(refs[:20])}"
                          + (" …" if len(refs) > 20 else ""))
    line = found[0]
    payload: dict = {"mode": "bom", "lines": [line], "total": 1,
                     "sourced": 1 if line["mpn"] else 0, "caveat": full["caveat"]}
    if full.get("targetManufacturer"):
        payload["targetManufacturer"] = full["targetManufacturer"]
    listing = []
    for c in line.get("candidates") or []:
        bits = [f"  {c['mpn']} ({c.get('manufacturer')})"]
        if c.get("status"):
            bits.append(f"{c['status']}/{c.get('grade')} penalty {c.get('penalty')}")
            off = [_verdict_text(p) for p in c.get("params") or []
                   if p.get("verdict") != "pass"]
            if off:
                bits.append("; ".join(off))
        else:
            bits.append(f"unranked, matched by {c.get('_match')}")
        listing.append("  ".join(bits) + "".join(f"\n      - {n}" for n in c.get("notes") or []))
    return _result(
        f"{ref} in {stored['name']} (BOM row {line['_identification']['bomRow']}): "
        f"{line['status']}"
        + (f", original {line['originalMpn']}" if line.get("originalMpn") else "")
        + (f" -> {line['mpn']} ({line.get('manufacturer')})" if line.get("mpn") else "")
        + f"\n{line.get('notes') or ''}"
        + ("\n" + "\n".join(listing) if listing else "\n  (no candidates)"),
        payload)


@_sync_tool(
    POOL_LIGHT,
    annotations=_BOM_NOTES,
    title="A page of a BOM cross-reference's lines",
    description=(
        "The compact lines of a completed crossref_bom, a page at a time — what crossref_bom "
        "holds back when a BOM is too long to carry inline. Filter by status (exact, "
        "recommended, partial, no_substitute, unsourced). crossref_bom_line(crossref, ref) "
        "returns one line in full."
    ),
    structured_output=False,
)
def crossref_bom_lines(crossref: str, status: str | None = None, offset: int = 0,
                       limit: int = CROSSREF_PAGE_LINES) -> CallToolResult:
    """Compact lines of a stored BOM cross-reference.

    Args:
        crossref: the id crossref_bom returned.
        status: only lines with this status; omitted, every line.
        offset: the first line to return (0-based, after the status filter).
        limit: how many lines to return (1..1000).
    """
    stored = _stored_crossref(crossref)
    full = stored["full"]
    inline = stored["inline"]
    known = ("exact", "recommended", "partial", "no_substitute", "unsourced")
    if status is not None and status not in known:
        raise KelvinError(Reason.INVALID_VALUE,
                          f"status {status!r} is not one of {', '.join(known)}")
    offset, limit = max(0, int(offset)), max(1, min(int(limit), 1000))
    chosen = [line for line in inline if status is None or line["status"] == status]
    page = chosen[offset:offset + limit]
    # A line pointing at an earlier one (_sameAs) is useless without it: the earlier line
    # comes along when it is not on this page.
    refs = {line["ref"] for line in page}
    by_ref = {line["ref"]: line for line in inline}
    extra = [by_ref[line["_sameAs"]] for line in page
             if line.get("_sameAs") and line["_sameAs"] not in refs]
    lines = list({line["ref"]: line for line in extra + page}.values())
    payload: dict = {"mode": "bom", "lines": lines, "total": full["total"],
                     "sourced": full["sourced"],
                     "caveat": (f"Lines {offset + 1}-{offset + len(page)} of {len(chosen)}"
                                + (f" with status {status}" if status else "")
                                + f" of BOM cross-reference {crossref} ({full['total']} lines in "
                                  f"all), compact as in crossref_bom; crossref_bom_line("
                                  f"crossref='{crossref}', ref=<ref>) returns one in full.")}
    if full.get("targetManufacturer"):
        payload["targetManufacturer"] = full["targetManufacturer"]
    more = len(chosen) - offset - len(page)
    return _result(f"{len(page)} line(s) of {len(chosen)}"
                   + (f" ({status})" if status else "") + f" from {stored['name']}"
                   + (f"; {more} more from offset {offset + len(page)}" if more > 0 else ""),
                   payload)


# --- the MCP Apps UI resource -----------------------------------------------

# --- prompts ------------------------------------------------------------------
# Reusable starting points for the questions this catalogue exists to answer. Any MCP client can
# list them; they only tell the model WHICH tools to use and in what order — every verdict still
# comes from the tools.

# Argument descriptions travel in prompts/list, so a client can show what each one is for.
from typing import Annotated                       # noqa: E402

from pydantic import Field                          # noqa: E402

_MPN_ARG = Annotated[str, Field(description="The manufacturer part number, e.g. IRF540N")]
_FAMILY_OPT = Annotated[str, Field(description="Optional: mosfet, capacitor, magnetic, ... "
                                               "(found from an exact part number when left out)")]
_FAMILY_ARG = Annotated[str, Field(description="mosfet, diode, capacitor, resistor, magnetic, "
                                               "controller, igbt, bjt, varistor, analog, timing "
                                               "or connector")]
_MAKERS_ARG = Annotated[str, Field(description="Optional: comma-separated manufacturers to take "
                                               "substitutes from, e.g. 'Würth Elektronik, TDK'")]


@mcp.prompt(title="Find a replacement for a part")
def find_replacement(mpn: _MPN_ARG, family: _FAMILY_OPT = "",
                     target_manufacturers: _MAKERS_ARG = "") -> str:
    """Second source / drop-in replacement for one part number, with per-parameter verdicts."""
    fam = f" (family: {family})" if family else ""
    makers = ("" if not target_manufacturers else
              f" Restrict substitutes to {target_manufacturers} (target_manufacturers).")
    return (f"Find replacements for {mpn}{fam}.{makers} Call cross_reference with mpn={mpn!r}"
            + (f" and family={family!r}" if family else
               " (leave the family out: it is found from an exact part number; if Kelvin answers "
               "that the number is partial or ambiguous, call part_details with the family it "
               "names to pick the exact part)")
            + ". Report each substitute's grade, the parameters that fail or are unverified, and "
            "the datasheet links from the result. When the original's own record is incomplete "
            "(the honesty cap), say so plainly instead of calling anything a drop-in.")


@mcp.prompt(title="Replace an obsolete or last-time-buy part")
def replace_obsolete(mpn: _MPN_ARG, family: _FAMILY_OPT = "",
                     target_manufacturers: _MAKERS_ARG = "") -> str:
    """An end-of-life / last-time-buy part: confirm what the catalogue says about it, then find
    in-production substitutes."""
    fam = f", family={family!r}" if family else ""
    return (f"{mpn} is end of life or on last-time buy. 1) part_details(mpn={mpn!r}{fam}) and "
            f"report the lifecycle status its record states (or that it states none). "
            f"2) cross_reference(mpn={mpn!r}{fam}"
            + (f", target_manufacturers=[{', '.join(repr(m.strip()) for m in target_manufacturers.split(',') if m.strip())}]"
               if target_manufacturers else "")
            + ") for substitutes. 3) List the best substitutes with their own lifecycle status "
            "(from their records via part_details), grade, and every failing or unverified "
            "parameter, and the datasheet links. Do not call a substitute in production unless "
            "its record says so.")


@mcp.prompt(name="check_bom", title="Check a BOM for substitutes")
def crossref_bom_prompt(bom: Annotated[str, Field(description=(
        "The BOM: an artifact:// reference or file path where this server reads BOM files, "
        "or pasted lines of part numbers (one per line, optionally with the designator)"))],
                        target_manufacturers: _MAKERS_ARG = "") -> str:
    """Second sources for every line of a bill of materials."""
    makers = (f" into {target_manufacturers} (target_manufacturers)" if target_manufacturers
              else "")
    if mcp._tool_manager.get_tool("crossref_bom") is not None:
        route = ("If it is a file reference, call crossref_bom on it — it identifies every line and "
                 "answers in one table; summarise totals and the lines worth a look rather than "
                 "re-listing it. If it is pasted text, call cross_reference once per part number.")
    else:
        route = ("This server takes no BOM files, so call cross_reference once per part number "
                 "(the family may be left out for an exact part number).")
    return (f"Cross-reference this BOM{makers}:\n{bom}\n\n{route} For each line report whether "
            f"the part was found, the best substitute with its grade, and anything failing or "
            f"unverified. A part Kelvin cannot find is reported as such, never guessed.")


@mcp.prompt(title="Shortlist parts for a requirement")
def shortlist_parts(family: _FAMILY_ARG, requirement: Annotated[str, Field(
        description="The requirement in plain words, e.g. '100 V, 20 A, under 10 mOhm'")]) -> str:
    """Rank real parts against a plain-language requirement."""
    return (f"Shortlist {family} parts for: {requirement}. Call describe_family({family!r}) for "
            f"the requirement keys recommend_parts needs and its example call. If the requirement "
            f"gives every required key, call recommend_parts with them in SI base units; if it "
            f"leaves one open (e.g. no on-resistance limit), do not invent one — use search_parts "
            f"with filters on what was given and say which limit was left open. Quote datasheet "
            f"links from the results and say which requirement each candidate meets with least "
            f"margin.")


@mcp.prompt(title="What is available for a spec")
def spec_landscape(family: _FAMILY_ARG, spec: Annotated[str, Field(
        description="The numeric spec, e.g. 'rds_on' or 'on-resistance'")]) -> str:
    """How a spec is spread across the catalogue before choosing a value."""
    return (f"Show how {spec} is distributed across {family} parts: describe_family({family!r}) "
            f"for the numeric field that holds it, then spec_distribution, and report how many "
            f"parts state the value at all. Do not treat unstated values as zero.")


@mcp.resource(
    UI_PICKER_URI,
    name="kelvin-picker",
    title="Kelvin candidate picker",
    mime_type=UI_RESOURCE_MIME,
)
def picker_widget() -> str:
    """Ranked-candidate picker: sortable spec table, per-parameter verdict pills,
    the ranker's notes, and a 'use this' action that reports the choice back to
    the model. Shared by search_parts, recommend_parts and cross_reference —
    they all return the same shape and pose the same question.

    MCP App resources render in a deny-by-default CSP iframe, so the widget is
    built as ONE self-contained file (vite-plugin-singlefile).
    """
    bundle = UI_BUNDLES[UI_PICKER_URI]
    if not bundle.exists():                                     # pragma: no cover
        raise FileNotFoundError(
            f"{bundle} missing -- build the widget first: cd mcp && npm install && npm run build")
    return bundle.read_text(encoding="utf-8")


@mcp.resource(
    UI_CROSSREF_URI,
    name="kelvin-crossref-table",
    title="Kelvin BOM cross-reference",
    mime_type=UI_RESOURCE_MIME,
)
def crossref_widget() -> str:
    """crossref_bom's result as a table: one row per group of designators with the same
    answer, sectioned by status, sortable and filterable; selecting a row reports it back to
    the model. The table is the tool's result drawn as it is, so the reply does not have to
    re-type it."""
    bundle = UI_BUNDLES[UI_CROSSREF_URI]
    if not bundle.exists():                                     # pragma: no cover
        raise FileNotFoundError(
            f"{bundle} missing -- build the widget first: cd mcp && npm install && npm run build")
    return bundle.read_text(encoding="utf-8")


import api as _api                                # noqa: E402

_api.register(mcp, sys.modules[__name__])


def build_app():
    """Starlette app with CORS.

    Browser-resident MCP hosts fetch /mcp from page JavaScript, so without these headers the
    connection dies at the preflight — and the streamable transport additionally needs to READ
    `Mcp-Session-Id` off the response, which cross-origin JS cannot do unless it is exposed.
    """
    from starlette.middleware.cors import CORSMiddleware

    if PUBLIC_MODE and not os.environ.get("KELVIN_ARTIFACT_BASE", "").strip():
        for tool in BOM_TOOLS:
            mcp.remove_tool(tool)
        UI_BUNDLES.pop(UI_CROSSREF_URI, None)
        mcp._resource_manager._resources.pop(UI_CROSSREF_URI, None)
    else:
        WORK.start_sweeper()
    _instrument_calls()
    assert_widgets_resolve()
    app = mcp.streamable_http_app()
    app.add_exception_handler(Exception, _uncaught)
    app.add_middleware(
        CORSMiddleware,
        allow_origins=["*"],          # tighten to your host origins in production
        allow_methods=["GET", "POST", "DELETE", "OPTIONS"],
        allow_headers=["*"],
        expose_headers=["Mcp-Session-Id"],
    )
    return app


if __name__ == "__main__":
    import uvicorn

    uvicorn.run(build_app(), host=mcp.settings.host, port=mcp.settings.port)
