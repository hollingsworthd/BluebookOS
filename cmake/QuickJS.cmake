# Build the engine alone. quickjs-libc, including its host filesystem,
# process and module-loading helpers, is deliberately excluded.
bluebookos_source(bluebookos_quickjs
  https://codeload.github.com/quickjs-ng/quickjs/tar.gz/refs/tags/v0.18.0
  28bcd89aa3683fd2a946537e5ce3f11cc46b5cbf3383c7561aaef3df5ff9f1dd)

add_library(bluebookos_js STATIC
  src/kernel/js_runtime.cpp
  ${bluebookos_quickjs_DIR}/quickjs.c
  ${bluebookos_quickjs_DIR}/dtoa.c
  ${bluebookos_quickjs_DIR}/libregexp.c
  ${bluebookos_quickjs_DIR}/libunicode.c
)
target_include_directories(bluebookos_js PRIVATE ${bluebookos_quickjs_DIR})
target_compile_definitions(bluebookos_js PRIVATE _GNU_SOURCE)
target_link_libraries(bluebookos_js PRIVATE m)

configure_file("${bluebookos_quickjs_DIR}/LICENSE" QuickJS-NG-LICENSE.txt COPYONLY)
