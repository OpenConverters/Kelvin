"""deploy-prod.sh and the "is active" checks, run against stand-ins for every remote command.

    python3 web/tests/test_deploy_scripts.py      # or pytest

Nothing here can reach a host: the scripts run from a copy whose host and site names are replaced by
unresolvable ".invalid" ones, HOME (and so the ssh key) is a temporary directory, and ssh, scp, rsync,
curl, npm, ninja, nginx, systemctl and certbot are stubs that come first on PATH. The ssh stub runs
its command on a directory tree playing the box and refuses any absolute path outside it. (ABT #3944)
"""
import json
import os
import pathlib
import subprocess
import tempfile

SCRIPTS = pathlib.Path(__file__).resolve().parent.parent / "scripts"
REAL = {"51.15.253.66": "box.invalid", "https://kelvin.openconverters.com": "https://site.invalid"}

STUBS = {
    "ssh": r'''
cmd="${@: -1}"
echo "ssh $cmd" >> "$T/calls"
[ -z "$SSH_DOWN" ] || exit 255
for p in /etc/nginx /opt/kelvin /cache/kelvin; do cmd="${cmd//$p/$T/box$p}"; done
left="${cmd//$T\/box/@BOX}"
case "$left" in *[\ \'\"=]/etc*|*[\ \'\"=]/opt*|*[\ \'\"=]/cache*) echo "stub: path escapes the box: $cmd" >&2; exit 98;; esac
exec bash -c "$cmd"''',
    "scp": r'''
echo "scp $*" >> "$T/calls"
src="${@: -2:1}"; dst="${@: -1}"; cp "$src" "$T/box${dst#*:}"''',
    "rsync": r'''
echo "rsync $*" >> "$T/calls"
src="${@: -2:1}"; dst="${@: -1}"; mkdir -p "$T/box${dst#*:}"; cp -r "$src." "$T/box${dst#*:}"''',
    "curl": r'''
echo "curl $*" >> "$T/calls"
[ -z "$SITE_DOWN" ] || exit 7
url="${@: -1}"; path="${url#https://site.invalid}"
case "$path" in
  /) exit 0;;
  /kelvin/mosfet.ndjson) printf 206;;
  *) cat "$T/box/opt/kelvin/dist$path";;
esac''',
    "npm": 'echo "npm $*" >> "$T/calls"',
    "ninja": 'echo "ninja $*" >> "$T/calls"',
    "nginx": 'echo "nginx $*" >> "$T/calls"; [ -z "$NGINX_BAD" ]',
    "certbot": 'echo "certbot $*" >> "$T/calls"',
    "systemctl": r'''
echo "systemctl $*" >> "$T/calls"
[ "$1" = is-active ] || exit 0
shift; rc=0
for s in "$@"; do case " $DOWN " in *" $s "*) echo failed; rc=3;; *) echo active;; esac; done
exit $rc''',
}
TLS_VHOST = "server {\n    listen 443 ssl; # managed by Certbot\n    ssl_certificate /x/fullchain.pem;\n}\n"


