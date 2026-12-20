#include "ui/terminal.hpp"
#include "ui/terminal_emulator.hpp"
#include "kernel/terminal.hpp"
#include "platform/pty.hpp"
#include "terminal_font.hpp"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#ifdef BLUEBOOKOS_WASM
#include <emscripten.h>
#endif

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace {
ImFont* mono = nullptr;
bool expanded = false;
constexpr int no_match = -100000;

bool lan_terminal() {
#ifdef BLUEBOOKOS_WASM
  static const bool lan = EM_ASM_INT({
    const host = location.hostname;
    return location.protocol === "https:" && host !== "127.0.0.1" &&
           host !== "localhost" && host !== "[::1]";
  });
  return lan;
#else
  return false;
#endif
}

struct Tab {
  TerminalEmulator shell;
  std::unique_ptr<TerminalEmulator> host;
  Pty pty;
  std::string command, draft, query;
  std::deque<std::string> history;
  int previous = 0, offset = 0, match = no_match;
  bool searching = false, focus_input = true, selected = false;
  VTermPos start{}, end{};

  Tab() {
    shell.line("Use help for commands, man NAME for usage or ask TEXT for chat.");
    shell.line("Create a text utility with generate NAME DESCRIPTION. Try tidelock to play.");
  }
  TerminalEmulator& term() { return host ? *host : shell; }

  void reset_view() {
    offset = 0;
    selected = searching = false;
    match = no_match;
    focus_input = true;
  }

  void open() {
    auto result = pty.start(shell.cols, shell.rows);
    if (!is_ok(result.err)) { shell.line(result.msg); return; }
    host = std::make_unique<TerminalEmulator>(shell.cols, shell.rows);
    reset_view();
  }

  void request_host() {
    if (lan_terminal()) open();
    else ImGui::OpenPopup("Enable host access?");
  }

  void close() {
    pty.close();
    host.reset();
    reset_view();
  }

  void poll() {
    if (!host || !pty.running()) return;
    std::string bytes = pty.read();
    if (bytes.empty()) return;
    int old = host->history();
    host->feed(bytes);
    if (offset) offset = std::clamp(offset + host->history() - old, 0, host->history());
    auto reply = host->take_output();
    if (!reply.empty()) pty.write(reply);
  }

  void copy() {
    auto& t = term();
    VTermPos a = { -offset, 0 }, b = { t.rows - 1 - offset, t.cols - 1 };
    if (selected) { a = start; b = end; }
    if (vterm_pos_cmp(a, b) > 0) std::swap(a, b);
    std::string text;
    for (int row = a.row; row <= b.row; ++row) {
      if (row != a.row) text += '\n';
      text += t.text(row, row == a.row ? a.col : 0, row == b.row ? b.col + 1 : t.cols);
    }
    while (text.ends_with('\n')) text.pop_back();
    ImGui::SetClipboardText(text.c_str());
  }

  void paste() {
    const char* data = ImGui::GetClipboardText();
    if (!data) return;
    std::string text(data);
    std::erase(text, '\x1b');
    if (host) {
      host->paste(text);
    } else {
      std::replace(text.begin(), text.end(), '\n', ' ');
      std::erase(text, '\r');
      command += text;
      focus_input = true;
    }
    offset = 0;
  }

  void find(int direction) {
    auto& t = term();
    int row = match == no_match ? (direction < 0 ? t.rows : -t.history() - 1) : match;
    match = no_match;
    if (query.empty()) return;
    for (int n = 0; n < t.history() + t.rows; ++n) {
      row += direction;
      if (row < -t.history()) row = t.rows - 1;
      if (row >= t.rows) row = -t.history();
      if (t.text(row, 0, t.cols).find(query) == std::string::npos) continue;
      offset = std::clamp(t.rows / 2 - row, 0, t.history());
      match = row;
      return;
    }
  }
};

bool pressed(ImGuiKey key) { return ImGui::IsKeyPressed(key, false); }

bool control() {
  const auto& io = ImGui::GetIO();
  return io.ConfigMacOSXBehaviors ? io.KeySuper : io.KeyCtrl;
}

bool shortcut(ImGuiKey key) {
  auto& io = ImGui::GetIO();
  return ImGui::IsWindowFocused() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) &&
         ((control() && io.KeyShift) || (io.ConfigMacOSXBehaviors && io.KeyCtrl)) && pressed(key);
}

