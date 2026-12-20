"""Exercise the loopback PTY and simulate the trusted nginx handoff with /bin/cat."""

from contextlib import contextmanager
import http.client
import json
import os
import re
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]


@contextmanager
def host_daemon(binary, *, terminal="/bin/cat", lan_terminal=None):
    with tempfile.TemporaryDirectory() as home, socket.socket() as address:
        address.bind(("127.0.0.1", 0))
        port = address.getsockname()[1]
        address.close()
        args = [binary, "--port", str(port)]
        if terminal:
            args.extend(["--terminal", terminal])
        if lan_terminal:
            args.extend(["--lan-terminal", lan_terminal])
        daemon = subprocess.Popen(args, cwd=ROOT, env=dict(os.environ, BLUEBOOKOS_HOME=home,
                                                          BLUEBOOKOS_ROOT=str(ROOT)))

        def post(status, *, lan=False, owner=True, origin=None, address="192.168.1.20", **body):
            host = f"book.local:{port}" if lan else f"localhost:{port}"
            headers = {"Host": host, "Content-Type": "application/json",
                       "Origin": origin or ("https://" if lan else "http://") + host}
            if lan:
                headers["X-BluebookOS-Client"] = address
            elif owner:
                launcher = Path(home, f"host-{port}.html")
                if not launcher.exists():
                    raise ConnectionRefusedError("No owner launcher")
                assert launcher.stat().st_mode & 0o077 == 0
                headers["X-BluebookOS-Owner"] = re.search(r"#owner=([0-9a-f]{48})", launcher.read_text())[1]
            conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
            try:
                conn.request("POST", "/api/pty", json.dumps(body), headers)
                res = conn.getresponse()
                raw = res.read()
                assert res.status in (status if isinstance(status, tuple) else (status,)), (res.status, status, raw)
                assert not res.getheader("Access-Control-Allow-Origin")
                if res.getheader("Content-Type") == "application/json":
                    return json.loads(raw)
                return raw
            finally:
                conn.close()

        try:
            for _ in range(100):
                if daemon.poll() is not None:
                    raise RuntimeError("Daemon did not start")
                try:
                    assert post(200, type="visitors")["visitors"] == []
                    break
                except ConnectionRefusedError:
                    time.sleep(.05)
            else:
                raise TimeoutError("Daemon did not start")
            yield post
        finally:
            daemon.terminate()
            daemon.wait(timeout=5)


def test_host(binary):
    cmd = dict(type="open", cols=80, rows=24)
    with host_daemon(binary) as post:
        # No visitor executable means no LAN terminal, even if a local one works.
        assert "--lan-terminal" in post(403, lan=True, **cmd)["error"]
        assert not post(200, type="visitors")["visitors"]
        local = post(200, **cmd)["token"]
        post(204, type="close", token=local)

    with tempfile.TemporaryDirectory() as temp:
        # A directory can pass X_OK. Refuse it before issuing a session token.
        with host_daemon(binary, lan_terminal=temp) as post:
            assert "--lan-terminal" in post(500, lan=True, **cmd)["error"]
            assert not post(200, type="visitors")["visitors"]

        # Distinct startup banners prove which executable ran without relying
        # on typed input that a PTY's line discipline can echo by itself.
        def marker(name):
            path = Path(temp, name)
            path.write_text(f"#!/bin/sh\necho {name}\nexec /bin/cat\n")
            path.chmod(0o700)
            return path

        with host_daemon(binary, terminal=marker("owner-cat"), lan_terminal=marker("visitor-cat")) as post:
            for lan, banner in [(True, b"visitor-cat"), (False, b"owner-cat")]:
                token = post(200, lan=lan, **cmd)["token"]
                assert post(200, lan=lan, type="read", token=token).strip() == banner
                post(204, lan=lan, type="close", token=token)

        # Simulate a user service with no interactive PATH setup. Check lookup
        # without invoking any real tools or loading the user's shell config.
        tools = [Path(temp, ".local/bin/codex"), Path(temp, ".opencode/bin/opencode")]
        for tool in tools:
            tool.parent.mkdir(parents=True)
            tool.write_text("#!/bin/sh\nexit 0\n")
            tool.chmod(0o700)
        probe = Path(temp, "path-probe")
        probe.write_text('#!/bin/sh\necho "$#|$PATH"\nexec /bin/cat\n')
        probe.chmod(0o700)
        with patch.dict(os.environ, HOME=temp, SHELL="/bin/sh", ENV="", PATH=temp):
            with host_daemon(binary, terminal=None, lan_terminal=probe) as post:
                token = post(200, **cmd)["token"]
                post(204, type="input", token=token, data="command -v codex\ncommand -v opencode\n")
                output = b""
                for _ in range(8):
                    output += post((200, 204), type="read", token=token)
                    if all(os.fsencode(tool) in output for tool in tools):
                        break
                else:
                    raise AssertionError(output)
                post(204, type="close", token=token)
                token = post(200, lan=True, **cmd)["token"]
                assert post(200, lan=True, type="read", token=token).strip() == b"0|/usr/bin:/bin"
                post(204, lan=True, type="close", token=token)

            # Explicit executables receive their own argv and inherited PATH.
            with host_daemon(binary, terminal=probe) as post:
                token = post(200, **cmd)["token"]
                assert post(200, type="read", token=token).strip() == os.fsencode("0|" + temp)
                post(204, type="close", token=token)

    with host_daemon(binary, lan_terminal="/bin/cat") as post:
        post(403, owner=False, **cmd)
        post(403, owner=False, type="visitors")
        post(403, origin="https://other.local", **cmd)
        post(403, lan=True, origin="https://other.local", **cmd)
        post(400, type="open")
        local = post(200, **cmd)["token"]
        post(204, token=local, type="resize", cols=100, rows=40)
        post(204, token=local, type="input", data="echo from test\n")
        assert b"echo from test" in post(200, token=local, type="read")
        post(410, lan=True, token=local, type="read")

        opened = post(200, lan=True, **cmd)
        assert set(opened) == {"token"} and opened["token"]
        token = opened["token"]
        assert token != local
        visitor, = post(200, type="visitors")["visitors"]
        assert set(visitor) == {"id", "address"} and visitor["address"] == "192.168.1.20"
        assert visitor["id"] and visitor["id"] != token
        post(403, lan=True, type="visitors")
        post(403, lan=True, type="deny", id=visitor["id"])
        post(410, type="read", token=token)
        post(410, lan=True, type="read", token=visitor["id"])
        post(410, lan=True, address="192.168.1.21", type="read", token=token)
        post(204, lan=True, type="input", token=token, bytes=[65, 10])
        assert b"A" in post(200, lan=True, token=token, type="read")

        # Disconnect only the requested visitor. The other terminals stay usable.
        second = post(200, lan=True, address="192.168.1.21", **cmd)["token"]
        assert second not in (local, token)
        assert len(post(200, type="visitors")["visitors"]) == 2
        post(204, type="deny", id=visitor["id"])
        post(410, type="read", lan=True, token=token)
        remaining, = post(200, type="visitors")["visitors"]
        assert remaining["address"] == "192.168.1.21"
        post(204, lan=True, address="192.168.1.21", type="close", token=second)
        assert not post(200, type="visitors")["visitors"]
        post(204, token=local, type="close")
        post(410, token=local, type="read")
        print("Local PTY, direct LAN sessions, isolation and disconnect passed.")


if __name__ == "__main__":
    test_host(Path(sys.argv[1] if len(sys.argv) > 1 else "build/native/bluebookosd").resolve())
