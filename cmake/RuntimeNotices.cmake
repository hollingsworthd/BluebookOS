# Emscripten statically links its C/C++ runtime and emits JS support code.
# Pull notices from the selected SDK so a toolchain update uses its own terms.
function(bluebookos_runtime_notices)
  set(sdk "${EMSCRIPTEN_ROOT_PATH}")
  set(lib "${sdk}/system/lib")
  set(text [=[WebAssembly runtime

Emscripten (MIT option), including WebGL, IDBFS, stubs and JS glue.
Copyright 2010-2026 The Emscripten Authors. Includes Node.js path utilities.
dlmalloc 2.8.6 by Doug Lea is dedicated to the public domain (CC0).
The LLVM compiler runtime, libc++ and libc++abi use Apache-2.0 with LLVM exceptions.
musl uses MIT and the accompanying component notices. Arm math functions
use the MIT terms. The build records the static selections in runtime-objects.tsv.

]=])
  foreach(rel LICENSE system/lib/libc/musl/COPYRIGHT system/lib/compiler-rt/LICENSE.TXT
              system/lib/libcxx/LICENSE.TXT system/lib/libcxxabi/LICENSE.TXT)
    file(READ "${sdk}/${rel}" license)
    string(APPEND text "${rel}\n\n${license}\n\n")
  endforeach()

  # musl's COPYRIGHT refers to the terms in the individual source files.
  set(units regex/regcomp.c regex/regexec.c regex/tre-mem.c regex/tre.h stdlib/qsort.c)
  foreach(unit __cos __cosdf __rem_pio2 __rem_pio2_large __rem_pio2f __sin __sindf __tan
               acos acosf asin atan atan2 atan2f atanf cbrt cos cosf exp exp_data expm1
               log log10 log1p log2 log2_data log_data logf logf_data pow pow_data
               powf powf_data sin sinf tan)
    list(APPEND units "math/${unit}.c")
  endforeach()
  set(keys)
  foreach(unit IN LISTS units)
    file(READ "${lib}/libc/musl/src/${unit}" source LIMIT 4096)
    string(FIND "${source}" "Copyright" index)
    if(index LESS 0)
      message(FATAL_ERROR "Review Emscripten's updated musl notices for ${unit}")
    endif()
    string(SUBSTRING "${source}" 0 ${index} before)
    string(FIND "${before}" "/*" start REVERSE)
    string(SUBSTRING "${source}" ${start} -1 body)
    string(FIND "${body}" "*/" end)
    if(end LESS 0)
      message(FATAL_ERROR "Incomplete notice for ${unit}")
    endif()
    math(EXPR length "${end} + 2")
    string(SUBSTRING "${body}" 0 ${length} block)
    string(SHA256 id "${block}")
    if(NOT id IN_LIST keys)
      list(APPEND keys "${id}")
      set(credit_${id} "${block}")
    endif()
    string(APPEND names_${id} "${unit} ")
  endforeach()
  foreach(id IN LISTS keys)
    string(APPEND text "${names_${id}}\n${credit_${id}}\n\n")
  endforeach()
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/wasm-runtime-NOTICE.txt"
       CONTENT "${text}" @ONLY)
endfunction()

bluebookos_runtime_notices()
