#pragma once

#include "kernel/terminal.hpp"

TerminalReply tidelock(const std::vector<std::string>& args, VFS& fs, const std::string& cwd);
