#include "llm/client.hpp"
#include "core/log.hpp"

#include <httplib.h>

#include <cstdlib>
#include <mutex>

namespace {

bool parse_url(const std::string& url, std::string& host, int& port, std::string& path) {
  size_t scheme_end = url.find("://");
  if (scheme_end == std::string::npos) return false;
  size_t rest = scheme_end + 3;
  size_t slash = url.find('/', rest);
  std::string authority = (slash == std::string::npos) ? url.substr(rest)
                                                       : url.substr(rest, slash - rest);
  path = (slash == std::string::npos) ? std::string("/") : url.substr(slash);
  size_t colon = authority.find(':');
  if (colon != std::string::npos) {
    host = authority.substr(0, colon);
    port = std::atoi(authority.substr(colon + 1).c_str());
  } else {
    host = authority;
    port = 80;
  }
  return true;
}

class NativeTransport : public HttpTransport {
public:
  Err post(const std::string& url,
           const std::vector<std::pair<std::string, std::string>>& headers,
           const std::string& body,
           std::function<void(const char*, size_t)> on_chunk) override {
    last_status_ = 0;
    std::string host; int port = 80; std::string path;
    if (!parse_url(url, host, port, path)) return Err::Io;

    auto cli = std::make_shared<httplib::Client>(host, port);
    cli->set_connection_timeout(5, 0);
    cli->set_read_timeout(600, 0);

    httplib::Request req;
    req.method = "POST";
    req.path = path;
    req.body = body;
    for (const auto& [key, value] : headers) req.set_header(key, value);
    if (!req.has_header("Content-Type")) req.set_header("Content-Type", "application/json");
    // Feed the SSE parser as bytes arrive. A 400 response is JSON, even
    // when we requested an event stream, and must never reach the parser.
    std::string error_body;
    req.response_handler = [&](const httplib::Response& response) {
      last_status_ = response.status;
      return true;
    };
    req.content_receiver = [&](const char* data, size_t n, uint64_t, uint64_t) {
      if (last_status_ == 200 && on_chunk) on_chunk(data, n);
      if (last_status_ == 400) error_body.append(data, n);
      return true;
    };

    {
      std::lock_guard lock(mutex_);
      if (stopping_) return Err::Http;
      current_ = cli;
    }
    auto res = cli->send(req);
    if (res) {
      last_status_ = res->status;
      // llama.cpp distinguishes a context overflow from other bad requests.
      // Only this specific error can be fixed by retrying with less history.
      if (res->status == 400) {
        auto response = json::parse(error_body, nullptr, false);
        if (response.contains("error") && response["error"].contains("type") &&
            response["error"]["type"] == "exceed_context_size_error")
          return Err::ContextExceeded;
      }
      if (res->status != 200) return Err::Http;
    } else {
      last_status_ = 0;
      auto err = res.error();
      LOG_ERROR("httplib error: " + std::to_string((int)err));
      return Err::Http;
    }
    return Err::Ok;
  }

  int last_status() const override { return last_status_; }

  void stop() override {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    if (auto client = current_.lock()) client->stop();
  }

private:
  int last_status_ = 0;
  std::mutex mutex_;
  std::weak_ptr<httplib::Client> current_;
  bool stopping_ = false;
};

}  // namespace

std::unique_ptr<HttpTransport> make_http_transport() {
  return std::make_unique<NativeTransport>();
}
