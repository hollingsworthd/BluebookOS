#include "kernel/generation.hpp"
#include "kernel/js_runtime.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <utility>

namespace generation {

Preview::Preview(const std::string& name, std::function<void(const std::string&)> report)
    : prefix_("Writing " + name + " · line "), report_(std::move(report)) {}

void Preview::publish() {
  if (line_.find_first_not_of(' ') == line_.npos || line_ == "`" || line_ == "``" ||
      line_.starts_with("```")) return;
  auto message = prefix_ + std::to_string(number_) + "  " + (clipped_ ? "…" : "") + line_;
  if (message != last_) report_(last_ = std::move(message));
}

void Preview::source(char c) {
  if (c == '\n') {
    publish();
    ++number_;
    line_.clear();
    clipped_ = false;
  } else if (c == '\t') line_ += ' ';
  else if (static_cast<unsigned char>(c) >= 32 && c != 127) line_ += c;
  if (line_.size() > 320) {
    size_t start = 1;
    while (start < line_.size() && (line_[start] & 0xc0) == 0x80) ++start;
    line_.erase(0, start);
    clipped_ = true;
  }
}

// Only preview source-valued fields. Escapes and surrogate pairs can cross
// arbitrary chunk boundaries. Never display the raw envelope or icon data.
void Preview::envelope(char c) {
  if (!quoted_) {
    if (c == ':') value_ = true;
    else if (c == '"') {
      quoted_ = true;
      code_ = value_ && (key_ == "main.js" || key_ == "main.cpp" || key_ == "ui.json");
      key_.clear();
      value_ = false;
    } else if (!std::isspace(static_cast<unsigned char>(c))) value_ = false;
    return;
  }
  if (!escape_.empty()) {
    escape_ += c;
    if (escape_[1] == 'u' && escape_.size() < 6) return;
    auto decoded = json::parse("\"" + escape_ + "\"", nullptr, false);
    if (decoded.is_discarded() && escape_[1] == 'u' && escape_.size() < 12) return;
    if (code_ && decoded.is_string())
      for (char byte : decoded.get_ref<const std::string&>()) source(byte);
    escape_.clear();
  } else if (c == '\\') escape_ += c;
  else if (c == '"') {
    if (code_) publish();
    quoted_ = code_ = false;
  } else if (code_) source(c);
  else if (key_.size() < 16) key_ += c;
}

void Preview::feed(std::string_view delta) {
  if (!report_) return;
  for (char c : delta) {
    if (mode_ == Mode::Start) {
      if (std::isspace(static_cast<unsigned char>(c))) continue;
      if (c == '`') mode_ = Mode::Fence;
      else if (c == '{') mode_ = Mode::Json;
      else if (c == 'N') mode_ = Mode::Skip;  // NEEDS_SPEC
      else mode_ = Mode::Raw;
    }
    if (mode_ == Mode::Raw) source(c);
    else if (mode_ == Mode::Json) envelope(c);
    else if (mode_ == Mode::Fence && c == '\n') mode_ = Mode::Start;
  }
  publish();
}

static std::string lower(std::string_view text) {
  std::string out(text);
  for (char& c : out) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return out;
}

bool placeholder(std::string_view text) {
  const auto end = text.find_last_not_of(" \t\r\n");
  if (end == text.npos) return false;
  text = text.substr(0, end+1);
  const auto normalized = lower(text);
  for (const auto phrase : {"not implemented", "unimplemented", "to be implemented",
       "coming soon", "placeholder", "todo:", "fixme:", "stub implementation", "this is a stub",
       "system data retrieved", "creating new data file", "loading command documentation",
       "file created", "created file", "saved to file", "message sent successfully",
       "successfully created", "successfully sent", "simulated output", "dummy output"})
    if (normalized.find(phrase) != std::string::npos) return true;
  // Pure text plugins cannot carry out a deferred action after returning.
  for (const auto verb : {"generating ", "initializing ", "creating ", "loading ",
                          "processing ", "downloading ", "sending ", "saving "}) {
    const auto pos = normalized.find(verb);
    if (pos != normalized.npos && (normalized.ends_with("...") || normalized.ends_with("…"))) return true;
  }
  return false;
}

static std::string_view without_newline(std::string_view s) {
  if (s.ends_with('\n')) s.remove_suffix(1);
  if (s.ends_with('\r')) s.remove_suffix(1);
  return s;
}

bool valid_app(const std::string& name, const json& files) {
  for (const auto& [key, file] : files.items()) {
    if (key != "manifest.json" && key != "ui.json" && key != "icon.png") return false;
    if (!file.is_string() || file.get_ref<const std::string&>().empty()) return false;
  }
  if (!files.contains("manifest.json") || !files.contains("ui.json")) return false;
  auto manifest = json::parse(files.at("manifest.json").get_ref<const std::string&>(), nullptr, false);
  auto ui = json::parse(files.at("ui.json").get_ref<const std::string&>(), nullptr, false);
  if (!manifest.is_object() || manifest["name"] != name || manifest["entry"] != "ui.json" ||
      manifest["type"] != "json-ui" || manifest["version"] != 1 || !ui.is_object() ||
      !ui["widgets"].is_array() || ui["widgets"].empty()) return false;
  std::set<std::string> ids;
  for (auto& widget : ui["widgets"]) {
    if (!widget.is_object() || !widget["id"].is_string() || widget["id"] == "" ||
        !ids.insert(widget["id"].get<std::string>()).second) return false;
    const auto& type = widget["type"];
    if (type != "label" && type != "input" && type != "button" && type != "text" &&
        type != "image") return false;
    if (type != "image" && type != "input" &&
        (!widget["text"].is_string() || widget["text"] == "")) return false;
    if (widget["text"].is_string() && placeholder(widget["text"].get_ref<const std::string&>())) return false;
  }
  return true;
}

// Compile and execute only locally. The model supplies data, never a test
// runner or an assertion to evaluate. Cached sources face the same checks.
Result<void> verify(const std::string& source, const ByteVec& bytes) {
  std::istringstream lines(source);
  constexpr std::string_view prefix = "// Check:";
  struct Example { std::vector<std::string> argv; std::string input, output; };
  std::vector<Example> checks;
  for (std::string line; std::getline(lines, line);) {
    const auto start = line.find_first_not_of(" \t");
    if (start == line.npos) continue;
    if (line.compare(start, prefix.size(), prefix) != 0) {
      // Reject explicit unfinished branches even if the examples avoid them.
      const auto code = lower(line);
      if (code.find("// todo") != code.npos || code.find("/* todo") != code.npos ||
          code.find("// fixme") != code.npos || code.find("// stub") != code.npos ||
          code.find("not implemented") != code.npos || code.find("coming soon") != code.npos)
        return {Err::Tool, "Generated code contains placeholder actions"};
      continue;
    }
    if (checks.size() == 2 || line.size() > 4096) return {Err::Tool, "Invalid program checks"};
    auto check = json::parse(line.substr(start + prefix.size()), nullptr, false);
    if (!check.is_object() || !check["argv"].is_array() ||
        !std::all_of(check["argv"].begin(), check["argv"].end(), [](const json& arg) { return arg.is_string(); }) ||
        !check["stdin"].is_string() || !check["stdout"].is_string())
      return {Err::Tool, "Invalid program check"};
    checks.push_back({check["argv"].get<std::vector<std::string>>(),
                      check["stdin"].get<std::string>(), check["stdout"].get<std::string>()});
  }
  if (checks.size() != 2 ||
      (checks[0].argv == checks[1].argv && checks[0].input == checks[1].input) ||
      without_newline(checks[0].output) == without_newline(checks[1].output))
    return {Err::Tool, "Missing two distinct working examples"};

  for (const auto& check : checks) {
    const auto expected = without_newline(check.output);
    const auto start = expected.find_first_not_of(" \t\r\n");
    if (start == expected.npos) return {Err::Tool, "Empty program example"};
    const auto normalized = lower(expected.substr(start));
    if (normalized.starts_with("usage:") || normalized.starts_with("error:") ||
        normalized.starts_with("available commands:") || normalized.starts_with("help:") ||
        normalized.find("unknown command") != normalized.npos ||
        normalized.find("unknown argument") != normalized.npos ||
        normalized.find("missing argument") != normalized.npos || placeholder(expected))
      return {Err::Tool, "Example only shows usage, an error or a placeholder"};
    auto run = js_runtime::run(bytes, check.argv, "/home/user", check.input);
    if (!is_ok(run.err) || run.value.at("code") != 0 || run.value.at("stderr") != "" ||
        without_newline(run.value.at("stdout").get_ref<const std::string&>()) != expected)
      return {Err::Tool, "Generated program failed an input/output check"};
  }
  return {};
}

}  // namespace generation
