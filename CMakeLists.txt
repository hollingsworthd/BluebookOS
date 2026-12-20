cmake_minimum_required(VERSION 3.20 FATAL_ERROR)
project(bluebookos VERSION 0.1.0 LANGUAGES C CXX)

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
set(BLUEBOOKOS_WASM OFF)
if(DEFINED EMSCRIPTEN OR CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(BLUEBOOKOS_WASM ON)
endif()

# ---------------------------------------------------------------------------
# Native: X11/GL headers/libs from sysroot when system -dev packages are missing.
# (No --sysroot: that would hide glibc builtin headers.)
# ---------------------------------------------------------------------------
if(NOT BLUEBOOKOS_WASM AND EXISTS "${SYSROOT}")
  include_directories("${SYSROOT}/usr/include")
  set(CMAKE_INCLUDE_PATH "${SYSROOT}/usr/include")
  set(CMAKE_LIBRARY_PATH "${SYSROOT}/usr/lib/x86_64-linux-gnu")
  link_directories("${SYSROOT}/usr/lib/x86_64-linux-gnu")
endif()

# Fetch just the sources, without importing third-party CMake projects.
include(FetchContent)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
set_property(GLOBAL PROPERTY BLUEBOOKOS_SOURCES "component\tsha256\turl\n")
function(bluebookos_source name url sha256)
  set_property(GLOBAL APPEND_STRING PROPERTY BLUEBOOKOS_SOURCES "${name}\t${sha256}\t${url}\n")
  FetchContent_Declare(${name} URL "${url}" URL_HASH SHA256=${sha256}
                       SOURCE_SUBDIR bluebookos_no_subdirectory)
  FetchContent_MakeAvailable(${name})
  set(${name}_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

include(cmake/FetchSokol.cmake)
include(cmake/FetchImGui.cmake)
bluebookos_source(json
  https://codeload.github.com/nlohmann/json/zip/refs/tags/v3.11.3
  04022b05d806eb5ff73023c280b68697d12b93e1b7267a0b22a1a39ec7578069)
bluebookos_source(sqlite
  https://www.sqlite.org/2024/sqlite-amalgamation-3460000.zip
  712a7d09d2a22652fb06a49af516e051979a3984adb067da86760e60ed51a7f5)
if(BLUEBOOKOS_WASM)
  add_compile_definitions(BLUEBOOKOS_WASM)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fexceptions>)
  add_link_options(-fexceptions -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=2097152
                   -sASYNCIFY=1 -sASYNCIFY_STACK_SIZE=262144 -lidbfs.js)
else()
  add_compile_definitions(BLUEBOOKOS_NATIVE)
  bluebookos_source(httplib
    https://codeload.github.com/yhirose/cpp-httplib/zip/refs/tags/v0.15.0
    5186e8d120a018b376d890c9e623fcd78e236772970f225b362cecdd490a729a)
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/kernel/tools.json")
file(READ "${CMAKE_SOURCE_DIR}/src/kernel/tools.json" BLUEBOOKOS_TOOLS_JSON)
configure_file(src/kernel/tools_schema.hpp.in "${CMAKE_BINARY_DIR}/generated/tools_schema.hpp" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/store/schema.sql")
file(READ "${CMAKE_SOURCE_DIR}/src/store/schema.sql" BLUEBOOKOS_SCHEMA_SQL)
configure_file(src/store/schema.hpp.in "${CMAKE_BINARY_DIR}/generated/schema.hpp" @ONLY)
include_directories("${CMAKE_BINARY_DIR}/generated")
include_directories(${CMAKE_SOURCE_DIR}/src)
include_directories(
  ${imgui_DIR}
  ${sokol_DIR}
  ${sokol_DIR}/util
  ${json_DIR}/single_include
  ${httplib_DIR}
  ${sqlite_DIR}
)

# Compile the SQLite amalgamation as C (void* conversions are valid in C, not C++).
add_library(bluebookos_sqlite STATIC ${sqlite_DIR}/sqlite3.c)
if(BLUEBOOKOS_WASM)
  target_compile_definitions(bluebookos_sqlite PRIVATE SQLITE_OMIT_WAL SQLITE_OMIT_LOAD_EXTENSION)
endif()
include(cmake/QuickJS.cmake)
include(cmake/TerminalEmulator.cmake)
include(cmake/Archives.cmake)
include(cmake/Lzop.cmake)
include(cmake/ArchiveNotices.cmake)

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
  src/kernel/plugins.cpp
  src/kernel/generation.cpp src/kernel/generation.hpp
  src/kernel/manuals.cpp src/kernel/manuals.hpp
  src/kernel/tidelock.cpp src/kernel/tidelock.hpp
  src/kernel/applets.cpp src/kernel/applets.hpp
  src/kernel/shell.cpp src/kernel/shell.hpp
  src/kernel/file_applets.cpp src/kernel/text_applets.cpp
  src/kernel/misc_applets.cpp src/kernel/archive_applets.cpp src/kernel/filter_applets.cpp
  src/kernel/lzop_applets.cpp
  src/kernel/terminal.cpp src/kernel/terminal.hpp
)
set(LLM_SRCS
  src/llm/client.cpp src/llm/client.hpp
  src/llm/sse.cpp src/llm/sse.hpp
)
if(BLUEBOOKOS_WASM)
  list(APPEND LLM_SRCS src/llm/wasm_http.cpp)
else()
  list(APPEND LLM_SRCS src/llm/native_http.cpp)
endif()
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
)
add_library(bluebookos_kernel STATIC
  ${CORE_SRCS} ${FS_SRCS} ${VCS_SRCS} ${KERNEL_SRCS}
  ${LLM_SRCS} ${PROMPT_SRCS} ${STORE_SRCS} ${PLATFORM_SRCS}
)
target_link_libraries(bluebookos_kernel PUBLIC bluebookos_sqlite bluebookos_js bluebookos_archives bluebookos_lzop)

