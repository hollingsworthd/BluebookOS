#include "ui/terminal_emulator.hpp"

#include <cassert>

int main() {
  TerminalEmulator t(40, 5);
  t.line("BluebookOS:$ echo hello");
  assert(t.text(0, 0, t.cols) == "BluebookOS:$ echo hello");
  t.line("\x1b[1;38;2;1;2;3mπ\x1b[0m");
  auto styled = t.cell(1, 0);
  assert(styled.attrs.bold && styled.fg.rgb.red == 1 && styled.fg.rgb.green == 2 &&
         styled.fg.rgb.blue == 3);
  assert(t.text(1, 0, 20) == "π");
  t.line("\x1b[?1049h\x1b[6n\x1b[?25l");
  assert(!t.alternate && t.cursor_visible && t.take_output().empty());
  t.feed("\x1b[?1049h\x1b[?25l\x1b[2J\x1b[H");
  t.feed("hello\r\x1b[2Kworld\x1b[3;7");
  t.feed("H\x1b[6n");
  assert(t.text(0, 0, 5) == "world");
  assert(t.alternate && t.history() == 0 && !t.cursor_visible);
  assert(t.cursor().row == 2 && t.cursor().col == 6);
  assert(t.take_output() == "\x1b[3;7R");
  t.feed("\x1b[?1h\x1b[?2004h\x1b[?1000h");
  assert(t.mouse);
  vterm_keyboard_key(t.vt, VTERM_KEY_UP, VTERM_MOD_NONE);
  t.paste("two\nlines");
  assert(t.take_output() == "\x1bOA\x1b[200~two\nlines\x1b[201~");
  t.feed("\x1b[?1049l\x1b[?25h");
  assert(!t.alternate && t.cursor_visible && t.text(0, 0, 11) == "BluebookOS:");
  for (int i = 0; i < 20; ++i) t.line("line " + std::to_string(i));
  assert(t.history() && t.text(-1, 0, 40) == "line 15");
  t.resize(48, 8);
  assert(t.cols == 48 && t.rows == 8 && t.text(6, 0, 40) == "line 19");
  t.feed("\x1b[3J\x1b[2J\x1b[H");
  assert(!t.history() && t.text(0, 0, t.cols).empty());
}
