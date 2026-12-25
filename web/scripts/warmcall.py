#!/usr/bin/env python3
"""One GET against a Kelvin server's own port, for prewarm-mcp.sh (stdlib only). Piped to the box over
   ssh (python3 - URL < warmcall.py) so it can reach the loopback ports.

   Exit 0: answered 200. Exit 75 (EX_TEMPFAIL): 503 with a Retry-After header, which the server sends
   only where the same request can succeed later with nothing changed (mcp/errors.py RETRY_AFTER,
   NOT_READY among them). Exit 1: anything else, e.g. a 503 without it (unreadable catalogue)."""
import sys
import urllib.error
import urllib.request

try:
    urllib.request.urlopen(urllib.request.Request(
        sys.argv[1], headers={"User-Agent": "kelvin-release-check/1"}), timeout=600).read()
except urllib.error.HTTPError as error:
    print(f"{sys.argv[1]} answered {error.code}: {error.read(500).decode(errors='replace')}",
          file=sys.stderr)
    sys.exit(75 if error.code == 503 and error.headers.get("Retry-After") else 1)
except OSError as error:
    print(f"{sys.argv[1]}: {error}", file=sys.stderr)
    sys.exit(1)