add_executable(bluebookos src/main.cpp ${UI_SRCS}
  ${imgui_DIR}/imgui.cpp
  ${imgui_DIR}/imgui_draw.cpp
  ${imgui_DIR}/imgui_tables.cpp
  ${imgui_DIR}/imgui_widgets.cpp
  ${imgui_DIR}/misc/cpp/imgui_stdlib.cpp
)
target_link_libraries(bluebookos PRIVATE bluebookos_kernel bluebookos_terminal)
# Only the separately licensed JetBrains Mono font is used. Omit ImGui's
# legacy codepoint sets and unused embedded default fonts on both platforms.
target_compile_definitions(bluebookos PRIVATE SOKOL_NO_EXTERNAL_API_CHECK
  IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_DISABLE_DEFAULT_FONT)

if(BLUEBOOKOS_WASM)
  target_sources(bluebookos PRIVATE src/platform/wasm_pty.cpp)
  include(cmake/Wasm.cmake)
else()
  target_sources(bluebookos_kernel PRIVATE src/platform/pty.cpp)
  target_link_libraries(bluebookos_kernel PUBLIC util pthread ${CMAKE_DL_LIBS})
  if(APPLE)
    enable_language(OBJCXX)
    set_source_files_properties(src/main.cpp PROPERTIES LANGUAGE OBJCXX)
    set_target_properties(bluebookos PROPERTIES OBJCXX_STANDARD 20)
    target_compile_definitions(bluebookos PRIVATE SOKOL_METAL)
    target_link_libraries(bluebookos PRIVATE "-framework Cocoa" "-framework QuartzCore"
      "-framework Metal" "-framework MetalKit" "-framework CoreVideo")
  else()
    target_compile_definitions(bluebookos PRIVATE SOKOL_GLCORE)
    target_link_libraries(bluebookos PRIVATE GL X11 Xext Xcursor Xi xcb)
  endif()

  add_executable(bluebookosd src/daemon_main.cpp src/platform/serve.cpp src/platform/host_sessions.cpp)
  include(cmake/WebTerminal.cmake)
  target_link_libraries(bluebookosd PRIVATE bluebookos_kernel)
endif()