class Box:
    def __init__(self, d, live_format=33, engine_format=33, vhost=TLS_VHOST):
        self.t = pathlib.Path(d)
        self.repo = self.t / "repo"
        for p in ("bin", "box/etc/nginx/sites-available", "box/etc/nginx/sites-enabled",
                  "box/cache/kelvin", "box/opt", "repo/src", "repo/build-wasm",
                  "repo/web/scripts", "repo/web/dist/assets"):
            (self.t / p).mkdir(parents=True)
        for name, body in STUBS.items():
            f = self.t / "bin" / name
            f.write_text("#!/bin/bash\n" + body + "\n")
            f.chmod(0o755)
        for f in SCRIPTS.iterdir():
            if f.is_file():
                text = f.read_text()
                for real, fake in REAL.items():
                    text = text.replace(real, fake)
                (self.repo / "web/scripts" / f.name).write_text(text)
        (self.repo / "src/Index.cpp").write_text("constexpr uint32_t kFormatVersion = 33;\n")
        (self.repo / "CMakeLists.txt").write_text("# cmake\n")
        (self.repo / ".gitignore").write_text("build-wasm/\nweb/dist/\n")
        (self.repo / "build-wasm/build.ninja").write_text("")
        dist = self.repo / "web/dist"
        (dist / "kelvin.js").write_text(
            f"export default async () => ({{ shard_format_version: () => {engine_format} }})\n")
        (dist / "package.json").write_text('{"type": "module"}')
        (dist / "index.html").write_text("<html>")
        (dist / "assets/a.js").write_text("1")
        (dist / "assets/a.css").write_text("a{}")
        (self.t / "box/cache/kelvin/manifest.json").write_text(json.dumps(
            {"families": {}, **({"formatVersion": live_format} if live_format else {})}))
        # The live shard whose header states the format (bytes 8-11), as deploy-prod.sh reads it.
        if live_format:
            (self.t / "box/cache/kelvin/mosfet.kidx").write_bytes(
                b"KELVIDX\x01" + live_format.to_bytes(4, "little"))
        if vhost is not None:
            self.vhost.write_text(vhost)
            (self.t / "box/etc/nginx/sites-enabled/kelvin").symlink_to(self.vhost)
        self.git("init", "-q")
        self.git("add", "-A")
        self.git("-c", "user.name=t", "-c", "user.email=t@localhost", "commit", "-qm", "x")

    @property
    def vhost(self):
        return self.t / "box/etc/nginx/sites-available/kelvin"

    def git(self, *a):
        subprocess.run(["git", "-C", str(self.repo), *a], check=True, capture_output=True)

    def run(self, script="deploy-prod.sh", *args, **env):
        (self.t / "calls").write_text("")
        return subprocess.run(
            ["bash", str(self.repo / "web/scripts" / script), *args], capture_output=True, text=True,
            env={**os.environ, "PATH": f"{self.t}/bin:{os.environ['PATH']}", "T": str(self.t),
                 "HOME": str(self.t), "SSH_DOWN": "", "SITE_DOWN": "", "NGINX_BAD": "", "DOWN": "",
                 **env})

    @property
    def calls(self):
        return (self.t / "calls").read_text()


def deploy(expect_ok, why="", copied=None, prepare=None, env=None, **box):
    with tempfile.TemporaryDirectory() as d:
        b = Box(d, **box)
        if prepare:
            prepare(b)
        r = b.run(**(env or {}))
        assert (r.returncode == 0) == expect_ok, r.stdout + r.stderr
        assert why in r.stdout + r.stderr, r.stdout + r.stderr
        if copied is not None:
            assert ("rsync" in b.calls) == copied, b.calls
        return b.vhost.read_text() if b.vhost.exists() else None, b.calls


def test_good_deploy_leaves_the_tls_vhost_alone():
    vhost, calls = deploy(True, "deploy verified", copied=True)
    assert vhost == TLS_VHOST
    assert "scp" not in calls and "certbot" not in calls and "nginx -t" not in calls


def test_format_mismatch_is_refused_before_the_copy():
    deploy(False, "v33, the live shards are v31", copied=False, live_format=31)
    deploy(False, "could not read the live shards", copied=False, live_format=None)
    deploy(False, "WASM build is stale", copied=False, engine_format=32, live_format=32,
           env={"SKIP_WASM_BUILD": "1"})
    deploy(False, "could not read", copied=False, env={"SSH_DOWN": "1"})


def test_uncommitted_engine_sources_are_refused_before_the_build():
    for path in ("src/Index.cpp", "src/New.hpp", "CMakeLists.txt", "web/src.js"):
        def dirty(b, path=path):
            with open(b.repo / path, "a") as f:
                f.write("// uncommitted\n")
        _, calls = deploy(False, path, copied=False, prepare=dirty)
        assert "ninja" not in calls and "npm" not in calls
    # "git could not say" is not "clean"
    deploy(False, "git status failed", copied=False,
           prepare=lambda b: (b.repo / ".git/HEAD").write_text("broken"))