VTermModifier modifiers() {
  auto& io = ImGui::GetIO();
  return static_cast<VTermModifier>((control() ? VTERM_MOD_CTRL : 0) |
      (io.KeyShift ? VTERM_MOD_SHIFT : 0) | (io.KeyAlt ? VTERM_MOD_ALT : 0));
}

void host_keys(Tab& tab) {
  auto& t = tab.term();
  auto& io = ImGui::GetIO();
  static const std::pair<ImGuiKey, VTermKey> special[] = {
    {ImGuiKey_Enter,VTERM_KEY_ENTER}, {ImGuiKey_KeypadEnter,VTERM_KEY_ENTER},
    {ImGuiKey_Tab,VTERM_KEY_TAB}, {ImGuiKey_Escape,VTERM_KEY_ESCAPE},
    {ImGuiKey_Backspace,VTERM_KEY_BACKSPACE}, {ImGuiKey_Delete,VTERM_KEY_DEL},
    {ImGuiKey_Insert,VTERM_KEY_INS}, {ImGuiKey_Home,VTERM_KEY_HOME}, {ImGuiKey_End,VTERM_KEY_END},
    {ImGuiKey_LeftArrow,VTERM_KEY_LEFT}, {ImGuiKey_RightArrow,VTERM_KEY_RIGHT},
    {ImGuiKey_UpArrow,VTERM_KEY_UP}, {ImGuiKey_DownArrow,VTERM_KEY_DOWN},
    {ImGuiKey_PageUp,VTERM_KEY_PAGEUP}, {ImGuiKey_PageDown,VTERM_KEY_PAGEDOWN}
  };
  for (auto [key, code] : special) {
    if (io.KeyShift && (key == ImGuiKey_PageUp || key == ImGuiKey_PageDown)) continue;
    if (ImGui::IsKeyPressed(key)) vterm_keyboard_key(t.vt, code, modifiers());
  }
  for (int i = 0; i < 12; ++i)
    if (pressed(static_cast<ImGuiKey>(ImGuiKey_F1 + i)))
      vterm_keyboard_key(t.vt, static_cast<VTermKey>(VTERM_KEY_FUNCTION(i + 1)), modifiers());

  if (control() && !io.KeyShift && !io.KeyAlt) {
    for (int i = 0; i < 26; ++i)
      if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_A + i)))
        vterm_keyboard_unichar(t.vt, i + 1, VTERM_MOD_NONE);
    if (pressed(ImGuiKey_LeftBracket)) vterm_keyboard_key(t.vt, VTERM_KEY_ESCAPE, VTERM_MOD_NONE);
    if (pressed(ImGuiKey_Backslash)) vterm_keyboard_unichar(t.vt, 28, VTERM_MOD_NONE);
  } else if (!control() && !io.KeyCtrl) {
    for (auto cp : io.InputQueueCharacters)
      if (cp >= 32 && cp != 127)
        vterm_keyboard_unichar(t.vt, cp, io.KeyAlt && cp < 128 ? VTERM_MOD_ALT : VTERM_MOD_NONE);
  }
}

void pointer(Tab& tab, ImVec2 origin, float width, float height) {
  auto& t = tab.term();
  auto& io = ImGui::GetIO();
  bool hover = ImGui::IsItemHovered();
  if (!hover && !ImGui::IsItemActive()) return;
  int col = std::clamp(static_cast<int>((io.MousePos.x-origin.x) / width), 0, t.cols-1);
  int row = std::clamp(static_cast<int>((io.MousePos.y-origin.y) / height), 0, t.rows-1);
  if (tab.host && t.mouse && !io.KeyShift && !tab.offset) {
    vterm_mouse_move(t.vt, row, col, modifiers());
    constexpr int buttons[] = {1, 3, 2};
    for (int i = 0; i < 3; ++i) {
      if (ImGui::IsMouseClicked(i)) vterm_mouse_button(t.vt, buttons[i], true, modifiers());
      if (ImGui::IsMouseReleased(i)) vterm_mouse_button(t.vt, buttons[i], false, modifiers());
    }
    if (io.MouseWheel) vterm_mouse_button(t.vt, io.MouseWheel > 0 ? 4 : 5, true, modifiers());
    return;
  }
  if (io.MouseWheel) {
    if (t.alternate && tab.host)
      vterm_keyboard_key(t.vt, io.MouseWheel > 0 ? VTERM_KEY_UP : VTERM_KEY_DOWN, VTERM_MOD_NONE);
    else tab.offset = std::clamp(tab.offset + int(std::round(io.MouseWheel * 3)), 0, t.history());
  }
  if (ImGui::IsMouseClicked(0)) {
    tab.start = {row - tab.offset, col};
    tab.selected = false;
    tab.focus_input = true;
  }
  if (ImGui::IsMouseDragging(0) && ImGui::IsItemActive()) {
    tab.end = {row - tab.offset, col};
    tab.selected = true;
  }
}

