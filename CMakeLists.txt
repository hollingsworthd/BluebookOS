cmake_minimum_required(VERSION 3.20 FATAL_ERROR)
project(bluebook VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# ---------------------------------------------------------------------------
# User-space toolchain locations (no sudo).
# ---------------------------------------------------------------------------
set(THIRD_PARTY "${CMAKE_SOURCE_DIR}/third_party")
set(SYSROOT "${THIRD_PARTY}/sysroot")

# ---------------------------------------------------------------------------
# Platform detection
# ---------------------------------------------------------------------------
set(BLUEBOOK_WASM OFF)
if(DEFINED EMSCRIPTEN OR CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(BLUEBOOK_WASM ON)
endif()

# ---------------------------------------------------------------------------
# Native: X11/GL headers/libs from sysroot when system -dev packages are missing.
# (No --sysroot: that would hide glibc builtin headers.)
# ---------------------------------------------------------------------------
if(NOT BLUEBOOK_WASM AND EXISTS "${SYSROOT}")
  set(CMAKE_INCLUDE_PATH "${SYSROOT}/usr/include")
  set(CMAKE_LIBRARY_PATH "${SYSROOT}/usr/lib/x86_64-linux-gnu")
  link_directories("${SYSROOT}/usr/lib/x86_64-linux-gnu")
endif()

# ---------------------------------------------------------------------------
# Fetch third-party dependencies (no vendored application source).
# ---------------------------------------------------------------------------
# ---------------------------------------------------------------------------
# Fetch third-party dependencies (no vendored application source).
# Direct zip downloads (more reliable than FetchContent git submodules).
# ---------------------------------------------------------------------------
set(THIRD_PARTY_BUILD "${CMAKE_BINARY_DIR}/third_party")
file(MAKE_DIRECTORY "${THIRD_PARTY_BUILD}")

macro(dl_extract name url)
  set(_zip "${THIRD_PARTY_BUILD}/${name}-src.zip")
  set(_dir "${THIRD_PARTY_BUILD}/${name}-src")
  # Skip download if source tree already exists (offline / re-configure).
  if(EXISTS "${_dir}" AND IS_DIRECTORY "${_dir}")
    set(${name}_DIR "${_dir}")
    return()
  endif()
  file(DOWNLOAD "${url}" "${_zip}" STATUS _dl_status TIMEOUT 120)
  list(GET _dl_status 0 _dl_code)
  list(GET _dl_status 1 _dl_msg)
  if(NOT _dl_code EQUAL 0)
    message(FATAL_ERROR "Failed to download ${name}: ${_dl_msg}")
  endif()
  execute_process(COMMAND ${CMAKE_COMMAND} -E tar xf "${_zip}"
                  WORKING_DIRECTORY "${THIRD_PARTY_BUILD}")
  file(GLOB _entries "${THIRD_PARTY_BUILD}/*")
  set(${name}_DIR "")
  foreach(_e ${_entries})
    if(IS_DIRECTORY "${_e}" AND _e MATCHES "${name}")
      set(${name}_DIR "${_e}")
      break()
    endif()
  endforeach()
  if(NOT ${name}_DIR)
    set(${name}_DIR "${_dir}")
  endif()
endmacro()

dl_extract(sokol   "https://github.com/floooh/sokol/archive/refs/heads/master.zip")
dl_extract(imgui   "https://github.com/ocornut/imgui/archive/refs/heads/master.zip")
dl_extract(json    "https://github.com/nlohmann/json/archive/refs/tags/v3.11.3.zip")
dl_extract(httplib "https://github.com/yhirose/cpp-httplib/archive/refs/tags/v0.15.0.zip")

# SQLite amalgamation (file download, more reliable than the git tree).
set(SQLITE_ZIP "${THIRD_PARTY_BUILD}/sqlite-amalgamation-3460000.zip")
set(SQLITE_SRC "${THIRD_PARTY_BUILD}/sqlite-amalgamation-3460000")
if(NOT EXISTS "${SQLITE_SRC}")
  file(DOWNLOAD "https://www.sqlite.org/2024/sqlite-amalgamation-3460000.zip"
       "${SQLITE_ZIP}" STATUS sqlite_dl_status TIMEOUT 120)
  list(GET sqlite_dl_status 0 sqlite_dl_code)
  list(GET sqlite_dl_status 1 sqlite_dl_msg)
  if(NOT sqlite_dl_code EQUAL 0)
    message(FATAL_ERROR "Failed to download sqlite amalgamation: ${sqlite_dl_msg}")
  endif()
  execute_process(COMMAND ${CMAKE_COMMAND} -E tar xf "${SQLITE_ZIP}"
                  WORKING_DIRECTORY "${THIRD_PARTY_BUILD}")
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/kernel/tools.json")
file(READ "${CMAKE_SOURCE_DIR}/src/kernel/tools.json" BLUEBOOK_TOOLS_JSON)
configure_file(src/kernel/tools_schema.hpp.in "${CMAKE_BINARY_DIR}/generated/tools_schema.hpp" @ONLY)
include_directories("${CMAKE_BINARY_DIR}/generated")
include_directories(${CMAKE_SOURCE_DIR}/src)
include_directories(
  ${imgui_DIR}
  ${sokol_DIR}
  ${sokol_DIR}/util
  ${json_DIR}/single_include
  ${httplib_DIR}
  ${SQLITE_SRC}
  ${SYSROOT}/usr/include
)

# Compile the SQLite amalgamation as C (void* conversions are valid in C, not C++).
add_library(bluebook_sqlite STATIC ${SQLITE_SRC}/sqlite3.c)
set_target_properties(bluebook_sqlite PROPERTIES LANGUAGE C)

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
set(CORE_SRCS
  src/core/types.hpp
  src/core/hash.cpp src/core/hash.hpp
  src/core/time.cpp src/core/time.hpp
  src/core/log.cpp src/core/log.hpp
  src/core/json.hpp
  src/util/path.cpp src/util/path.hpp
  src/util/utf8.cpp src/util/utf8.hpp
)
set(FS_SRCS
  src/fs/vfs.cpp src/fs/vfs.hpp
  src/fs/persist.cpp src/fs/persist.hpp
  src/fs/seed.cpp src/fs/seed.hpp
)
set(VCS_SRCS
  src/vcs/objects.cpp src/vcs/objects.hpp
  src/vcs/index.cpp src/vcs/index.hpp
  src/vcs/ops.cpp src/vcs/ops.hpp
)
set(KERNEL_SRCS
  src/kernel/kernel.cpp src/kernel/kernel.hpp
  src/kernel/tools.cpp src/kernel/tools.hpp
  src/kernel/proc.cpp src/kernel/proc.hpp
  src/kernel/cache.cpp src/kernel/cache.hpp
)
set(LLM_SRCS
  src/llm/client.cpp src/llm/client.hpp
  src/llm/sse.cpp src/llm/sse.hpp
  src/llm/native_http.cpp
)
set(PROMPT_SRCS
  src/prompt/uni.cpp src/prompt/uni.hpp
  src/prompt/assemble.cpp src/prompt/assemble.hpp
)
set(STORE_SRCS
  src/store/db.cpp src/store/db.hpp
)
set(UI_SRCS
  src/ui/shell.cpp src/ui/shell.hpp
  src/ui/terminal.cpp src/ui/terminal.hpp
  src/ui/files.cpp src/ui/files.hpp
  src/ui/inspector.cpp src/ui/inspector.hpp
  src/ui/chat.cpp src/ui/chat.hpp
  src/ui/theme.cpp src/ui/theme.hpp
)
set(PLATFORM_SRCS
  src/platform/home.cpp src/platform/home.hpp
  src/platform/embed.cpp src/platform/embed.hpp
  src/platform/serve.cpp src/platform/serve.hpp
)

set(APP_SRCS
  src/main.cpp
  ${imgui_DIR}/imgui.cpp
  ${imgui_DIR}/imgui_draw.cpp
  ${imgui_DIR}/imgui_tables.cpp
  ${imgui_DIR}/imgui_widgets.cpp
  ${CORE_SRCS} ${FS_SRCS} ${VCS_SRCS} ${KERNEL_SRCS}
  ${LLM_SRCS} ${PROMPT_SRCS} ${STORE_SRCS} ${UI_SRCS} ${PLATFORM_SRCS}
)

set(DAEMON_SRCS
  src/daemon_main.cpp
  ${CORE_SRCS} ${FS_SRCS} ${VCS_SRCS} ${KERNEL_SRCS}
  ${LLM_SRCS} ${PROMPT_SRCS} ${STORE_SRCS} ${PLATFORM_SRCS}
)

# ---------------------------------------------------------------------------
# Common compile definitions
# ---------------------------------------------------------------------------
add_compile_definitions($<$<CONFIG:Release>:NDEBUG>)

# ---------------------------------------------------------------------------
# Native: bluebook + bluebookd
# ---------------------------------------------------------------------------
if(NOT BLUEBOOK_WASM)
  add_executable(bluebook
    src/main.cpp ${APP_SRCS}
  )
  target_link_libraries(bluebook PRIVATE
    bluebook_sqlite
    GL X11 Xext Xcursor Xi xcb pthread dl
  )
  target_compile_definitions(bluebook PRIVATE
    SOKOL_GLCORE
    SOKOL_NO_EXTERNAL_API_CHECK
    BLUEBOOK_NATIVE
  )

  add_executable(bluebookd ${DAEMON_SRCS})
  target_link_libraries(bluebookd PRIVATE
    bluebook_sqlite
    pthread
  )
  target_compile_definitions(bluebookd PRIVATE BLUEBOOK_NATIVE)

  # ---------------------------------------------------------------------------
  # Tests
  # ---------------------------------------------------------------------------
  enable_testing()
  add_executable(test_hash tests/test_hash.cpp ${CORE_SRCS} ${FS_SRCS} ${STORE_SRCS})
  target_link_libraries(test_hash PRIVATE bluebook_sqlite pthread)
  target_compile_definitions(test_hash PRIVATE BLUEBOOK_TEST BLUEBOOK_NATIVE)
  add_test(NAME test_hash COMMAND test_hash)

  add_executable(test_vfs tests/test_vfs.cpp ${CORE_SRCS} ${FS_SRCS} ${STORE_SRCS})
  target_link_libraries(test_vfs PRIVATE bluebook_sqlite pthread)
  target_compile_definitions(test_vfs PRIVATE BLUEBOOK_TEST BLUEBOOK_NATIVE)
  add_test(NAME test_vfs COMMAND test_vfs)

  add_executable(test_vcs tests/test_vcs.cpp ${CORE_SRCS} ${FS_SRCS} ${STORE_SRCS} ${VCS_SRCS})
  target_link_libraries(test_vcs PRIVATE bluebook_sqlite pthread)
  target_compile_definitions(test_vcs PRIVATE BLUEBOOK_TEST BLUEBOOK_NATIVE)
  add_test(NAME test_vcs COMMAND test_vcs)

  add_executable(test_prompt tests/test_prompt.cpp ${CORE_SRCS} ${FS_SRCS} ${STORE_SRCS} ${PROMPT_SRCS})
  target_link_libraries(test_prompt PRIVATE bluebook_sqlite pthread)
  target_compile_definitions(test_prompt PRIVATE BLUEBOOK_TEST BLUEBOOK_NATIVE)
  add_test(NAME test_prompt COMMAND test_prompt)

  add_executable(test_tools tests/test_tools.cpp src/platform/home.cpp ${CORE_SRCS} ${FS_SRCS} ${STORE_SRCS} ${VCS_SRCS} ${KERNEL_SRCS} ${PROMPT_SRCS} ${LLM_SRCS})
  target_link_libraries(test_tools PRIVATE bluebook_sqlite pthread)
  target_compile_definitions(test_tools PRIVATE BLUEBOOK_TEST BLUEBOOK_NATIVE)
  add_test(NAME test_tools COMMAND test_tools)

  # Even release builds must execute the checks and setup inside assert().
  foreach(test IN ITEMS test_hash test_vfs test_vcs test_prompt test_tools)
    target_compile_options(${test} PRIVATE -UNDEBUG)
  endforeach()
endif()

# ---------------------------------------------------------------------------
# WASM (built with emcmake)
# ---------------------------------------------------------------------------
if(BLUEBOOK_WASM)
  add_executable(bluebook
    src/main.cpp ${APP_SRCS}
    src/llm/wasm_http.cpp
  )
  target_link_libraries(bluebook PRIVATE
  )
  target_compile_definitions(bluebook PRIVATE
    SOKOL_GLES3
    SOKOL_NO_EXTERNAL_API_CHECK
    BLUEBOOK_WASM
    EMSCRIPTEN
  )
  target_link_options(bluebook PRIVATE
    -s USE_WEBGL2=1
    -s ALLOW_MEMORY_GROWTH=1
    -s FETCH=1
    -s FORCE_FILESYSTEM=1
    -lidbfs.js
    -s EXPORTED_RUNTIME_METHODS="['FS','UTF8ToString']"
    -s MODULARIZE=1
    -s EXPORT_NAME="BlueBookModule"
  )
endif()
