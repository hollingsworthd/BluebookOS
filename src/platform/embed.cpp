#include "platform/embed.hpp"

#include <cstdlib>
#ifndef BLUEBOOKOS_WASM
#include <filesystem>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

std::string application_directory() {
#ifdef BLUEBOOKOS_WASM
  return "/";
#else
  namespace fs = std::filesystem;
  std::error_code error;
#ifdef __APPLE__
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
  const auto executable = fs::canonical(path.c_str(), error);
#else
  const auto executable = fs::canonical("/proc/self/exe", error);
#endif
  return error ? std::string{} : executable.parent_path().string() + "/";
#endif
}

std::string assets_directory() {
  if (const char* root = std::getenv("BLUEBOOKOS_ROOT"); root && *root)
    return std::string(root) + "/assets";
  return application_directory() + "assets";
}