ImU32 color(VTermColor c) {
  if (VTERM_COLOR_IS_DEFAULT_BG(&c)) return IM_COL32(13, 14, 20, 255);
  if (VTERM_COLOR_IS_DEFAULT_FG(&c)) return IM_COL32(229, 231, 240, 255);
  return IM_COL32(c.rgb.red, c.rgb.green, c.rgb.blue, 255);
}

// Visit only the visible grid, irrespective of scrollback length.
void draw_grid(Tab& tab, ImVec2 origin, float w, float h, bool focus) {
  auto& t = tab.term();
  auto* list = ImGui::GetWindowDrawList();
  auto a = tab.start, b = tab.end;
  if (vterm_pos_cmp(a, b) > 0) std::swap(a, b);
  auto pos = t.cursor();
  bool blink = std::fmod(ImGui::GetTime(), 1.0) < .5;
  for (int y = 0; y < t.rows; ++y) {
    int row = y - tab.offset;
    for (int x = 0; x < t.cols; ++x) {
      auto c = t.cell(row, x);
      if (c.chars[0] == UINT32_MAX) continue;
      ImVec2 p(origin.x + w*x, origin.y + h*y);
      ImVec2 q(p.x + w*c.width, p.y + h);
      ImU32 fg = color(c.fg), bg = color(c.bg);
      if (c.attrs.reverse) std::swap(fg, bg);
      if (row == tab.match && tab.searching) bg = IM_COL32(95, 72, 34, 255);
      if (tab.selected && vterm_pos_cmp(a, {row, x}) <= 0 && vterm_pos_cmp({row, x}, b) <= 0)
        bg = IM_COL32(76, 72, 129, 255);
      if (focus && t.cursor_visible && row == pos.row && x == pos.col) {
        if (t.cursor_shape == VTERM_PROP_CURSORSHAPE_BLOCK) std::swap(fg, bg);
        else if (t.cursor_shape == VTERM_PROP_CURSORSHAPE_UNDERLINE)
          list->AddRectFilled({p.x, q.y-2}, q, fg);
        else list->AddRectFilled(p, {p.x+2, q.y}, fg);
      }
      if (bg != IM_COL32(13, 14, 20, 255)) list->AddRectFilled(p, q, bg);
      if (c.attrs.conceal || (c.attrs.blink && blink)) continue;
      for (uint32_t cp : c.chars) {
        if (!cp || cp == ' ') break;
        if (cp > IM_UNICODE_CODEPOINT_MAX) cp = IM_UNICODE_CODEPOINT_INVALID;
        auto size = ImGui::GetFontSize();
        mono->RenderChar(list, size, p, fg, static_cast<ImWchar>(cp));
        if (c.attrs.bold) mono->RenderChar(list, size, {p.x+1,p.y}, fg, static_cast<ImWchar>(cp));
      }
      if (c.attrs.underline) list->AddLine({p.x,q.y-1},{q.x,q.y-1},fg);
      if (c.attrs.strike) list->AddLine({p.x,p.y+h/2},{q.x,p.y+h/2},fg);
    }
  }
}