def test_a_site_that_does_not_answer_is_a_failure():
    deploy(False, "does not answer", copied=True, env={"SITE_DOWN": "1"})
    deploy(False, "does not answer", copied=True, env={"SITE_DOWN": "1", "SKIP_NGINX": "1"})


def test_first_install_and_a_rejected_vhost():
    vhost, calls = deploy(True, "deploy verified", vhost=None)
    assert vhost and "listen 80;" in vhost and "certbot" in calls
    vhost, calls = deploy(False, "previous state is restored", vhost=None, env={"NGINX_BAD": "1"})
    assert vhost is None and "certbot" not in calls
    plain = "server { listen 80; }\n"
    vhost, _ = deploy(False, "previous state is restored", vhost=plain, env={"NGINX_BAD": "1"})
    assert vhost == plain


def test_require_active():
    script = ('SSH=ssh; HOST=box.invalid; set -euo pipefail; '
              'source "$(dirname "$0")/services-active.sh"; '
              'require_active one two || exit 1; echo fine\n')
    with tempfile.TemporaryDirectory() as d:
        b = Box(d)
        (b.repo / "web/scripts/probe.sh").write_text(script)
        for env, ok in (({}, True), ({"DOWN": "two"}, False), ({"DOWN": "one two"}, False),
                        ({"SSH_DOWN": "1"}, False)):
            r = b.run("probe.sh", **env)
            assert (r.returncode == 0) == ok and ("fine" in r.stdout) == ok, (env, r)


def test_prewarm_fails_when_a_service_is_down():
    with tempfile.TemporaryDirectory() as d:
        b = Box(d)
        remote = b.t / "bin/timeout"          # the remote describe_family call
        remote.write_text("#!/bin/bash\ncat > /dev/null\n")
        remote.chmod(0o755)
        assert b.run("prewarm-mcp.sh", "mosfet").returncode == 0
        for down in ("moebius-kelvin", "kelvin-mcp-public moebius-kelvin"):
            r = b.run("prewarm-mcp.sh", "mosfet", DOWN=down)
            assert r.returncode == 1 and "not active" in r.stderr, r


def _tool(b, name, body):
    f = b.t / "bin" / name
    f.write_text("#!/bin/bash\n" + body + "\n")
    f.chmod(0o755)


def test_prewarm_waits_out_a_busy_server_and_nothing_else():
    """The remote call answers with the exit codes of `codes` in turn, then 0 (75 = busy)."""
    for codes, tries, ok, pauses in (("75 75", "10", True, 2), ("75 75 75", "3", False, 2),
                                     ("1", "10", False, 0), ("75 1", "10", False, 1)):
        with tempfile.TemporaryDirectory() as d:
            b = Box(d)
            _tool(b, "sleep", 'echo "sleep $1" >> "$T/calls"')
            (b.t / "codes").write_text("\n".join(codes.split()) + "\n")
            _tool(b, "timeout", 'cat > /dev/null\n'
                  'c=$(head -1 "$T/codes"); sed -i 1d "$T/codes"; exit ${c:-0}')
            r = b.run("prewarm-mcp.sh", "mosfet", BUSY_TRIES=tries)
            assert (r.returncode == 0) == ok, (codes, r)
            assert b.calls.count("sleep 15") == pauses, (codes, b.calls)
            assert ok or "pre-warm FAILED: mosfet on port 8412" in r.stderr, r


def test_warmcall_tells_busy_from_broken():
    import http.server
    import sys
    import threading
    answers = {"/ok": (200, None), "/busy": (503, "5"), "/broken": (503, None), "/gone": (404, None)}

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            status, retry = answers[self.path]
            self.send_response(status)
            if retry:
                self.send_header("Retry-After", retry)
            self.end_headers()

        def log_message(self, *_args):
            pass

    server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        for path, code in (("/ok", 0), ("/busy", 75), ("/broken", 1), ("/gone", 1)):
            r = subprocess.run([sys.executable, str(SCRIPTS / "warmcall.py"),
                                f"http://127.0.0.1:{server.server_port}{path}"], capture_output=True)
            assert r.returncode == code, (path, r)
    finally:
        server.shutdown()
        server.server_close()


