#pragma once

#include "kernel/terminal.hpp"

struct ManualPage {
  std::string section, text, source;
};

// The optional reference database lives outside the writable virtual filesystem.
ManualPage lookup_manual(const std::string& name, const std::string& section = {},
                         bool commands_only = false);
TerminalReply linux_manual(const std::string& name, const std::string& section = {});
