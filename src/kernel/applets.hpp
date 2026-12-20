#pragma once

#include "kernel/terminal.hpp"
#include <optional>
#include <string_view>

using Applet = std::optional<TerminalReply>(const std::vector<std::string>& args,
                                            VFS& vfs, const std::string& cwd,
                                            const std::string& input);

Applet text_applets;
Applet file_applets;
Applet misc_applets;
Applet archive_applets;
Applet filter_applets;
Applet lzop_applets;

// Shared registry used by both kernel_exec and the interactive terminal.
const std::vector<std::string>& applet_names();
bool is_applet(const std::string& name);
bool host_only_applet(const std::string& name);
bool valid_program_name(const std::string& name);
std::string_view builtin_usage(std::string_view name);
std::string host_guidance(const std::string& name);
Applet run_applet;