void screen(Tab& tab) {
  auto& t = tab.term();
  float w = std::ceil(ImGui::CalcTextSize("M").x);
  float h = std::ceil(ImGui::GetTextLineHeight()) + 1;
  ImVec2 size = ImGui::GetContentRegionAvail();
  if (!tab.host) size.y -= ImGui::GetFrameHeightWithSpacing();
  if (size.x < 2*w || size.y < 2*h) return;
  int cols = std::clamp(int(size.x / w), 2, 500);
  int rows = std::clamp(int(size.y / h), 2, 240);
  if (cols != t.cols || rows != t.rows) {
    t.resize(cols, rows);
    if (tab.host) tab.pty.resize(cols, rows);
    tab.offset = std::clamp(tab.offset, 0, t.history());
    tab.selected = false;
  }
  ImVec2 origin = ImGui::GetCursorScreenPos();
  ImVec2 corner(origin.x + size.x, origin.y + size.y);
  ImGui::InvisibleButton("##grid", size, ImGuiButtonFlags_MouseButtonLeft |
                        ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonRight);
  pointer(tab, origin, w, h);
  bool focused = ImGui::IsWindowFocused() && !tab.searching;
  if (focused && ImGui::GetIO().KeyShift) {
    if (pressed(ImGuiKey_PageUp)) tab.offset = std::min(t.history(), tab.offset + rows);
    if (pressed(ImGuiKey_PageDown)) tab.offset = std::max(0, tab.offset - rows);
  }
  if (tab.host && tab.pty.running()) {
    t.focus(focused);
    if (focused) host_keys(tab);
    std::string bytes = t.take_output();
    if (!bytes.empty()) {
      tab.pty.write(bytes);
      tab.offset = 0;
      tab.selected = false;
    }
  }
  auto* list = ImGui::GetWindowDrawList();
  list->AddRectFilled(origin, corner, IM_COL32(13, 14, 20, 255));
  list->PushClipRect(origin, corner, true);
  draw_grid(tab, origin, w, h, focused && tab.pty.running());
  if (tab.offset) {
    float step = size.y / (rows + t.history());
    list->AddRectFilled({corner.x-4, origin.y + step*(t.history()-tab.offset)},
                        {corner.x, corner.y - step*tab.offset}, IM_COL32(222,150,191,180));
  }
  list->PopClipRect();
}

int recall(ImGuiInputTextCallbackData* data) {
  auto& tab = *static_cast<Tab*>(data->UserData);
  if (tab.previous == 0) tab.draft.assign(data->Buf, data->BufTextLen);
  int direction = data->EventKey == ImGuiKey_UpArrow ? 1 : -1;
  tab.previous = std::clamp(tab.previous + direction, 0, static_cast<int>(tab.history.size()));
  const auto& value = tab.previous ? tab.history[tab.history.size() - tab.previous] : tab.draft;
  data->DeleteChars(0, data->BufTextLen);
  data->InsertChars(0, value.c_str());
  return 0;
}

void prompt(UiContext& ctx, Tab& tab) {
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored({1,.38f,.65f,1}, "BluebookOS:%s$", ctx.kernel.session().cwd.c_str());
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1);
  if (!tab.searching && (tab.focus_input || ImGui::IsWindowAppearing())) {
    ImGui::SetKeyboardFocusHere();
    tab.focus_input = false;
  }
  if (!ImGui::InputText("##command", &tab.command, ImGuiInputTextFlags_EnterReturnsTrue |
                        ImGuiInputTextFlags_EscapeClearsAll | ImGuiInputTextFlags_CallbackHistory,
                        recall, &tab)) return;
  tab.focus_input = true;
  std::string line = std::exchange(tab.command, {});
  if (line.empty()) return;
  tab.previous = 0;
  if (tab.history.empty() || tab.history.back() != line) tab.history.push_back(line);
  if (tab.history.size() > 256) tab.history.pop_front();
  tab.reset_view();
  if (line == "attach") {
    tab.request_host();
    return;
  }
  tab.shell.line("\x1b[38;2;255;108;169mBluebookOS:" + ctx.kernel.session().cwd + "$ \x1b[0m" + line);
  ctx.submit([&ctx, line, size = TerminalSize{tab.shell.cols, tab.shell.rows}] {
    auto reply = run_terminal(line, ctx.vfs, ctx.kernel, ctx.persist, InputMode::Terminal, size);
    if (reply.clear) {
      ctx.term_clear = true;
      ctx.term_lines.clear();
    }
    for (auto& output : reply.output) ctx.term_out(std::move(output));
  });
}