# Keep source pins and upstream notices with the built products.
get_property(dependency_sources GLOBAL PROPERTY BLUEBOOKOS_SOURCES)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dependency-sources.tsv" CONTENT "${dependency_sources}")
configure_file(THIRD_PARTY.md THIRD_PARTY.md COPYONLY)
configure_file(LICENSE BluebookOS-LICENSE.txt COPYONLY)
configure_file("${imgui_DIR}/LICENSE.txt" imgui-LICENSE.txt COPYONLY)
configure_file("${sokol_DIR}/LICENSE" sokol-LICENSE.txt COPYONLY)
configure_file("${json_DIR}/LICENSE.MIT" nlohmann-json-LICENSE.txt COPYONLY)
if(NOT BLUEBOOKOS_WASM)
  configure_file("${httplib_DIR}/LICENSE" httplib-LICENSE.txt COPYONLY)
endif()
file(READ "${sqlite_DIR}/sqlite3.h" sqlite_header LIMIT 2048)
string(FIND "${sqlite_header}" "*/" notice_end)
if(notice_end LESS 0)
  message(FATAL_ERROR "Missing SQLite header notice")
endif()
math(EXPR notice_length "${notice_end} + 2")
string(SUBSTRING "${sqlite_header}" 0 ${notice_length} sqlite_notice)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sqlite-NOTICE.txt" CONTENT "${sqlite_notice}\n")

include(cmake/CoreNotices.cmake)
include(cmake/TerminalNotices.cmake)
if(BLUEBOOKOS_WASM)
  include(cmake/RuntimeNotices.cmake)
  target_link_options(bluebookos PRIVATE "-Wl,--why-extract=runtime-objects.tsv")
elseif(APPLE)
  foreach(program bluebookos bluebookosd)
    target_link_options(${program} PRIVATE "-Wl,-map,${program}-link.map")
  endforeach()
else()
  foreach(program bluebookos bluebookosd)
    target_link_options(${program} PRIVATE "-Wl,-Map=${program}-link.map")
  endforeach()
endif()

# Distribute only the release assets, never CMake's dependency source trees.
add_custom_target(bluebookos_notices ALL
  COMMAND "${CMAKE_COMMAND}" "-DROOT=${CMAKE_CURRENT_BINARY_DIR}" "-DWASM=${BLUEBOOKOS_WASM}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BundleNotices.cmake"
  BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/licenses.txt"
  VERBATIM)
add_dependencies(bluebookos bluebookos_notices)
if(BLUEBOOKOS_WASM)
  install(FILES "${CMAKE_BINARY_DIR}/index.html" "${CMAKE_BINARY_DIR}/bluebookos.js"
                "${CMAKE_BINARY_DIR}/bluebookos.wasm" "${CMAKE_BINARY_DIR}/wasm.js" DESTINATION .)
else()
  add_dependencies(bluebookosd bluebookos_notices)
  install(TARGETS bluebookos bluebookosd RUNTIME DESTINATION .)
  install(DIRECTORY "${BLUEBOOKOS_WEB_ROOT}/" DESTINATION web)
  install(FILES assets/bluebookos.uni DESTINATION assets)
endif()
install(FILES assets/Wallpaper1.png DESTINATION assets)
install(FILES "${CMAKE_BINARY_DIR}/licenses.txt" "${CMAKE_BINARY_DIR}/dependency-sources.tsv"
              LICENSE THIRD_PARTY.md DESTINATION .)

enable_testing()
set(BLUEBOOKOS_TESTS test_plugins test_tidelock test_terminal_emulator test_file_applets test_text_applets
                   test_archive_applets test_misc_applets test_filter_applets test_lzop_applets test_persistence)
if(NOT BLUEBOOKOS_WASM)
  list(APPEND BLUEBOOKOS_TESTS test_hash test_vfs test_vcs test_prompt test_tools)
endif()
foreach(test IN LISTS BLUEBOOKOS_TESTS)
  add_executable(${test} tests/${test}.cpp)
  target_link_libraries(${test} PRIVATE bluebookos_kernel)
  if(test STREQUAL "test_terminal_emulator")
    target_link_libraries(${test} PRIVATE bluebookos_terminal)
  endif()
  target_compile_definitions(${test} PRIVATE BLUEBOOKOS_TEST)
  # Even release builds must execute the checks and setup inside assert().
  target_compile_options(${test} PRIVATE -UNDEBUG)
  add_test(NAME ${test} COMMAND ${test})
endforeach()
add_custom_target(bluebookos_tests DEPENDS ${BLUEBOOKOS_TESTS})
