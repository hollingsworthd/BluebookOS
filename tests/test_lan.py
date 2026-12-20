"""Run locally for address selection, or set BLUEBOOKOS_LAN_TEST_HOST for live checks."""

import http.client
import json
import os
from pathlib import Path
import runpy
import shlex
import shutil
import ssl
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
lan_config = runpy.run_path(str(ROOT / "deploy/bluebookos-lan.py"))["lan_config"]


class GuestToolsTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="guest tools ")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.stage = self.root / "deploy/stage-guest-tools"
        self.stage.parent.mkdir()
        shutil.copyfile(ROOT / "deploy/stage-guest-tools", self.stage)
        self.dest = self.root / "build/guest-tools"
        self.bin = self.root / ".local/bin"
        self.bin.mkdir(parents=True)

    def install(self, *args, success=True):
        result = subprocess.run([sys.executable, self.stage, *args],
                                env={"HOME": str(self.root), "PATH": str(self.bin)},
                                capture_output=True, text=True)
        self.assertEqual(result.returncode == 0, success, result.stderr)

    def guest_args(self, templates=None):
        # Inspect the real gateway's arguments without running systemd or
        # Bubblewrap. The PTY deliberately strips HOME from its environment.
        script = (ROOT / "deploy/bluebookos-guest").read_text()
        if templates is not None:
            script = script.replace("templates=/usr/share/git-core/templates",
                                    f"templates={shlex.quote(str(templates))}")
        self.assertEqual(script.count("exec /usr/bin/systemd-run"), 1)
        script = script.replace("exec /usr/bin/systemd-run", r'printf "%s\0"')
        result = subprocess.check_output(["/bin/sh", "-c", script, self.stage],
                                         env={"PATH": "/usr/bin:/bin"})
        args = result.decode().split("\0")
        subprocess.run(["/bin/sh", "-n", "-c", args[-2]], check=True)
        return args

    def test_individual_readonly_files(self):
        binary = self.bin / "codex"
        binary.write_bytes(b"\x7fELF fixture")
        binary.chmod(0o755)
        opencode = self.root / ".opencode/bin/opencode"
        opencode.parent.mkdir(parents=True)
        shutil.copy(binary, opencode)
        self.install("codex", "opencode")
        self.assertEqual((self.dest / "codex").read_bytes(), binary.read_bytes())
        (self.dest / "auth.json").write_text("private")
        (self.dest / "git").symlink_to(binary)
        args = self.guest_args()
        self.assertIn("--clearenv", args)
        self.assertIn("--unshare-net", args)
        self.assertIn("/opt/bluebookos/bin:/usr/bin:/bin", args)
        mounts = {args[i + 2]: Path(args[i + 1]).resolve()
                  for i, flag in enumerate(args) if flag == "--ro-bind" and
                  args[i + 1].startswith(str(self.root))}
        self.assertEqual(mounts, {f"/opt/bluebookos/bin/{name}": (self.dest / name).resolve()
                                  for name in ("codex", "opencode")})
        binary.write_bytes(b"#!/bin/sh\nexec node /private/cli.js\n")
        self.install("codex", success=False)
        self.install(f"../other={binary}", success=False)
        self.assertEqual((self.dest / "codex").read_bytes(), b"\x7fELF fixture")

    def test_git_package(self):
        # Only the fixture commands are on PATH. No real package downloads.
        (self.bin / "apt-get").write_text('#!/bin/sh\n[ "$*" = "download git" ] && : > git_1.deb\n')
        (self.bin / "dpkg-deb").write_text(r"""#!/bin/sh
set -e
[ "$1" = "-x" ] && [ -f "$2" ]
templates=$3/usr/share/git-core/templates
/bin/mkdir -p "$3/usr/bin" "$templates/info"
printf '\177ELF fixture' > "$3/usr/bin/git"
/bin/chmod +x "$3/usr/bin/git"
echo description > "$templates/description"
echo exclude > "$templates/info/exclude"
echo private > "$templates/other"
""")
        for cmd in self.bin.iterdir():
            cmd.chmod(0o755)
        self.install("--apt-git")
        self.assertEqual({p.name for p in self.dest.iterdir()}, {"git", "git-description", "git-exclude"})
        templates = self.root / "system/git-core/templates"
        for installed in (False, True):
            with self.subTest(system_git=installed):
                if installed:
                    (templates / "info").mkdir(parents=True)
                    (templates / "description").write_text("system")
                    (templates / "info/exclude").write_text("system")
                args = self.guest_args(templates)
                mounts = {args[i + 2]: Path(args[i + 1]).resolve()
                          for i, flag in enumerate(args) if flag == "--ro-bind"}
                self.assertEqual(mounts["/opt/bluebookos/bin/git"], (self.dest / "git").resolve())
                for item in ("description", "info/exclude"):
                    source = self.dest / ("git-" + Path(item).name)
                    self.assertEqual(mounts[str(templates / item)], source.resolve())


