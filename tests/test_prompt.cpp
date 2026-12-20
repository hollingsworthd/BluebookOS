#include "prompt/uni.hpp"
#include "prompt/assemble.hpp"
#include <cassert>
#include <iostream>

int main() {
  // minimal valid uni
  std::string raw = R"({"bluebookos_system":{"meta":{"observer_state":"sealed"}}})";
  Uni u;
  assert(uni_load_bytes(raw, u) == Err::Ok);
  assert(uni_valid(u));
  Uni relaxed;
  const std::string original = R"({"bluebookos_system":{"universe":"BluebookOS",}})";
  assert(uni_load_bytes(original, relaxed) == Err::Ok);
  assert(uni_valid(relaxed) && relaxed.raw == original);
  assert(uni_load_bytes("{}", relaxed) == Err::Io && !uni_valid(relaxed));
  std::cout << "uni loads OK\n";

  // assemble puts system first
  std::vector<WireMessage> history = {{"user", "hello"}};
  Assembled a = assemble(u, "kernel addendum line", history, 4096);
  assert(!a.messages.empty());
  assert(a.messages[0].role == "system");
  assert(a.messages[0].content.find("bluebookos_system") != std::string::npos);
  assert(a.messages[0].content.find("kernel addendum line") != std::string::npos);
  assert(a.messages.size() == 2);  // system + user
  assert(a.messages[1].role == "user");
  std::cout << "assemble: system first OK (tokens ~" << a.approx_tokens << ")\n";

  // token budget drops oldest history
  std::vector<WireMessage> long_hist;
  for (int i = 0; i < 20; ++i)
    long_hist.push_back({"user", std::string(2000, 'x')});
  Assembled b = assemble(u, "", long_hist, 200);
  assert(b.messages.size() == 1);  // only system fits
  std::cout << "budget drop OK\n";

  // The newest request includes a potentially large tool result. Budgeting
  // must not orphan it or drop the user's question.
  std::vector<WireMessage> group = {
      {"user", "old"}, {"assistant", std::string(40000, 'x')},
      {"user", "Read this"}, {"assistant", "", "", {{"x", "fs_read", json::object()}}},
      {"tool", std::string(65536, 't'), "x"}};
  Assembled c = assemble(u, "", group, 20000);
  assert(c.messages.size() == 4 && c.messages[1].content == "Read this");
  assert(c.messages[2].tool_calls[0].id == c.messages[3].tool_call_id);
  assert(c.approx_tokens <= 20000);

  std::cout << "test_prompt: PASS\n";
  return 0;
}
