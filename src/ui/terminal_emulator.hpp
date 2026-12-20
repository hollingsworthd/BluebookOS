#pragma once

#include <vterm.h>

#include <deque>
#include <string>
#include <string_view>
#include <vector>

// Rows [0, rows) are the live screen. Negative rows are scrollback.
class TerminalEmulator {
public:
  explicit TerminalEmulator(int cols = 80, int rows = 24);
  ~TerminalEmulator();
  TerminalEmulator(const TerminalEmulator&) = delete;
  TerminalEmulator& operator=(const TerminalEmulator&) = delete;

  void resize(int cols, int rows);
  void feed(std::string_view bytes); // Trusted interactive PTY stream.
  void line(std::string_view text);  // BluebookOS output, including plugin text.
  std::string take_output();
  void paste(std::string_view bytes);
  int history() const;
  VTermPos cursor() const;
  VTermScreenCell cell(int row, int col) const;
  std::string text(int row, int start, int end) const;
  void focus(bool focused);

  VTerm* const vt;
  int cols, rows;
  bool alternate = false, cursor_visible = true, mouse = false;
  int cursor_shape = VTERM_PROP_CURSORSHAPE_BLOCK;

private:
  VTermScreen* const screen_;
  std::deque<std::vector<VTermScreenCell>> history_;
  std::string output_;
  bool focused_ = false;
  int csi_args_ = 0, digits_ = 0;
};
