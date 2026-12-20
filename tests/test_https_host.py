"""Run the deployed HTTPS proxy and direct visitor PTYs entirely on loopback.

python3 tests/test_https_host.py [path/to/bluebookosd]
Set BLUEBOOKOS_NGINX to an nginx build with the HTTP SSL module.
"""

from contextlib import contextmanager
import errno
from http.client import HTTPConnection, HTTPSConnection
import json
import os
from pathlib import Path
import re
import socket
import ssl
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
NGINX = os.environ.get("BLUEBOOKOS_NGINX", ROOT / "build/tools/nginx-1.28.2/objs/nginx")


def shared_port():
    # The daemon checks the port in Host and Origin. Reserve the same port on
    # separate loopback addresses without changing either service's port logic.
    for _ in range(20):
        with socket.socket() as local, socket.socket(socket.AF_INET6) as lan:
            local.bind(("127.0.0.1", 0))
            port = local.getsockname()[1]
            try:
                lan.bind(("::1", port))
                return port
            except OSError as error:
                if error.errno != errno.EADDRINUSE:
                    raise
    raise RuntimeError("Could not reserve a shared IPv4/IPv6 loopback port")


def configure_proxy(tmp, port):
    tls = tmp / "tls"
    tls.mkdir()
    cert = tls / "server.crt"
    # Verify the temporary certificate against ::1. Set the HTTP Host header
    # explicitly so the test never resolves book.local via DNS or mDNS.
    subprocess.run([
        "openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-nodes", "-days", "1", "-subj", "/CN=book.local",
        "-addext", "subjectAltName=DNS:book.local,IP:::1",
        "-keyout", tls / "server.key", "-out", cert,
    ], check=True, stdout=subprocess.DEVNULL)
    template = (ROOT / "deploy/bluebookos-lan.conf").read_text()
    listener = "listen [::1]:9601 ssl;\n        allow ::1;"
    config = template.replace("@HOST@", "book.local").replace("@LAN@", listener)
    (tmp / "nginx.conf").write_text(config.replace("9601", str(port)))
    return ssl.create_default_context(cafile=str(cert))


