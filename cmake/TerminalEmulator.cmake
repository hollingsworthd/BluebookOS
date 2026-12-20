bluebookos_source(vterm
  https://deb.debian.org/debian/pool/main/libv/libvterm/libvterm_0.3.3.orig.tar.gz
  09156f43dd2128bd347cbeebe50d9a571d32c64e0cf18d211197946aff7226e0)
bluebookos_source(terminal_font
  https://codeload.github.com/JetBrains/JetBrainsMono/zip/refs/tags/v2.304
  37061c06805ff41da20af69407634809b349d8b73508ef66b52390903b6abfd4)

add_library(bluebookos_terminal STATIC
  src/ui/terminal_emulator.cpp
  ${vterm_DIR}/src/encoding.c
  ${vterm_DIR}/src/keyboard.c
  ${vterm_DIR}/src/mouse.c
  ${vterm_DIR}/src/parser.c
  ${vterm_DIR}/src/pen.c
  ${vterm_DIR}/src/screen.c
  ${vterm_DIR}/src/state.c
  ${vterm_DIR}/src/unicode.c
  ${vterm_DIR}/src/vterm.c)
target_include_directories(bluebookos_terminal PUBLIC "${vterm_DIR}/include")

# Embed the no-ligature mono font for identical cell sizing without a runtime
# dependency on system fonts or network access.
file(READ "${terminal_font_DIR}/fonts/ttf/JetBrainsMonoNL-Regular.ttf" font_hex HEX)
string(REGEX REPLACE "(..)" "0x\\1," font_data "${font_hex}")
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/terminal_font.hpp"
     CONTENT "static unsigned char terminal_font[] = {@font_data@};" @ONLY)
configure_file("${terminal_font_DIR}/OFL.txt" JetBrainsMono-OFL.txt COPYONLY)
configure_file("${vterm_DIR}/LICENSE" libvterm-LICENSE.txt COPYONLY)
