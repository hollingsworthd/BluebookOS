"""Exercise the loopback PTY and simulate the trusted nginx handoff with /bin/cat."""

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


def test_host(binary):
    with tempfile.TemporaryDirectory() as home, socket.socket() as address:
        address.bind(("127.0.0.1", 0))
        port = address.getsockname()[1]
        address.close()
        daemon = subprocess.Popen(
            [binary, "--port", str(port), "--terminal", "/bin/cat"],
            cwd=Path(__file__).resolve().parents[1],
            env=dict(os.environ, BLUEBOOKOS_HOME=home),
        )

        def post(status, *, lan=False, owner=True, origin=None, **body):
            host = f"book.local:{port}" if lan else f"localhost:{port}"
            headers = {"Host": host, "Content-Type": "application/json",
                       "Origin": origin or ("https://" if lan else "http://") + host}
            if lan:
                headers["X-BluebookOS-Client"] = "192.168.1.20"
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
                assert res.status == status, (res.status, status, raw)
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
            cmd = dict(type="open", cols=80, rows=24)
            post(403, owner=False, **cmd)
            post(403, owner=False, type="visitors")
            post(403, origin="https://other.local", **cmd)
            post(400, type="open")
            local = post(200, **cmd)["token"]
            post(204, token=local, type="resize", cols=100, rows=40)
            post(204, token=local, type="input", data="echo from test\n")
            assert b"echo from test" in post(200, token=local, type="read")
            post(410, lan=True, token=local, type="read")
            post(204, token=local, type="close")
            post(410, token=local, type="read")

            pending = post(202, lan=True, **cmd)["pending"]
            post(202, type="status", lan=True, pending=pending)
            post(410, type="input", lan=True, token=pending, data="x")
            visitor, = post(200, type="visitors")["visitors"]
            assert not visitor["active"] and visitor["address"] == "192.168.1.20"
            post(403, lan=True, type="visitors")
            post(403, lan=True, type="allow", id=visitor["id"])
            post(204, type="allow", id=visitor["id"])
            token = post(200, lan=True, type="status", pending=pending)["token"]
            post(410, lan=True, type="status", pending=pending)
            post(204, lan=True, type="input", token=token, bytes=[65, 10])
            assert b"A" in post(200, lan=True, token=token, type="read")
            post(204, type="deny", id=visitor["id"])
            post(410, type="read", lan=True, token=token)
            pending = post(202, lan=True, **cmd)["pending"]
            post(204, type="close", lan=True, pending=pending)
            assert not post(200, type="visitors")["visitors"]
            print("Local PTY, LAN approval, separation, cancellation and disconnect passed.")
        finally:
            daemon.terminate()
            daemon.wait(timeout=5)


if __name__ == "__main__":
    test_host(Path(sys.argv[1] if len(sys.argv) > 1 else "build/native/bluebookosd").resolve())
