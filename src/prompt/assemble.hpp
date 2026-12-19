#pragma once

#include "prompt/uni.hpp"
#include "llm/client.hpp"

#include <string>
#include <utility>
#include <vector>

using WireMessage = ChatMessage;

struct Assembled {
  std::vector<WireMessage> messages;  // system first
  int approx_tokens = 0;
};

// system = raw uni + "\n\n" + addendum. History appended after. Token budget
// enforced by dropping oldest history (never the system).
Assembled assemble(const Uni& uni, const std::string& addendum,
                   const std::vector<WireMessage>& history, int token_budget);
