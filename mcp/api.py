"""Public read-only JSON API over the same engine the MCP tools use (ABT #1916).

    GET  /api/v1/families
    GET  /api/v1/part/{family}/{mpn}[?manufacturer=]
    GET  /api/v1/crossref/{family}/{mpn}[?manufacturer=&target_manufacturers=a,b&same_type=&max_results=]
    POST /api/v1/select/{family}     {"requirements": {...}, "options": {...}, "max_results": 12}
    GET  /api/v1/search/{family}[?filters=<json>&sort=<json>&limit=&offset=&with_facets=]
    GET  /api/v1/openapi.json

There is no second implementation: every route calls the MCP tool function of the same name and
returns that tool's structured payload, so a verdict here is the verdict the MCP and the site
give. The wrapper adds only what a URL consumer needs to cite it — `dataVersion` and a
`permalink` — and a closed error shape. Registered from server.py so it shares the engine, the
public host and the telemetry sinks.
"""

from __future__ import annotations

import json
import math
import os
import threading
import time

from starlette.responses import JSONResponse

from errors import HTTP_STATUS, RETRY_AFTER, KelvinError, Reason, public_message

# The `code` of an error answer, by its HTTP status (which errors.HTTP_STATUS gives).
_CODES = {400: "bad_request", 404: "not_found", 413: "too_large", 500: "internal_error",
          503: "unavailable", 504: "timeout"}

INT_MAX = 2**31 - 1          # what the engine's integers hold

API_VERSION = "v1"
_PREFIX = f"/api/{API_VERSION}"
_PUBLIC = {"_permalink": "permalink", "_sourceUrl": "sourceUrl", "_reportUrl": "reportUrl"}

# Per-IP sliding window, in memory only: the address is never written anywhere (the usage log
# and telemetry deliberately carry no IP).
RATE_LIMIT = int(os.environ.get("KELVIN_API_RATE_LIMIT", "60"))      # requests ...
RATE_WINDOW = float(os.environ.get("KELVIN_API_RATE_WINDOW", "60"))  # ... per this many seconds
_hits: dict[str, list[float]] = {}
_hits_lock = threading.Lock()


def _client(request) -> str:
    # Behind nginx the peer is always loopback, so the real client is the last hop it appended.
    forwarded = request.headers.get("x-forwarded-for", "")
    if forwarded:
        return forwarded.split(",")[-1].strip()
    return request.client.host if request.client else "unknown"


def _limited(request) -> float | None:
    """Seconds until the caller may retry, or None when the request is within the limit."""
    if RATE_LIMIT <= 0:
        return None
    now = time.monotonic()
    who = _client(request)
    with _hits_lock:
        window = [t for t in _hits.get(who, ()) if now - t < RATE_WINDOW]
        if len(window) >= RATE_LIMIT:
            _hits[who] = window
            return max(1.0, RATE_WINDOW - (now - window[0]))
        window.append(now)
        _hits[who] = window
        if len(_hits) > 10_000:                      # forget callers whose window has emptied
            for k in [k for k, v in _hits.items() if not v or now - v[-1] >= RATE_WINDOW]:
                del _hits[k]
    return None


def whole_number(name: str, value) -> int:
    """A caller's integer, or INVALID_VALUE: 3.7, true, NaN and 10**400 are refused, not cut."""
    try:
        number = int(value)
        exact = isinstance(value, str) or number == value
    except (TypeError, ValueError, OverflowError):
        exact = False
    if not exact or isinstance(value, bool) or abs(number) > INT_MAX:
        raise KelvinError(Reason.INVALID_VALUE,
                          f"{name} must be a whole number between -{INT_MAX} and {INT_MAX}")
    return number


def json_text(name: str, text: str | bytes):
    try:
        return json.loads(text)
    except (ValueError, RecursionError):
        raise KelvinError(Reason.INVALID_VALUE, f"{name} must be JSON") from None


def json_object(name: str, value) -> dict | None:
    if value is not None and not isinstance(value, dict):
        raise KelvinError(Reason.INVALID_VALUE, f"{name} must be a JSON object")
    return value


def failure(S, error: Exception) -> JSONResponse:
    """The answer for any exception: its status, code and message from its Reason."""
    reason = S.reason_of(error, S.kelvin)
    S.log_fault(error, reason)
    status = HTTP_STATUS[reason]
    retry = RETRY_AFTER.get(reason)
    return JSONResponse({"error": {"code": _CODES[status], "message": public_message(error, reason)}},
                        status_code=status,
                        headers={"Retry-After": str(retry)} if retry else None)


