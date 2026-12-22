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
    deploy(False, "states no shard format", copied=False, live_format=None)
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


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            fn()
            print("ok", name)
