#pragma once

#include "core/json.hpp"
#include "core/types.hpp"

#include <functional>
#include <string>
#include <string_view>

namespace generation {

// Observes source deltas only. The final response is parsed independently.
class Preview {
public:
  Preview(const std::string& name, std::function<void(const std::string&)> report);
  void feed(std::string_view delta);

private:
  void source(char c);
  void envelope(char c);
  void publish();

  enum class Mode { Start, Fence, Raw, Json, Skip };
  Mode mode_ = Mode::Start;
  std::string prefix_, line_, last_, key_, escape_;
  std::function<void(const std::string&)> report_;
  size_t number_ = 1;
  bool quoted_ = false, value_ = false, code_ = false, clipped_ = false;
};

bool placeholder(std::string_view text);
bool valid_app(const std::string& name, const json& files);
Result<void> verify(const std::string& source, const ByteVec& bytes);

}  // namespace generation
