# The package-level licenses omit some file-specific copyright notices and
# embedded components. Use the pinned Unicode data's own permission notice.
file(READ "${bluebookos_quickjs_DIR}/libunicode-table.h" unicode_header LIMIT 4096)
string(FIND "${unicode_header}" "UNICODE LICENSE V3" unicode_start)
if(unicode_start LESS 0)
  message(FATAL_ERROR "Check the license of QuickJS-NG's Unicode tables")
endif()
string(SUBSTRING "${unicode_header}" ${unicode_start} -1 unicode_header)
string(FIND "${unicode_header}" "*/" unicode_end)
if(unicode_end LESS 0)
  message(FATAL_ERROR "Incomplete QuickJS-NG Unicode license")
endif()
string(SUBSTRING "${unicode_header}" 0 ${unicode_end} unicode_license)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/unicode-LICENSE.txt" CONTENT "${unicode_license}")

set(core_notice [=[Additional MIT-licensed components

Dear ImGui's modified stb_rect_pack, stb_textedit and stb_truetype
(MIT option of the dual license)
Copyright (c) 2017 Sean Barrett

nlohmann/json
Copyright (c) 2013-2023 Niels Lohmann <https://nlohmann.me>
UTF-8 decoder: Copyright (c) 2008-2009 Björn Hoehrmann <bjoern@hoehrmann.de>
Modified Grisu2: Copyright (c) 2009 Florian Loitsch <https://florian.loitsch.com/>

QuickJS-NG (additional source and header copyrights)
]=])
set(js_headers quickjs.c quickjs.h list.h cutils.h dtoa.c dtoa.h libregexp.c
  libregexp.h libregexp-opcode.h libunicode.c libunicode.h quickjs-atom.h quickjs-opcode.h)
if(NOT BLUEBOOKOS_WASM)
  list(APPEND js_headers quickjs-c-atomics.h)
endif()
set(js_copyrights)
foreach(source IN LISTS js_headers)
  file(STRINGS "${bluebookos_quickjs_DIR}/${source}" holders LIMIT_INPUT 1024
    REGEX "^ [*] Copyright" ENCODING UTF-8)
  list(APPEND js_copyrights ${holders})
endforeach()
list(REMOVE_DUPLICATES js_copyrights)
list(TRANSFORM js_copyrights REPLACE "^ [*] " "")
list(JOIN js_copyrights "\n" js_copyrights)
string(APPEND core_notice "${js_copyrights}\n\n")
if(NOT BLUEBOOKOS_WASM)
  string(APPEND core_notice "cpp-httplib\nCopyright (c) 2023 Yuji Hirose. All rights reserved.\n\n")
endif()

# These components are excluded in the normal build. Retain attribution
# here so restoring either ImGui feature also restores its notice.
get_target_property(imgui_defines bluebookos COMPILE_DEFINITIONS)
if(NOT "IMGUI_DISABLE_DEFAULT_FONT" IN_LIST imgui_defines)
  string(APPEND core_notice [=[Dear ImGui default fonts
ProggyClean: Copyright (c) 2004, 2005 Tristan Grimmer
ProggyForever: Copyright (c) 2026 Disco Hello, Copyright (c) 2019,2023 Tristan Grimmer

]=])
endif()
file(READ "${imgui_DIR}/LICENSE.txt" mit_license)
string(FIND "${mit_license}" "Permission is hereby granted," mit_start)
if(mit_start LESS 0)
  message(FATAL_ERROR "Check the MIT terms for embedded components")
endif()
string(SUBSTRING "${mit_license}" ${mit_start} -1 mit_terms)
string(APPEND core_notice "${mit_terms}\n" [=[Other embedded components

QuickJS-NG Unicode data: see unicode-LICENSE.txt (Unicode License v3).

nlohmann/json incorporates parts of Abseil, Copyright 2018 The Abseil Authors
(Apache License 2.0, see BluebookOS-LICENSE.txt) and Hedley, Copyright 2016-2021
Evan Nemerson <evan@nemerson.com> (CC0 1.0 Universal,
https://creativecommons.org/publicdomain/zero/1.0/).

Dear ImGui includes public-domain decompression code from Sean Barrett's stb.h.
Sokol credits GLFW for portions of its platform code (zlib/libpng license,
https://www.glfw.org/license.html).
]=])
if(NOT "IMGUI_DISABLE_OBSOLETE_FUNCTIONS" IN_LIST imgui_defines)
  string(APPEND core_notice [=[

Dear ImGui's Japanese glyph ranges adapt the following lists into 2,999
delta-encoded ideogram code points, omitting U+20B9F:
List of Joyo Kanji by Japan's Agency for Cultural Affairs
https://www.bunka.go.jp/kokugo_nihongo/sisaku/joho/joho/kijun/naikaku/kanji/
List of Jinmeiyo Kanji by Japan's Ministry of Justice
http://www.moj.go.jp/MINJI/minji86.html
Creative Commons Attribution 4.0 International (CC BY 4.0)
https://creativecommons.org/licenses/by/4.0/legalcode
Generation script: https://github.com/vaiorabbit/everyday_use_kanji
]=])
endif()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/core-NOTICE.txt" CONTENT "${core_notice}")