def verify(answers, **env):
    """ship-sitemaps.sh --verify over three listed parts. `answers`: path -> what the site says each
    time it is asked, the last one for ever ("busy" = 503 + Retry-After); 200 when not named."""
    with tempfile.TemporaryDirectory() as d:
        b = Box(d)
        maps = b.t / "maps"
        maps.mkdir()
        (maps / "build.json").write_text("{}")
        (maps / "sitemap.xml").write_text("<x/>")
        (maps / "sitemap-mosfet-1.xml").write_text(
            "".join(f"<loc>https://site.invalid/part/mosfet/{p}</loc>" for p in "ABC"))
        (b.t / "answers").mkdir()
        for path, says in answers.items():
            (b.t / "answers" / path.replace("/", "_")).write_text("\n".join(says) + "\n")
        _tool(b, "sleep", 'echo "sleep $1" >> "$T/calls"')
        _tool(b, "curl", r'''
echo "curl $*" >> "$T/calls"
headers=/dev/null; url="${@: -1}"
while [ $# -gt 0 ]; do [ "$1" = -D ] && headers="$2"; shift; done
path="${url#https://site.invalid}"; f="$T/answers/${path//\//_}"; says=200
if [ -f "$f" ]; then says=$(head -1 "$f"); [ "$(wc -l < "$f")" -gt 1 ] && sed -i 1d "$f"; fi
case "$says" in
  none) exit 7;;
  busy) printf 'HTTP/2 503\r\nretry-after: 5\r\n\r\n' > "$headers"; printf 503;;
  *) printf 'HTTP/2 %s\r\n\r\n' "$says" > "$headers"; printf "$says";;
esac''')
        r = b.run("ship-sitemaps.sh", "--verify", str(maps), **env)
        return r.returncode, r.stdout + r.stderr, b.calls.count("sleep 15")


def test_the_part_page_check_waits_out_a_busy_server():
    code, said, pauses = verify({"/sitemap.xml": ["busy", "200"],
                                 "/part/mosfet/B": ["busy", "busy", "200"]})
    assert code == 0 and "verified (3 sampled URLs all 200" in said and pauses == 3, said


def test_the_part_page_check_gives_up_on_a_server_that_stays_busy():
    code, said, pauses = verify({"/part/mosfet/B": ["busy"]}, BUSY_TRIES="4")
    assert code == 1 and "503 (still busy)" in said and "1 of 3" in said and pauses == 3, said
    busy = {f"/part/mosfet/{p}": ["busy"] for p in "ABC"}
    code, said, pauses = verify(busy, BUSY_TOTAL="5")          # the limit of the whole run
    assert code == 1 and "3 of 3" in said and pauses == 5, said


def test_the_part_page_check_does_not_wait_on_a_real_failure():
    for says in ("503", "404", "500", "none"):                 # 503 alone: a stale or missing index
        code, said, pauses = verify({"/part/mosfet/B": [says]})
        assert code == 1 and "1 of 3" in said and pauses == 0, (says, said)
        code, said, pauses = verify({"/sitemap.xml": [says]})
        assert code == 1 and "live /sitemap.xml answered" in said and pauses == 0, (says, said)


def test_the_data_deploy_prewarms_before_it_checks_the_part_pages():
    lines = (SCRIPTS / "deploy-kelvin-data.sh").read_text().splitlines()

    def at(call):
        return next(i for i, l in enumerate(lines) if call in l and not l.lstrip().startswith("#"))
    assert (at("=== WINDOW CLOSED") < at('scripts/prewarm-mcp.sh"')
            < at('scripts/ship-sitemaps.sh" --verify'))


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            fn()
            print("ok", name)
