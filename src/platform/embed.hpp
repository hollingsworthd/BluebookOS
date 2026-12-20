#pragma once

#include <string>

// Installed resources live alongside the executable. In WASM they are
// embedded at the root of Emscripten's virtual filesystem.
std::string application_directory();
std::string assets_directory();
