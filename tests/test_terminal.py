"""Run with python3 tests/test_terminal.py [path/to/bluebookosd]. Uses only loopback."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from http.client import HTTPConnection
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import socket
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
HOST = "127.0.0.1"
PROGRAM = r"""// Usage: argvcheck [ARG...]
// Show the current directory and arguments.
// Example: argvcheck one two
function main(argv, cwd, stdin) {
  if (argv[0] === "fail") return {stderr: "bad input", code: 7};
  return JSON.stringify([cwd, ...argv]);
}
// Check: {"argv":["alpha"],"stdin":"","stdout":"[\"/home/user\",\"alpha\"]"}
// Check: {"argv":["beta"],"stdin":"","stdout":"[\"/home/user\",\"beta\"]"}
"""
CONTEXT_ERROR = {"error": {"type": "exceed_context_size_error", "message": "too long"}}
DONE = b"data: [DONE]\n\n"


def delta(text):
    event = {"choices": [{"delta": {"content": text}}]}
    return ("data: " + json.dumps(event, ensure_ascii=False) + "\n\n").encode()


class Model(BaseHTTPRequestHandler):
    def do_POST(self):
        if self.path != "/v1/chat/completions":
            self.send_error(404)
            return
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(request)
        text = request["messages"][-1]["content"]
        if text == "context-error":
            self.send_response(400)
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(json.dumps(CONTEXT_ERROR).encode())
            return
        if not request.get("stream"):
            self.send_error(400, "Expected a streaming request")
            return
        if request.get("tools"):
            name, first, rest = text, "chat ", text
        else:
            name = json.loads(text)["program"]
            source = PROGRAM.replace("argvcheck", name)
            if name == "mismatchcheck":
                source = source.replace('["beta"]', '["wrong"]')
            split = source.index("\n  if")
            first, rest = source[:split], source[split:]
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.write(delta(first))
        self.wfile.flush()
        # Only the client reading the first delta can release the tail. A
        # buffering transport times out with an incomplete response and fails.
        if name in self.server.gates and not self.server.gates[name].wait(timeout=5):
            return
        self.wfile.write(delta(rest))
        if name == "truncatedcheck":
            self.wfile.write(b'data: {"choices":[{"delta":{},"finish_reason":"length"}]}\n\n')
        if name == "malformedcheck":
            self.wfile.write(b"data: {bad json}\n\n")
        if name != "interruptedcheck":
            self.wfile.write(DONE)


@contextmanager
def post(port, path, body):
    conn = HTTPConnection(HOST, port, timeout=10)
    try:
        conn.request("POST", path, json.dumps(body), {"Content-Type": "application/json"})
        yield conn
    finally:
        conn.close()


@contextmanager
def daemon(binary, home, model):
    with socket.socket() as sock:
        sock.bind((HOST, 0))
        port = sock.getsockname()[1]
    env = dict(os.environ, BLUEBOOKOS_HOME=home, BLUEBOOKOS_ROOT=str(ROOT))
    process = subprocess.Popen([binary, "--port", str(port), "--llm", model], cwd=ROOT, env=env)

    def send(text, mode="terminal", **state):
        body = {"text": text, **state}
        if mode:
            body["mode"] = mode
        with post(port, "/api/input", body) as conn:
            response = conn.getresponse()
            assert response.status == 200, response.read()
            assert response.headers.get_content_type() == "application/json"
            return json.loads(response.read())

    try:
        for _ in range(200):
            if process.poll() is not None:
                raise RuntimeError("bluebookosd failed to start")
            try:
                assert json.loads(send("info")["output"][0])["endpoint"] == model
                break
            except ConnectionRefusedError:
                time.sleep(0.05)
        else:
            raise TimeoutError("bluebookosd did not become ready")
        yield send, port
    finally:
        process.terminate()
        process.wait(timeout=5)


def check_streams(server, port, send):
    def reply(conn):
        response = conn.getresponse()
        assert response.status == 200, response.read()
        assert response.headers.get_content_type() == "application/x-ndjson"
        assert response.getheader("Cache-Control") == "no-store"
        assert response.getheader("X-Accel-Buffering") == "no"
        return response

    def finish(response, name):
        records = [json.loads(line) for line in response]
        assert records and set(records[-1]) == {"result"}, records
        for record in records[:-1]:
            assert set(record) == {"progress"} and name in record["progress"], record
            assert len(record["progress"]) <= 1024 and "\n" not in record["progress"]
        return records[-1]["result"]

    count = len(server.requests)
    first = {"text": "livecheck first > /home/user/output", "stream": True}
    second = {"text": "othercheck second", "stream": True}
    with post(port, "/api/input", first) as conn:
        response = reply(conn)
        while True:
            preview = json.loads(response.readline())["progress"]
            assert "livecheck" in preview and "line" in preview, preview
            if "function main" in preview:
                break
        with post(port, "/api/input", second) as other:
            server.gates["livecheck"].set()
            a = finish(response, "livecheck")
            b = finish(reply(other), "othercheck")
    assert len(server.requests) == count + 2
    assert a["code"] == b["code"] == 0 and not a["output"], (a, b)
    assert json.loads(send("cat /home/user/output")["output"][0]) == ["/bin", "first"]
    assert json.loads(b["output"][0]) == ["/bin", "second"]
    assert "progress" not in a and "progress" not in b
    with post(port, "/api/input", second) as conn:
        # Nothing was generated on a cache hit, so only the result is sent.
        records = [json.loads(line) for line in reply(conn)]
        assert len(records) == 1 and records[0]["result"]["output"] == b["output"]
    assert len(server.requests) == count + 2
    for name in ("malformedcheck", "interruptedcheck", "truncatedcheck", "mismatchcheck"):
        # Successful installation requires both complete SSE and working examples.
        before = send("ls /var/cache")
        attempts = len(server.requests)
        with post(port, "/api/input", {"text": name, "stream": True}) as conn:
            failed = finish(reply(conn), name)
        assert failed["code"] and failed["output"], failed
        assert len(server.requests) == attempts + 1
        assert send("cat /bin/" + name)["code"]
        assert send("ls /var/cache")["output"] == before["output"]
        assert failed["epoch"] == before["epoch"]


def check_proxy(server, port):
    path = "/v1/chat/completions"
    body = {"stream": True, "tools": [{"type": "function"}],
            "messages": [{"role": "user", "content": "proxy-check"}]}
    count = len(server.requests)
    with post(port, path, body) as conn:
        response = conn.getresponse()
        assert response.status == 200 and response.headers.get_content_type() == "text/event-stream"
        assert response.readline() + response.readline() == delta("chat ")
        server.gates["proxy-check"].set()
        assert response.read() == delta("proxy-check") + DONE
    assert server.requests[count:] == [body]
    body["messages"][0]["content"] = "context-error"
    with post(port, path, body) as conn:
        response = conn.getresponse()
        assert response.status == 400 and response.headers.get_content_type() == "application/json"
        assert json.loads(response.read()) == CONTEXT_ERROR
    assert len(server.requests) == count + 2


def main(binary):
    with tempfile.TemporaryDirectory() as home, ThreadingHTTPServer((HOST, 0), Model) as server:
        with sqlite3.connect(Path(home) / "manuals.sqlite") as manuals:
            manuals.executescript("""
                CREATE TABLE manuals(name TEXT, section TEXT, text TEXT, source TEXT);
                CREATE TABLE catalog(name TEXT, section TEXT, package TEXT, source TEXT);
                INSERT INTO manuals VALUES ('ls','1','Linux file listing','Debian'),
                                           ('argvcheck','3','library call','Debian'),
                                           ('argvcheck','1','Show arguments','Debian');
                INSERT INTO catalog VALUES ('rare','8','rare','https://manpages.debian.org/rare');
            """)
            manuals.execute("UPDATE manuals SET text=text||? WHERE section='1' AND name='argvcheck'",
                            ("•" * 50000,))
        manuals.close()
        server.requests = []
        server.gates = {name: threading.Event() for name in ("livecheck", "proxy-check")}
        model = f"http://{HOST}:{server.server_port}/v1"
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with daemon(binary, home, model) as (send, port):
                assert send('echo "a > b"')["output"] == ["a > b"]
                assert send("ttysize", cols=128, rows=40)["output"] == ["128 40"]
                assert send("busybox ttysize h w", cols=72, rows=30)["output"] == ["30 72"]
                assert send("/bin/printf 'abc' | sha256sum")["output"][0].startswith("ba7816bf")
                assert send('argvcheck "open')["code"] != 0
                assert send("man ls")["output"] == send("ls --help")["output"]
                assert "Linux file listing" in send("man --linux ls")["output"][0]
                assert "library call" in send("man 3 argvcheck")["output"][0]
                assert "Show arguments" in send("man argvcheck")["output"][0]
                assert "https://manpages.debian.org/rare" in send("man 8 rare")["output"][0]
                assert send("man 2 argvcheck")["code"]
                assert send("zork --version")["code"] and "tidelock" in send("zork")["output"][0]
                assert "Valve deck" in send("tidelock")["output"][0]
                assert "Tide 0/7" in send("tidelock use drain")["output"][0]
                assert not server.requests
                commands = ['argvcheck "a b" ""', r'run argvcheck another\ value']
                with ThreadPoolExecutor(2) as clients:
                    a, b = clients.map(send, commands)
                assert a["code"] == b["code"] == 0, (a, b)
                assert json.loads(a["output"][0]) == ["/home/user", "a b", ""]
                assert json.loads(b["output"][0]) == ["/home/user", "another value"]
                assert "history" not in a and "history" not in b
                reference = json.loads(server.requests[0]["messages"][-1]["content"])["linux_manual"]
                assert reference["section"] == "1" and reference["text"].startswith("Show arguments")
                assert reference["truncated"] and len(reference["text"].encode()) <= 65536
                assert "files" not in send("pwd", cwd=b["cwd"], epoch=b["epoch"])
                assert send("cd /bin")["cwd"] == "/bin"
            with daemon(binary, home, model) as (send, port):
                assert "Tide 0/7" in send("tidelock look")["output"][0]
                for line in ["man argvcheck", "argvcheck -h", "argvcheck --help", "help argvcheck",
                             "how do i use command argvcheck", "ask how do i use command argvcheck"]:
                    assert send(line)["output"][0].startswith("Usage: argvcheck [ARG...]")
                reply = send("/bin/argvcheck updated")
                assert json.loads(reply["output"][0]) == ["/bin", "updated"], reply
                reply = send("run argvcheck fail", None)
                assert reply["code"] == 7 and "bad input" in reply["output"]
                assert len(server.requests) == 1 and not server.requests[0].get("tools")
                assert send("ask what's new?")["assistant"] == "chat what's new?"
                assert send("ls", "chat")["assistant"] == "chat ls"
                default = send("argvcheck world", None)
                assert json.loads(default["output"][0]) == ["/bin", "world"]
                assert "history" not in default and len(server.requests) == 3
                check_streams(server, port, send)
                check_proxy(server, port)
        finally:
            server.shutdown()
    print("Terminal cache, concurrent generation, restart, chat and live streaming checks passed.")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "build/native/bluebookosd")