def register(mcp, S) -> None:
    """Add the /api/v1 routes to `mcp`. `S` is the server module (engine, tools, helpers)."""

    base = lambda: "https://" + (S._public_host or "kelvin.openconverters.com")  # noqa: E731

    def public(o):
        """The tools stamp citation fields with a leading underscore (the pipeline contract
        reserves it); on the public API they are ordinary, documented fields."""
        if isinstance(o, dict):
            return {_PUBLIC.get(k, k): public(v) for k, v in o.items()}
        if isinstance(o, list):
            return [public(v) for v in o]
        if isinstance(o, float) and not math.isfinite(o):
            return None          # the engine marks "not stated" as NaN; JSON has no NaN, null is it
        return o

    def error(status: int, code: str, message: str, headers: dict | None = None):
        return JSONResponse({"error": {"code": code, "message": message}}, status_code=status,
                            headers=headers)

    async def run(request, route: str, family: str, pool, call):
        """Rate-limit, run `call` in `pool` (the places its tool uses), wrap the payload."""
        wait = _limited(request)
        if wait is not None:
            return error(429, "rate_limited",
                         f"more than {RATE_LIMIT} requests per {RATE_WINDOW:g} s from this address",
                         {"Retry-After": str(int(wait + 0.999))})
        started = time.monotonic()
        try:
            result = await pool.run(call)
            payload = public(dict(result.structuredContent or {}))
            payload.setdefault("family", family)
            answer = JSONResponse({"dataVersion": S._data_version(), **payload},
                                  headers={"Cache-Control": "public, max-age=300"})
        except Exception as error:                    # noqa: BLE001 — every failure is answered
            S._telemetry("api_" + route, family,
                         {"channel": "api", "ok": False,
                          "reason": S.reason_of(error, S.kelvin).value}, _PREFIX + "/" + route)
            return failure(S, error)
        S._telemetry("api_" + route, payload.get("family"),
                     {"channel": "api", "ok": True, "seconds": round(time.monotonic() - started, 3)},
                     _PREFIX + "/" + route)
        return answer

    @mcp.custom_route(f"{_PREFIX}/families", methods=["GET"])
    async def api_families(request):
        wait = _limited(request)
        if wait is not None:
            return error(429, "rate_limited", "rate limit", {"Retry-After": str(int(wait + 1))})
        return JSONResponse({"dataVersion": S._data_version(), "families": S.kelvin.family_names()},
                            headers={"Cache-Control": "public, max-age=300"})

    @mcp.custom_route(_PREFIX + "/part/{family}/{mpn:path}", methods=["GET"])
    async def api_part(request):
        q = request.query_params
        fam, mpn = request.path_params["family"], request.path_params["mpn"]
        return await run(request, "part", fam, S.POOL_ENGINE,
                         lambda: S.part_details(fam, mpn, q.get("manufacturer"), True))

    @mcp.custom_route(_PREFIX + "/crossref/{family}/{mpn:path}", methods=["GET"])
    async def api_crossref(request):
        q = request.query_params
        fam, mpn = request.path_params["family"], request.path_params["mpn"]
        targets = [t for t in (q.get("target_manufacturers") or "").split(",") if t.strip()]
        same_type = (q.get("same_type", "true").lower() not in ("0", "false", "no"))
        return await run(request, "crossref", fam, S.POOL_XREF, lambda: S.cross_reference(
            fam, mpn, q.get("manufacturer"), targets or None, same_type,
            whole_number("max_results", q.get("max_results", "12"))))

    @mcp.custom_route(_PREFIX + "/select/{family}", methods=["POST"])
    async def api_select(request):
        fam = request.path_params["family"]
        raw = await request.body()

        def select():
            body = json_object("the body", json_text("the body", raw))
            if not body or not isinstance(body.get("requirements"), dict):
                raise KelvinError(Reason.INVALID_VALUE, "the body must be {\"requirements\": {...}}")
            return S.recommend_parts(fam, body["requirements"],
                                     json_object("options", body.get("options")),
                                     whole_number("max_results", body.get("max_results", 12)), False)

        return await run(request, "select", fam, S.POOL_ENGINE, select)

    @mcp.custom_route(_PREFIX + "/search/{family}", methods=["GET"])
    async def api_search(request):
        q = request.query_params
        fam = request.path_params["family"]
        facets = q.get("with_facets", "false").lower() in ("1", "true", "yes")
        return await run(request, "search", fam, S.POOL_ENGINE, lambda: S.search_parts(
            fam, json_text("filters", q["filters"]) if q.get("filters") else None,
            json_text("sort", q["sort"]) if q.get("sort") else None,
            whole_number("limit", q.get("limit", "25")),
            whole_number("offset", q.get("offset", "0")), facets))

    @mcp.custom_route(f"{_PREFIX}/quality", methods=["GET"])
    async def api_quality(request):
        wait = _limited(request)
        if wait is not None:
            return error(429, "rate_limited", "rate limit", {"Retry-After": str(int(wait + 1))})
        doc = S._quality_doc()
        if doc is None:
            return error(503, "unavailable", "no quality report published yet")
        return JSONResponse({"dataVersion": S._data_version(), **doc},
                            headers={"Cache-Control": "public, max-age=3600"})

    @mcp.custom_route(f"{_PREFIX}/openapi.json", methods=["GET"])
    async def api_openapi(_request):
        return JSONResponse(openapi(base()), headers={"Cache-Control": "public, max-age=3600"})


