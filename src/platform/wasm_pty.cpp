#include "platform/pty.hpp"

#include <emscripten.h>

// Keep the opaque daemon token and in-flight requests in one browser session.
// No fetch callback holds a pointer into WASM memory after returning to JS.
EM_JS(int, pty_open, (int id, int cols, int rows), {
  const local = ["127.0.0.1", "localhost", "[::1]"].includes(location.hostname);
  if (location.protocol !== "https:" && !(local && location.protocol === "http:")) return 0;
  const sessions = Module["bluebookosPtys"] || (Module["bluebookosPtys"] = new Map());
  const session = {output: [], bytes: 0, ended: false};
  sessions.set(id, session);
  const controller = new AbortController();
  let token;
  const headers = {"Content-Type": "application/json"};
  if (local) headers["X-BluebookOS-Owner"] = sessionStorage.getItem("bluebookosOwner") || "";
  const post = (type, fields = {}) => fetch("/api/pty", {
    mode: "same-origin", redirect: "error", method: "POST",
    headers,
    body: JSON.stringify({type, token, ...fields}),
    signal: type === "read" ? controller.signal : undefined,
    keepalive: type === "close"
  });
  const disconnect = () => {
    if (token) post("close").catch(() => {});
    token = undefined;
  };
  session.close = () => {
    session.ended = true;
    controller.abort();
    disconnect();
    window.removeEventListener("pagehide", session.close);
  };
  window.addEventListener("pagehide", session.close);
  const append = bytes => {
    if (bytes.length) {
      session.output.push(bytes);
      session.bytes += bytes.length;
    }
  };
  const fail = error => {
    if (session.ended) return;
    const text = String(error.message).replace(/[^ -~]/g, " ").slice(0, 256);
    append(new TextEncoder().encode("\r\n[Host terminal: " + text + "]\r\n"));
    session.close();
  };
  // There is at most one outstanding read. Back pressure stops the poll
  // while the terminal is hidden or the UI is waiting for generation.
  let reading = false;
  session.poll = async () => {
    if (!token || reading || session.ended) return;
    reading = true;
    try {
      while (!session.ended && session.bytes < 262144) {
        const response = await post("read");
        if (response.status === 204) continue;
        if (response.status === 410) throw new Error("session ended");
        if (response.status !== 200) throw new Error("read failed");
        append(new Uint8Array(await response.arrayBuffer()));
      }
    } catch (error) {
      fail(error);
    } finally {
      reading = false;
    }
  };
  // Input and resize share a single ordered queue, independent of reads.
  let writes = (async () => {
    const response = await post("open", {cols, rows});
    const result = await response.json();
    if (!response.ok || typeof result.token !== "string" || !result.token)
      throw new Error(result.error || "open failed");
    token = result.token;
    // A tab closed during open must release the token as soon as it arrives.
    if (session.ended) disconnect();
    else session.poll();
  })().catch(fail);
  session.send = (type, fields) => {
    if (session.ended) return false;
    writes = writes.then(async () => {
      if (session.ended) return;
      const response = await post(type, fields);
      if (response.status !== 204) throw new Error(type + " failed");
    }).catch(fail);
    return true;
  };
  return 1;
});

EM_JS(int, pty_running, (int id), {
  const session = Module["bluebookosPtys"].get(id);
  return !session.ended || session.bytes > 0;
});

EM_JS(int, pty_read, (int id, char* data, int capacity), {
  const session = Module["bluebookosPtys"].get(id);
  let size = 0;
  while (size < capacity && session.bytes > 0) {
    const chunk = session.output[0];
    const n = Math.min(chunk.length, capacity - size);
    HEAPU8.set(chunk.subarray(0, n), data + size);
    size += n;
    session.bytes -= n;
    if (n === chunk.length) session.output.shift();
    else session.output[0] = chunk.subarray(n);
  }
  if (size) session.poll();
  return size;
});

EM_JS(int, pty_write, (int id, const char* data, int size), {
  const text = new TextDecoder().decode(HEAPU8.subarray(data, data + size));
  return Module["bluebookosPtys"].get(id).send("input", {data: text});
});

EM_JS(int, pty_resize, (int id, int cols, int rows), {
  return Module["bluebookosPtys"].get(id).send("resize", {cols, rows});
});

EM_JS(void, pty_close, (int id), {
  const sessions = Module["bluebookosPtys"];
  sessions.get(id).close();
  sessions.delete(id);
});

struct Pty::State { int id; };
Pty::Pty() = default;
Pty::~Pty() { close(); }

Result<void> Pty::start(int cols, int rows) {
  close();
  static int next_id = 0;
  const int id = ++next_id;
  const int result = pty_open(id, cols, rows);
  if (result == 0) return {Err::Tool, "Host access requires HTTPS or localhost."};
  state_ = std::make_unique<State>(id);
  return {};
}

bool Pty::running() const { return state_ && pty_running(state_->id); }

std::string Pty::read(int) {
  if (!state_) return {};
  char data[65536];
  return std::string(data, pty_read(state_->id, data, sizeof(data)));
}

bool Pty::write(const std::string& bytes) {
  return state_ && pty_write(state_->id, bytes.data(), bytes.size());
}

bool Pty::resize(int cols, int rows) {
  return state_ && pty_resize(state_->id, cols, rows);
}

void Pty::close() {
  if (state_) pty_close(state_->id);
  state_.reset();
}
