#include "prompt/assemble.hpp"
#include "util/utf8.hpp"

Assembled assemble(const Uni& uni, const std::string& addendum,
                   const std::vector<WireMessage>& history, int token_budget) {
  Assembled a;
  // system message: raw uni (not re-serialized) + addendum, same system role.
  std::string system = uni.raw;
  if (!addendum.empty()) {
    system.push_back('\n');
    system.push_back('\n');
    system += addendum;
  }
  a.messages.push_back({"system", system});

  // Keep each user turn and any tool exchanges together. A tool result without
  // its assistant call would be an invalid continuation for the model.
  size_t start = history.size();
  int used = estimate_tokens(system);
  while (start > 0) {
    size_t first = start;
    int cost = 0;
    do {
      const auto& m = history[--first];
      // Account for role markers even on short messages and empty tool calls.
      cost += 6 + estimate_tokens(m.content) + estimate_tokens(m.tool_call_id);
      for (const auto& call : m.tool_calls)
        cost += 12 + estimate_tokens(call.id + call.name + call.args.dump());
    } while (first > 0 && history[first].role != "user");
    if (used + cost > token_budget) break;
    start = first;
    used += cost;
  }
  a.messages.insert(a.messages.end(), history.begin() + start, history.end());
  a.approx_tokens = used;
  return a;
}