def openapi(server_url: str) -> dict:
    """The OpenAPI 3.1 description of the routes above."""
    family = {"name": "family", "in": "path", "required": True, "schema": {"type": "string"},
              "description": "e.g. capacitor, mosfet, magnetic — see /families"}
    mpn = {"name": "mpn", "in": "path", "required": True, "schema": {"type": "string"}}
    maker = {"name": "manufacturer", "in": "query", "schema": {"type": "string"},
             "description": "needed only when two vendors ship the same MPN"}
    ok = {"description": "The tool payload (same DTO as the MCP tool) plus dataVersion",
          "content": {"application/json": {"schema": {"$ref": "#/components/schemas/Result"}}}}
    err = {"description": "Error", "content": {"application/json": {
        "schema": {"$ref": "#/components/schemas/Error"}}}}
    responses = {"200": ok, **{s: err for s in ("400", "404", "429", "500", "503", "504")}}
    return {
        "openapi": "3.1.0",
        "info": {"title": "Kelvin API", "version": API_VERSION,
                 "description": "Read-only, deterministic power-electronics parts catalogue. "
                                "Values are SI base units; an absent spec is unstated, never 0. "
                                "Every answer carries dataVersion and each part a permalink.",
                 "license": {"name": "CC BY 4.0 (data)", "identifier": "CC-BY-4.0"}},
        "servers": [{"url": server_url}],
        "paths": {
            f"{_PREFIX}/families": {"get": {"operationId": "listFamilies", "responses": {"200": ok}}},
            f"{_PREFIX}/quality": {"get": {"operationId": "dataQuality", "responses": {"200": ok, "503": err}}},
            f"{_PREFIX}/part/{{family}}/{{mpn}}": {"get": {
                "operationId": "getPart", "parameters": [family, mpn, maker], "responses": responses}},
            f"{_PREFIX}/crossref/{{family}}/{{mpn}}": {"get": {
                "operationId": "crossReference",
                "parameters": [family, mpn, maker,
                               {"name": "target_manufacturers", "in": "query",
                                "schema": {"type": "string"}, "description": "comma-separated"},
                               {"name": "same_type", "in": "query", "schema": {"type": "boolean", "default": True}},
                               {"name": "max_results", "in": "query",
                                "schema": {"type": "integer", "default": 12, "maximum": 40}}],
                "responses": responses}},
            f"{_PREFIX}/select/{{family}}": {"post": {
                "operationId": "selectParts", "parameters": [family],
                "requestBody": {"required": True, "content": {"application/json": {"schema": {
                    "type": "object", "required": ["requirements"],
                    "properties": {"requirements": {"type": "object"}, "options": {"type": "object"},
                                   "max_results": {"type": "integer", "default": 12, "maximum": 50}}}}}},
                "responses": responses}},
            f"{_PREFIX}/search/{{family}}": {"get": {
                "operationId": "searchParts",
                "parameters": [family,
                               {"name": "filters", "in": "query", "schema": {"type": "string"},
                                "description": "JSON object, as search_parts"},
                               {"name": "sort", "in": "query", "schema": {"type": "string"}},
                               {"name": "limit", "in": "query", "schema": {"type": "integer", "default": 25}},
                               {"name": "offset", "in": "query", "schema": {"type": "integer", "default": 0}},
                               {"name": "with_facets", "in": "query", "schema": {"type": "boolean"}}],
                "responses": responses}},
        },
        "components": {"schemas": {
            "Result": {"type": "object", "required": ["dataVersion"],
                       "properties": {"dataVersion": {"type": "string"},
                                      "mode": {"enum": ["details", "search", "recommend", "crossref"]},
                                      "family": {"type": "string"}},
                       "additionalProperties": True},
            "Error": {"type": "object", "required": ["error"], "properties": {"error": {
                "type": "object", "required": ["code", "message"],
                "properties": {"code": {"type": "string"}, "message": {"type": "string"}}}}},
        }},
    }