void toolbar(Tab& tab, float& font_size) {
  const auto& style = ImGui::GetStyle();
  float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  bool first = true;
  auto button = [&](const char* label, const char* tip) {
    if (!first && ImGui::GetItemRectMax().x + style.ItemSpacing.x + 2*style.FramePadding.x +
                  ImGui::CalcTextSize(label).x < right) ImGui::SameLine();
    first = false;
    bool clicked = ImGui::Button(label);
    ImGui::SetItemTooltip("%s", tip);
    return clicked;
  };
  bool attached = tab.host != nullptr;
  bool running = tab.pty.running();
  const bool guest = lan_terminal();
  const char* host_label = guest ? "Host (Guest)" : "Host (Owner)";
  if (attached) host_label = running ? "Close Host" : "Host ended | Return";
  ImGui::PushStyleColor(ImGuiCol_Button, attached ? IM_COL32(183, 69, 29, 255) : IM_COL32(57, 57, 76, 255));
  if (button(host_label,
             attached ? "Close host session and return to BluebookOS (Ctrl+Shift+D)" :
             guest ? "Open a temporary, offline Linux guest terminal on this server" :
                     "Open an owner terminal with the host account's permissions")) {
    if (attached) tab.close();
    else tab.request_host();
  }
  ImGui::PopStyleColor();
  if (tab.host && control() && ImGui::GetIO().KeyShift && pressed(ImGuiKey_D) && ImGui::IsWindowFocused())
    tab.close();

  ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(46, 46, 62, 255));
  if (button("Copy", "Copy selection or visible screen (Ctrl+Shift+C)") || shortcut(ImGuiKey_C))
    tab.copy();
  if (button("Paste", "Paste clipboard (Ctrl+Shift+V)") || shortcut(ImGuiKey_V)) tab.paste();
  bool find = button("Find", "Search screen and scrollback (Ctrl+Shift+F)") || shortcut(ImGuiKey_F);
  if (find) {
    tab.searching = !tab.searching;
    tab.focus_input = true;
    tab.match = no_match;
  }
  if (button("Clear", "Clear this screen and scrollback")) {
    tab.term().feed("\x1b[3J\x1b[2J\x1b[H");
    if (tab.host) tab.pty.write("\x0c");
    tab.reset_view();
  }
  if (button("A-", "Decrease text size")) font_size = std::max(10.f, font_size - 1);
  if (button("A+", "Increase text size")) font_size = std::min(32.f, font_size + 1);
  if (button(expanded ? "Restore" : "Expand", "Toggle full workspace (F11)") ||
      (ImGui::IsWindowFocused() && pressed(ImGuiKey_F11))) {
    expanded = !expanded;
    tab.focus_input = true;
  }
  if (button("?", "Keyboard shortcuts and host access")) ImGui::OpenPopup("Terminal help");
  ImGui::PopStyleColor();

  if (ImGui::BeginPopup("Terminal help")) {
    ImGui::TextUnformatted("BluebookOS commands");
    ImGui::Separator();
    ImGui::TextUnformatted("help        List commands\nask TEXT    Send a chat message\nUp / Down   Recall commands\nattach      Open a host session");
    ImGui::Spacing();
    ImGui::TextUnformatted("Host access");
    ImGui::Separator();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 390);
    if (guest) {
      ImGui::TextUnformatted("Guest opens an offline Linux shell without owner credentials. "
                             "Disconnecting deletes guest files. For owner tools, open localhost "
                             "with the private owner file, directly or over an SSH tunnel.");
    } else {
      ImGui::TextUnformatted("Owner opens a real terminal with the host account's tools and permissions.");
#ifdef BLUEBOOKOS_WASM
      ImGui::TextUnformatted("Use the current private owner file to open BluebookOS on localhost.");
#endif
    }
    ImGui::TextUnformatted("In the shell, use command -v git codex opencode to check which tools are installed.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImGui::TextUnformatted("Terminal shortcuts");
    ImGui::Separator();
    ImGui::TextUnformatted("Drag           Select text\nShift + drag   Select with app mouse mode\nShift + PgUp / PgDn   Scroll by a page\nCtrl + Shift + C / V  Copy / paste\nCtrl + Shift + F      Find\nCtrl + Shift + D      Close host session\nF11                   Expand or restore");
    if (ImGui::Button("Reset text size")) font_size = 16;
    ImGui::EndPopup();
  }
  if (tab.searching) {
    if (find) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(std::max(70.f, ImGui::GetContentRegionAvail().x - 170));
    if (ImGui::InputTextWithHint("##find", "Find text", &tab.query,
                                 ImGuiInputTextFlags_EnterReturnsTrue)) tab.find(-1);
    ImGui::SameLine();
    if (ImGui::Button("Prev")) tab.find(-1);
    ImGui::SameLine();
    if (ImGui::Button("Next")) tab.find(1);
    ImGui::SameLine();
    if (ImGui::Button("Done") || (ImGui::IsWindowFocused() && pressed(ImGuiKey_Escape))) {
      tab.searching = false;
      tab.focus_input = true;
    }
    if (!tab.query.empty() && tab.match == no_match && !ImGui::IsAnyItemActive()) {
      ImGui::SameLine();
      ImGui::TextDisabled("No match");
    }
  }
}