class NetworkTest(unittest.TestCase):
    settings = "book.local 192.168.8.0/24 fd00:1::/64"
    links = [{"addr_info": [{"local": "192.168.8.17"}, {"local": "127.0.0.1"},
                            {"local": "192.168.1.17"}, {"local": "2001:db8::1"}, {}]},
             {"addr_info": [{"local": "fd00:1::7", "temporary": True},
                            {"local": "fd00:1::8", "tentative": True}]}]

    def test_listeners_and_client_acl(self):
        host, rules = lan_config(self.settings, self.links)
        self.assertEqual(host, "book.local")
        self.assertEqual([line.strip() for line in rules.splitlines()], [
            "listen 192.168.8.17:9601 ssl;", "listen [fd00:1::7]:9601 ssl;",
            "allow 192.168.8.0/24;", "allow fd00:1::/64;",
        ])

    def test_refuse_unsafe_settings(self):
        for settings in ("book.local", "book.local ::/0", "book.local 0.0.0.0/0",
                         "book.local 127.0.0.0/8", "bad;.local 192.168.8.0/24",
                         self.settings + " 2001:db8::/32"):
            with self.subTest(settings=settings), self.assertRaises(ValueError):
                lan_config(settings, self.links)
        with self.assertRaises(RuntimeError):
            lan_config(self.settings, [])


HOST = os.getenv("BLUEBOOKOS_LAN_TEST_HOST")


@unittest.skipUnless(HOST, "set BLUEBOOKOS_LAN_TEST_HOST for live HTTPS tests")
class LanTest(unittest.TestCase):
    origin = f"https://{HOST}:9601"

    def request(self, path, status, headers=None, body=None, tls=True):
        if tls:
            context = ssl.create_default_context(cafile=os.getenv("BLUEBOOKOS_LAN_TEST_CA"))
            conn = http.client.HTTPSConnection(HOST, 9601, timeout=10, context=context)
        else:
            conn = http.client.HTTPConnection(HOST, 9601, timeout=10)
        try:
            conn.request("GET" if body is None else "POST", path, body, headers or {})
            response = conn.getresponse()
            self.assertEqual(response.status, status, path)
            self.assertNotIn("Access-Control-Allow-Origin", response.headers)
            if status == 308:
                self.assertEqual(response.headers["Location"], self.origin + path)
            return response.read()
        finally:
            conn.close()

    def test_shell(self):
        self.request("/", 308, tls=False)
        self.assertIn(b"<title>BluebookOS</title>", self.request("/", 200))
        self.assertIn(b"new Terminal(", self.request("/terminal.js", 200))
        self.assertTrue(self.request("/vendor/xterm.js", 200))
        self.assertTrue(self.request("/assets/Wallpaper1.png", 200).startswith(b"\x89PNG"))
        self.assertTrue(json.loads(self.request("/health", 200))["ok"])
        self.assertIn("files", json.loads(self.request("/api/state", 200)))
        headers = {"Origin": self.origin, "Content-Type": "application/json"}
        # Empty input exercises the browser POST without changing the session.
        reply = self.request("/api/input", 200, headers, b'{"text":""}')
        self.assertEqual(json.loads(reply)["output"], [])

    def test_boundaries(self):
        self.request("/v1/models", 404)
        self.request("/assets/bluebookos.uni", 404)
        self.request("/health", 421, {"Host": "other.local:9601"})
        self.request("/api/state", 403, {"Origin": "https://other.local"})
        self.request("/api/pty", 403, {}, b"{}")
        self.request("/api/pty", 403, {"Origin": self.origin, "Content-Type": "application/json"},
                     b'{"type":"visitors"}')
        self.request("/api/input", 403, {}, b"{}")
        self.request("/api/input", 403, {"Origin": "https://other.local"}, b"{}")
        self.request("/api/input", 415, {"Origin": self.origin}, b"{}")


if __name__ == "__main__":
    unittest.main()
