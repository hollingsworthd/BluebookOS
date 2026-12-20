#include "llm/client.hpp"
#include <emscripten.h>

namespace {

// Resume C++ once per network read so the shared SSE parser sees raw bytes,
// including UTF-8 characters and event boundaries split across fetch chunks.
EM_ASYNC_JS(int, model_open,
            (const void* id, const char* url, const char* headers, const char* body), {
  const requests = Module['bluebookosRequests'] || (Module['bluebookosRequests'] = new Map());
  const controller = new AbortController();
  const request = {controller, timer: setTimeout(() => controller.abort(), 600000)};
  requests.set(id, request);
  try {
    Module['bluebookosStatus']?.('Waiting for the model…');
    const response = await fetch(UTF8ToString(url), {
      method: 'POST',
      headers: JSON.parse(UTF8ToString(headers)),
      body: UTF8ToString(body),
      signal: controller.signal
    });
    request.reader = response.body?.getReader();
    return response.status;
  } catch (error) {
    if (!controller.signal.aborted) console.error('Model request failed', error);
    return 0;
  }
});

EM_ASYNC_JS(int, model_read, (const void* id, char* data, int capacity), {
  const request = Module['bluebookosRequests'].get(id);
  if (!request) return -1;
  if (!request.reader) return 0;
  try {
    while (!request.pending?.length) {
      const {done, value} = await request.reader.read();
      if (done) return 0;
      request.pending = value;
    }
    const n = Math.min(capacity, request.pending.length);
    HEAPU8.set(request.pending.subarray(0, n), data);
    request.pending = request.pending.subarray(n);
    return n;
  } catch (error) {
    if (!request.controller.signal.aborted) console.error('Model response failed', error);
    return -1;
  }
});

EM_JS(void, model_close, (const void* id), {
  const requests = Module['bluebookosRequests'];
  const request = requests?.get(id);
  if (!request) return;
  requests.delete(id);
  clearTimeout(request.timer);
  request.controller.abort();
  Module['bluebookosStatus']?.("");
});

class WasmTransport : public HttpTransport {
public:
  Err post(const std::string& url,
           const std::vector<std::pair<std::string, std::string>>& headers,
           const std::string& body,
           std::function<void(const char*, size_t)> on_chunk) override {
    status_ = 0;
    if (stopping_) return Err::Http;
    struct Request {
      const void* id;
      ~Request() { model_close(id); }
    } request{this};
    status_ = model_open(this, url.c_str(), json(headers).dump().c_str(), body.c_str());
    if (status_ != 200 && status_ != 400) return Err::Http;

    std::string error_body;
    char data[16384];
    for (;;) {
      const int n = model_read(this, data, sizeof(data));
      if (n < 0 || stopping_) return Err::Http;
      if (n == 0) break;
      if (status_ == 400) error_body.append(data, n);
      else if (on_chunk) on_chunk(data, n);
    }
    if (status_ == 400) {
      auto response = json::parse(error_body, nullptr, false);
      if (response.contains("error") && response["error"].contains("type") &&
          response["error"]["type"] == "exceed_context_size_error")
        return Err::ContextExceeded;
      return Err::Http;
    }
    return Err::Ok;
  }

  int last_status() const override { return status_; }
  void stop() override {
    stopping_ = true;
    model_close(this);
  }

private:
  int status_ = 0;
  bool stopping_ = false;
};

}  // namespace

std::unique_ptr<HttpTransport> make_http_transport() {
  return std::make_unique<WasmTransport>();
}
