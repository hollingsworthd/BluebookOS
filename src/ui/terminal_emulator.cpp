#include "ui/terminal_emulator.hpp"

#include <algorithm>
#include <utility>

TerminalEmulator::TerminalEmulator(int cols, int rows)
    : vt(vterm_new(rows, cols)), cols(cols), rows(rows), screen_(vterm_obtain_screen(vt)) {
  vterm_set_utf8(vt, 1);
  vterm_screen_enable_altscreen(screen_, 1);
  vterm_screen_enable_reflow(screen_, true);
  vterm_screen_set_damage_merge(screen_, VTERM_DAMAGE_SCREEN);
  vterm_output_set_callback(vt, [](const char* data, size_t size, void* user) {
    static_cast<TerminalEmulator*>(user)->output_.append(data, size);
  }, this);

  static const VTermScreenCallbacks callbacks = {
    .settermprop = [](VTermProp prop, VTermValue* value, void* user) {
      auto& t = *static_cast<TerminalEmulator*>(user);
      if (prop == VTERM_PROP_ALTSCREEN) t.alternate = value->boolean;
      if (prop == VTERM_PROP_CURSORVISIBLE) t.cursor_visible = value->boolean;
      if (prop == VTERM_PROP_CURSORSHAPE) t.cursor_shape = value->number;
      if (prop == VTERM_PROP_MOUSE) t.mouse = value->number != VTERM_PROP_MOUSE_NONE;
      return 1;
    },
    .sb_pushline = [](int width, const VTermScreenCell* cells, void* user) {
      auto& lines = static_cast<TerminalEmulator*>(user)->history_;
      // Keep short lines compact, particularly on wide displays.
      while (width && !cells[width-1].chars[0] && VTERM_COLOR_IS_DEFAULT_BG(&cells[width-1].bg))
        --width;
      lines.emplace_back(cells, cells + width);
      if (lines.size() > 2000) lines.pop_front();
      return 1;
    },
    .sb_popline = [](int width, VTermScreenCell* cells, void* user) {
      auto& lines = static_cast<TerminalEmulator*>(user)->history_;
      if (lines.empty()) return 0;
      int n = std::min(width, static_cast<int>(lines.back().size()));
      std::copy_n(lines.back().data(), n, cells);
      VTermScreenCell blank{};
      blank.width = 1;
      blank.fg.type = VTERM_COLOR_DEFAULT_FG;
      blank.bg.type = VTERM_COLOR_DEFAULT_BG;
      std::fill(cells + n, cells + width, blank);
      lines.pop_back();
      return 1;
    },
    .sb_clear = [](void* user) {
      static_cast<TerminalEmulator*>(user)->history_.clear();
      return 1;
    }
  };
  vterm_screen_set_callbacks(screen_, &callbacks, this);
  vterm_screen_reset(screen_, 1);
}

TerminalEmulator::~TerminalEmulator() { vterm_free(vt); }

void TerminalEmulator::resize(int width, int height) {
  if (width == cols && height == rows) return;
  cols = width;
  rows = height;
  vterm_set_size(vt, rows, cols);
}

void TerminalEmulator::feed(std::string_view data) {
  // libvterm 0.3 has a fixed 16-argument CSI buffer. Cancel overlong
  // sequences before forwarding them, including across PTY read boundaries.
  size_t start = 0;
  for (size_t i = 0; i < data.size(); ++i) {
    unsigned char c = data[i];
    if (c == 27) {
      csi_args_ = -1;
      digits_ = 0;
    } else if (csi_args_ && c >= 32 && c != 127) {
      if (csi_args_ == -1) csi_args_ = c == '[' ? 1 : 0;
      else if (c == ':' || c == ';') { ++csi_args_; digits_ = 0; }
      else if (c >= '0' && c <= '9') ++digits_;
      else if (c >= 64) csi_args_ = 0;
      if (csi_args_ > 16 || digits_ > 7) {
        vterm_input_write(vt, data.data() + start, i - start);
        vterm_input_write(vt, "\x18", 1);
        start = i + 1;
        csi_args_ = digits_ = 0;
      }
    }
  }
  if (start < data.size()) vterm_input_write(vt, data.data() + start, data.size() - start);
  vterm_screen_flush_damage(screen_);
}