void host_confirmation(Tab& tab) {
  if (!ImGui::BeginPopupModal("Enable host access?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    return;
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 330);
  ImGui::TextUnformatted("This opens an owner terminal. Commands run with the host account's permissions and can change real files. BluebookOS plugins stay isolated.");
  ImGui::PopTextWrapPos();
  ImGui::Spacing();
  if (ImGui::Button("Cancel") || pressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
  ImGui::SetItemDefaultFocus();
  ImGui::SameLine();
  if (ImGui::Button("Enable host access")) {
    tab.open();
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}
}  // namespace

void UiContext::term_out(std::string text) {
  term_lines.push_back(std::move(text));
}

void init_terminal() {
  ImFontConfig config;
  config.FontDataOwnedByAtlas = false;
  config.PixelSnapH = true;
  auto* atlas = ImGui::GetIO().Fonts;
  mono = atlas->AddFontFromMemoryTTF(terminal_font, sizeof(terminal_font), 16, &config);
}

bool terminal_expanded() { return expanded; }

void render_terminal(UiContext& ctx) {
  static std::vector<std::unique_ptr<Tab>> tabs;
  static size_t active = 0;
  static float font_size = 16;
  if (tabs.empty()) tabs.push_back(std::make_unique<Tab>());
  for (auto& tab : tabs) tab->poll();
  if (std::exchange(ctx.term_clear, false)) tabs[active]->shell.feed("\x1b[3J\x1b[2J\x1b[H");
  for (const auto& line : ctx.term_lines) tabs[active]->shell.line(line);
  ctx.term_lines.clear();

  ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
  if (expanded) {
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    flags |= ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
  }
  if (!ImGui::Begin(expanded ? "Terminal##expanded" : "Terminal", nullptr, flags)) {
    ImGui::End();
    return;
  }
  if (ImGui::BeginTabBar("##terminals", ImGuiTabBarFlags_AutoSelectNewTabs)) {
    if (ImGui::TabItemButton("+", ImGuiTabItemFlags_Trailing))
      tabs.push_back(std::make_unique<Tab>());
    ImGui::SetItemTooltip("New terminal");
    for (size_t i = 0; i < tabs.size(); ++i) {
      bool open = true;
      std::string label = (tabs[i]->host ? (lan_terminal() ? "Guest " : "Owner ") : "BluebookOS ") + std::to_string(i + 1)
                        + "###terminal_" + std::to_string(i);
      if (ImGui::BeginTabItem(label.c_str(), tabs.size() > 1 && !tabs[i]->host ? &open : nullptr)) {
        active = i;
        ImGui::EndTabItem();
      }
      if (!open) {
        tabs.erase(tabs.begin() + i);
        if (i <= active && active) --active;
        break;
      }
    }
    ImGui::EndTabBar();
  }
  auto& tab = *tabs[active];
  ImGui::PushID(&tab);
  toolbar(tab, font_size);
  ImGui::PushFont(mono, font_size);
  screen(tab);
  if (!tab.host) prompt(ctx, tab);
  ImGui::PopFont();
  host_confirmation(tab);
  ImGui::PopID();
  ImGui::End();
}
