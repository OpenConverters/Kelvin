#!/usr/bin/env python3
"""Minimal streamable-HTTP MCP client for release checks and pre-warm (stdlib only).
   Piped to the box over ssh (python3 - URL TOOL ARGS < mcpcall.py) so it can reach the loopback ports.
   python3 mcpcall.py URL TOOL 'JSON-ARGS'   -> prints the tool result JSON, exit 1 on isError."""
import json, sys, urllib.request
url, tool, args = sys.argv[1], sys.argv[2], json.loads(sys.argv[3] if len(sys.argv) > 3 else "{}")
sid = None
def rpc(method, params, id_=None):
    global sid
    body = {"jsonrpc": "2.0", "method": method, "params": params}
    if id_ is not None: body["id"] = id_
    h = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream",
         "User-Agent": "kelvin-release-check/1"}
    if sid: h["Mcp-Session-Id"] = sid
    r = urllib.request.urlopen(urllib.request.Request(url, json.dumps(body).encode(), h), timeout=600)
    sid = r.headers.get("Mcp-Session-Id") or sid
    raw = r.read().decode()
    if id_ is None: return None
    if r.headers.get("Content-Type", "").startswith("text/event-stream"):
        for line in raw.splitlines():
            if line.startswith("data:"):
                m = json.loads(line[5:])
                if m.get("id") == id_: return m
        raise SystemExit("no response in SSE stream")
    return json.loads(raw)
init = rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                          "clientInfo": {"name": "release-check", "version": "1"}}, 1)
rpc("notifications/initialized", {})
res = rpc("tools/call", {"name": tool, "arguments": args}, 2)
if "error" in res: print(json.dumps(res["error"])); sys.exit(1)
r = res["result"]
txt = "\n".join(c.get("text", "") for c in r.get("content", []) if c.get("type") == "text")
print(txt[:4000])
sys.exit(1 if r.get("isError") else 0)
