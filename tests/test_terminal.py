"""Run with python3 tests/test_terminal.py [path/to/bluebookosd]. Uses only loopback."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from http.client import HTTPConnection
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
HOST = "127.0.0.1"
PROGRAM = """
function main(argv, cwd) {
  if (argv[0] === "fail") return {stderr: "bad input", code: 7};
  return JSON.stringify([cwd, ...argv]);
}
"""


class Model(BaseHTTPRequestHandler):
    def do_POST(self):
        if self.path != "/v1/chat/completions":
            self.send_error(404)
            return
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(request)
        if request["stream"]:
            text = request["messages"][-1]["content"]
            event = {"choices": [{"delta": {"content": "chat " + text}}]}
            data = f"data: {json.dumps(event)}\n\ndata: [DONE]\n\n"
            media_type = "text/event-stream"
        else:
            time.sleep(0.1)  # Keep the first generation in flight during the second request.
            content = json.dumps({"files": {"main.js": PROGRAM}})
            data = json.dumps({"choices": [{"message": {"content": content}, "finish_reason": "stop"}]})
            media_type = "application/json"
        self.send_response(200)
        self.send_header("Content-Type", media_type)
        self.end_headers()
        self.wfile.write(data.encode())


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
        conn = HTTPConnection(HOST, port, timeout=10)
        try:
            conn.request("POST", "/api/input", json.dumps(body), {"Content-Type": "application/json"})
            response = conn.getresponse()
            assert response.status == 200, response.read()
            return json.loads(response.read())
        finally:
            conn.close()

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
        yield send
    finally:
        process.terminate()
        process.wait(timeout=5)


def main(binary):
    with tempfile.TemporaryDirectory() as home, ThreadingHTTPServer((HOST, 0), Model) as server:
        server.requests = []
        model = f"http://{HOST}:{server.server_port}/v1"
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with daemon(binary, home, model) as send:
                assert send('echo "a > b"')["output"] == ["a > b"]
                assert send("ttysize", cols=128, rows=40)["output"] == ["128 40"]
                assert send("busybox ttysize h w", cols=72, rows=30)["output"] == ["30 72"]
                assert send("/bin/printf 'abc' | sha256sum")["output"][0].startswith("ba7816bf")
                assert send('argvcheck "open')["code"] != 0
                assert not server.requests
                commands = ['argvcheck "a b" ""', r'run argvcheck another\ value']
                with ThreadPoolExecutor(2) as clients:
                    a, b = clients.map(send, commands)
                assert a["code"] == b["code"] == 0, (a, b)
                assert json.loads(a["output"][0]) == ["/home/user", "a b", ""]
                assert json.loads(b["output"][0]) == ["/home/user", "another value"]
                assert "history" not in a and "history" not in b
                assert "files" not in send("pwd", cwd=b["cwd"], epoch=b["epoch"])
                assert send("cd /bin")["cwd"] == "/bin"
            with daemon(binary, home, model) as send:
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
        finally:
            server.shutdown()
    print("Terminal cache, concurrent generation, restart and chat checks passed.")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "build/native/bluebookosd")