@contextmanager
def server(argv, probe, **options):
    process = subprocess.Popen(argv, cwd=ROOT, **options)
    try:
        for _ in range(200):
            if process.poll() is not None:
                raise RuntimeError(f"{argv[0]} exited during startup")
            try:
                probe()
                break
            except ConnectionRefusedError:
                time.sleep(.05)
        else:
            raise TimeoutError(f"{argv[0]} did not start")
        yield
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def check_https(binary, tmp):
    port = shared_port()
    context = configure_proxy(tmp, port)
    domain = f"book.local:{port}"
    origin = "https://" + domain

    def request(path, status, body=None, *, local=False, headers=None):
        if local:
            conn = HTTPConnection("127.0.0.1", port, timeout=5)
            host = f"127.0.0.1:{port}"
        else:
            conn = HTTPSConnection("::1", port, timeout=5, context=context)
            host = domain
        fields = {"Host": host}
        if body is not None:
            fields["Content-Type"] = "application/json"
            fields["Origin"] = "http://" + host if local else origin
        fields.update(headers or {})
        try:
            conn.request("GET" if body is None else "POST", path,
                         None if body is None else json.dumps(body), fields)
            res = conn.getresponse()
            data = res.read()
            assert res.status == status, (path, res.status, status)
            if status == 200 and path in ("/", "/terminal.js"):
                assert "no-store" in res.headers.get_all("Cache-Control", []), path
            if not local:
                assert not res.getheader("Access-Control-Allow-Origin"), path
                assert set(res.headers.get_all("X-Frame-Options", [])) == {"DENY"}, path
            if res.headers.get_content_type() == "application/json" and data:
                return json.loads(data)
            return data
        finally:
            conn.close()

    def host(status, **body):
        return request("/api/pty", status, body, local=True, headers={"X-BluebookOS-Owner": owner})

    def visitor(status, **body):
        return request("/api/pty", status, body)

    daemon = [binary, "--bind", "127.0.0.1", "--port", str(port), "--terminal", "/bin/cat",
              "--lan-terminal", "/bin/cat", "--llm", "http://127.0.0.1:1/v1"]
    env = dict(os.environ, BLUEBOOKOS_ROOT=str(ROOT), BLUEBOOKOS_HOME=str(tmp / "home"))
    nginx = [NGINX, "-e", "stderr", "-p", tmp, "-c", "nginx.conf"]
    with server(daemon, lambda: request("/health", 200, local=True), env=env), \
            server(nginx, lambda: request("/health", 200)):
        launcher = tmp / "home" / f"host-{port}.html"
        assert launcher.stat().st_mode & 0o077 == 0
        owner = re.search(r"#owner=([0-9a-f]+)", launcher.read_text())[1]
        request("/" + launcher.name, 404)
        opening = {"type": "open", "cols": 80, "rows": 24}
        request("/api/pty", 403, opening, local=True)
        request("/api/pty", 403, {"type": "visitors"}, local=True)
        request("/api/pty", 403, {"type": "visitors"}, local=True,
                headers={"X-BluebookOS-Owner": "invalid"})
        page = request("/", 200)
        assert page == request("/", 200, local=True)
        assert b"<title>BluebookOS</title>" in page
        assert b'href="/licenses.txt"' in page
        assert b"WinJS" in request("/licenses.txt", 200)
        for path in ("/terminal.js", "/vendor/xterm.js", "/vendor/xterm.css",
                     "/vendor/addon-fit.js", "/vendor/addon-search.js", "/vendor/addon-web-links.js"):
            assert path.encode() in page, path
            asset = request(path, 200)
            assert asset and asset == request(path, 200, local=True), path
        assert request("/api/input", 200, {"text": "pwd", "mode": "terminal"})["output"] == ["/home/user"]
        request("/v1/models", 404)
        request("/assets/bluebookos.uni", 404)
        request("/api/pty", 405)
        request("/api/pty", 421, {}, headers={"Host": f"localhost:{port}"})
        request("/api/pty", 403, {}, headers={"Origin": ""})
        request("/api/pty", 403, {}, headers={"Origin": "https://other.local"})
        request("/api/pty", 415, {}, headers={"Content-Type": "text/plain"})

        assert host(200, type="visitors")["visitors"] == []
        # Even the actual owner key cannot grant management rights through nginx.
        forged = {"X-BluebookOS-Client": "127.0.0.1", "X-BluebookOS-Owner": owner}
        local = host(200, **opening)["token"]
        opened = request("/api/pty", 200, opening, headers=forged)
        assert set(opened) == {"token"} and opened["token"]
        token = opened["token"]
        assert token != local
        entry, = host(200, type="visitors")["visitors"]
        assert set(entry) == {"id", "address"} and entry["address"] == "::1"
        assert entry["id"] and entry["id"] != token
        visitor(403, type="visitors")
        visitor(403, type="deny", id=entry["id"])
        request("/api/pty", 403, {"type": "visitors"}, headers=forged)
        request("/api/pty", 403, {"type": "deny", "id": entry["id"]}, headers=forged)
        request("/api/pty", 410, {"type": "read", "token": local}, headers=forged)
        host(410, type="read", token=token)
        visitor(204, type="input", token=token, data="HTTPS PTY\n")
        assert b"HTTPS PTY" in visitor(200, type="read", token=token)

        # Two tabs sharing an address have independent PTYs and lifetimes.
        second = visitor(200, **opening)["token"]
        assert second not in (token, local)
        assert len(host(200, type="visitors")["visitors"]) == 2
        host(204, type="deny", id=entry["id"])
        visitor(410, type="read", token=token)
        remaining, = host(200, type="visitors")["visitors"]
        assert remaining["id"] != entry["id"] and remaining["address"] == "::1"
        visitor(204, type="input", token=second, data="second tab\n")
        output = visitor(200, type="read", token=second)
        assert b"second tab" in output and b"HTTPS PTY" not in output
        visitor(204, type="close", token=second)
        visitor(410, type="read", token=second)
        assert host(200, type="visitors")["visitors"] == []
        host(204, type="close", token=local)


if __name__ == "__main__":
    binary = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "build/native/bluebookosd"
    with tempfile.TemporaryDirectory() as root:
        check_https(binary, Path(root))
    print("Loopback HTTPS assets, proxy boundaries, direct LAN terminals and disconnect passed.")