void TerminalEmulator::line(std::string_view text) {
  // Programs can style their text, but cannot control the host terminal,
  // issue OSC clipboard commands or change input/reporting modes.
  std::string formatted;
  formatted.reserve(text.size() + 8);
  for (size_t i = 0; i < text.size(); ++i) {
    unsigned char c = text[i];
    if (c == 27 && text.substr(i, 2) == "\x1b[") {
      size_t end = text.find_first_not_of("0123456789;:", i + 2);
      if (end != text.npos && text[end] == 'm') {
        formatted.append(text.substr(i, end + 1 - i));
        i = end;
      }
    } else if (c == '\n') formatted += "\r\n";
    else if (c == '\t' || c >= 32) formatted += c;
  }
  if (!formatted.ends_with('\n')) formatted += "\r\n";
  formatted += "\x1b[0m";
  feed(formatted);
}

std::string TerminalEmulator::take_output() { return std::exchange(output_, {}); }

void TerminalEmulator::paste(std::string_view bytes) {
  vterm_keyboard_start_paste(vt);
  output_.append(bytes);
  vterm_keyboard_end_paste(vt);
}

void TerminalEmulator::focus(bool focused) {
  if (focused == focused_) return;
  focused_ = focused;
  if (focused) vterm_state_focus_in(vterm_obtain_state(vt));
  else vterm_state_focus_out(vterm_obtain_state(vt));
}

int TerminalEmulator::history() const { return alternate ? 0 : static_cast<int>(history_.size()); }

VTermPos TerminalEmulator::cursor() const {
  VTermPos pos{};
  vterm_state_get_cursorpos(vterm_obtain_state(vt), &pos);
  return pos;
}

VTermScreenCell TerminalEmulator::cell(int row, int col) const {
  VTermScreenCell result{};
  result.width = 1;
  result.fg.type = VTERM_COLOR_DEFAULT_FG;
  result.bg.type = VTERM_COLOR_DEFAULT_BG;
  if (row >= 0) vterm_screen_get_cell(screen_, {row, col}, &result);
  else if (row >= -history()) {
    const auto& line = history_[history() + row];
    if (col >= 0 && col < static_cast<int>(line.size())) result = line[col];
  }
  if (VTERM_COLOR_IS_INDEXED(&result.fg)) vterm_screen_convert_color_to_rgb(screen_, &result.fg);
  if (VTERM_COLOR_IS_INDEXED(&result.bg)) vterm_screen_convert_color_to_rgb(screen_, &result.bg);
  return result;
}

std::string TerminalEmulator::text(int row, int start, int end) const {
  std::string result;
  for (int x = start; x < end; ++x) {
    auto c = cell(row, x);
    if (c.chars[0] == UINT32_MAX) continue;
    if (!c.chars[0] || c.attrs.conceal) { result += ' '; continue; }
    for (uint32_t cp : c.chars) {
      if (!cp) break;
      if (cp < 0x80) result += static_cast<char>(cp);
      else {
        if (cp >= 0x10000) {
          result += static_cast<char>(0xf0 | (cp >> 18));
          result += static_cast<char>(0x80 | ((cp >> 12) & 63));
        } else if (cp >= 0x800) result += static_cast<char>(0xe0 | (cp >> 12));
        if (cp >= 0x800) result += static_cast<char>(0x80 | ((cp >> 6) & 63));
        else result += static_cast<char>(0xc0 | (cp >> 6));
        result += static_cast<char>(0x80 | (cp & 63));
      }
    }
  }
  while (!result.empty() && result.back() == ' ') result.pop_back();
  return result;
}
