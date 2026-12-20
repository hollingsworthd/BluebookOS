#include "llm/client.hpp"
#include <emscripten.h>

#include <cstdlib>
#include <cstring>

namespace {

// Asyncify suspends only the submitted command. The shared client accepts a
// complete JSON response or a collection of SSE events in a single chunk.
EM_ASYNC_JS(char*, post_json,
            (const char* url, const char* headers, const char* body, int* status), {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 600000);
  try {
    Module['bluebookosStatus']?.('Waiting for the model…');
    const response = await fetch(UTF8ToString(url), {
      method: 'POST',
      headers: JSON.parse(UTF8ToString(headers)),
      body: UTF8ToString(body),
      signal: controller.signal
    });
    const text = await response.text();
    HEAP32[status >> 2] = response.status;
    return stringToNewUTF8(text);
  } catch (error) {
    console.error('Model request failed', error);
    return 0;
  } finally {
    clearTimeout(timer);
    Module['bluebookosStatus']?.("");
  }
});

class WasmTransport : public HttpTransport {
public:
  Err post(const std::string& url,
           const std::vector<std::pair<std::string, std::string>>& headers,
           const std::string& body,
           std::function<void(const char*, size_t)> on_chunk) override {
    status_ = 0;
    std::unique_ptr<char, decltype(&std::free)> text(
        post_json(url.c_str(), json(headers).dump().c_str(), body.c_str(), &status_), std::free);
    if (!text) return Err::Http;
    if (status_ == 400) {
      auto response = json::parse(text.get(), nullptr, false);
      if (response.contains("error") && response["error"].contains("type") &&
          response["error"]["type"] == "exceed_context_size_error")
        return Err::ContextExceeded;
    }
    if (status_ != 200) return Err::Http;
    if (on_chunk) on_chunk(text.get(), std::strlen(text.get()));
    return Err::Ok;
  }

  int last_status() const override { return status_; }

private:
  int status_ = 0;
};

}  // namespace

std::unique_ptr<HttpTransport> make_http_transport() {
  return std::make_unique<WasmTransport>();
}
