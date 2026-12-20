# This script runs at build time, after file(GENERATE) has produced the notices.
cmake_minimum_required(VERSION 3.20)
set(files BluebookOS-LICENSE.txt THIRD_PARTY.md dependency-sources.tsv
    core-NOTICE.txt imgui-LICENSE.txt sokol-LICENSE.txt nlohmann-json-LICENSE.txt
    sqlite-NOTICE.txt QuickJS-NG-LICENSE.txt unicode-LICENSE.txt
    terminal-NOTICE.txt libvterm-LICENSE.txt JetBrainsMono-OFL.txt
    archive-NOTICE.txt libarchive-LICENSE.txt libarchive-compress-LICENSE.txt
    bzip2-LICENSE.txt zlib-LICENSE.txt liblzma-LICENSE.txt
    mbedtls-LICENSE.txt lzokay-LICENSE.txt)
if(WASM)
  list(APPEND files wasm-runtime-NOTICE.txt)
else()
  list(APPEND files httplib-LICENSE.txt web/vendor/xterm.LICENSE.txt
      web/vendor/xterm_fit.LICENSE.txt web/vendor/xterm_links.LICENSE.txt
      web/vendor/xterm_search.LICENSE.txt)
endif()
set(text "BluebookOS\nApache License 2.0 and dependency notices\n\n")
foreach(name IN LISTS files)
  file(READ "${ROOT}/${name}" contents)
  if(contents STREQUAL "")
    message(FATAL_ERROR "Missing content in ${name}")
  endif()
  string(APPEND text "============ ${name} ============\n\n${contents}\n\n")
endforeach()
set(path "${ROOT}/licenses.txt")
file(WRITE "${path}.new" "${text}")
configure_file("${path}.new" "${path}" COPYONLY)
file(REMOVE "${path}.new")
if(NOT WASM)
  configure_file("${path}" "${ROOT}/web/licenses.txt" COPYONLY)
endif()
