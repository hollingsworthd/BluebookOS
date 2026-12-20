# Include after TerminalEmulator.cmake and, for bluebookosd, WebTerminal.cmake.
# The MIT terms in libvterm and libtermkey are identical. libvterm's utf8.h
# identifies the latter as the source of its adapted conversion functions.
function(bluebookos_terminal_notices)
  file(READ "${vterm_DIR}/LICENSE" vterm_license)
  file(READ "${vterm_DIR}/src/unicode.c" width_header LIMIT 4096)
  string(FIND "${width_header}" "Markus Kuhn --" start)
  string(FIND "${width_header}" "Latest version:" end)
  if(start LESS 0 OR end LESS_EQUAL start)
    message(FATAL_ERROR "Review the libvterm wcwidth notice")
  endif()
  math(EXPR length "${end} - ${start}")
  string(SUBSTRING "${width_header}" ${start} ${length} width_notice)
  string(REGEX REPLACE "\n [*] ?" "\n" width_notice "${width_notice}")
  string(STRIP "${width_notice}" width_notice)
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/terminal-NOTICE.txt" CONTENT [=[
JetBrains Mono NL Regular 2.304 (unmodified embedded font)
Copyright 2020 The JetBrains Mono NL Project Authors (https://github.com/JetBrains/JetBrainsMonoNL)
https://github.com/JetBrains/JetBrainsMono
The font remains under the SIL Open Font License 1.1, included in JetBrainsMono-OFL.txt.

libvterm 0.3.3 includes UTF-8 helpers adapted from libtermkey.
https://sources.debian.org/src/libtermkey/0.22-2/LICENSE/
Copyright (c) 2007-2011 Paul Evans <leonerd@leonerd.org.uk>
The following MIT terms cover libtermkey and libvterm.
@vterm_license@

libvterm character widths, adapted from https://www.cl.cam.ac.uk/~mgk25/ucs/wcwidth.c
@width_notice@
]=] @ONLY)

  if(BLUEBOOKOS_WASM)
    return()
  endif()

  # Unicode data also ships inside the browser-only xterm.js bundle. Keep
  # the permission notice with that bundle when web/ is served separately.
  file(READ "${bluebookos_quickjs_DIR}/libunicode-table.h" header LIMIT 4096)
  string(REGEX MATCH "UNICODE LICENSE V3[^*]+" unicode_notice "${header}")
  if(NOT unicode_notice MATCHES "authorization of the copyright holder")
    message(FATAL_ERROR "Review the Unicode data license")
  endif()

  # Production JS strips the module comments. Recover the distinct notices
  # from each pinned .js.map without distributing the source maps themselves.
  foreach(pkg IN ITEMS xterm xterm_fit xterm_links xterm_search)
    file(READ "${${pkg}_DIR}/package.json" manifest)
    string(JSON main GET "${manifest}" main)
    file(READ "${${pkg}_DIR}/${main}.map" map)
    file(READ "${${pkg}_DIR}/LICENSE" license)
    string(REGEX MATCHALL "Copyright [(]c[)] [0-9, -]+ The xterm[.]js authors[.] All rights reserved[.]" credits "${map}")
    if(NOT credits OR NOT map MATCHES "webpack/universalModuleDefinition")
      message(FATAL_ERROR "Review the bundled notices for ${pkg}")
    endif()
    list(REMOVE_DUPLICATES credits)
    list(JOIN credits "\n" credits)
    string(APPEND credits "\n\nwebpack bootstrap (https://github.com/webpack/webpack)\nCopyright JS Foundation and other contributors")
    if(map MATCHES "Copyright [(]c[)] Microsoft Corporation")
      string(APPEND credits "\n\nVisual Studio Code modules (https://github.com/microsoft/vscode)\nCopyright (c) 2015 - present Microsoft Corporation\nCopyright (c) Microsoft Corporation. All rights reserved.")
    endif()
    if(map MATCHES "Adapted from WinJS")
      string(APPEND credits "\n\nWinJS utilities (https://github.com/winjs/winjs)\nCopyright (c) Microsoft Corporation. All rights reserved.")
    endif()
    set(data_notice "")
    if(pkg STREQUAL "xterm")
      string(APPEND credits "\n\nOriginal JavaScript VT100 design (https://bellard.org/jslinux/)\nCopyright (c) 2011 Fabrice Bellard")
      set(data_notice "\nCharacter width data\n${width_notice}\n\n${unicode_notice}")
    endif()
    file(CONFIGURE OUTPUT "${BLUEBOOKOS_WEB_ROOT}/vendor/${pkg}.LICENSE.txt" CONTENT [=[
Bundled MIT notices
@credits@

@license@
@data_notice@
]=] @ONLY)
  endforeach()
endfunction()

bluebookos_terminal_notices()
