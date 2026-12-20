#include "ui/chat.hpp"
#include "kernel/kernel.hpp"

#include <imgui.h>

void render_chat(UiContext& ctx) {
  if (!ImGui::Begin("Chat")) { ImGui::End(); return; }
  ImGui::Text("Aria / kernel dialog"); ImGui::Separator();

  ImGui::BeginChild("chat_scrollback", ImVec2(0, -60), true);
  auto& hist = ctx.kernel.session().history;
  for (auto& m : hist) {
    if (m.role == Message::User) {
      ImGui::TextColored(ImVec4(0.7, 0.9, 1.0, 1), "User: ");
      ImGui::SameLine();
      ImGui::TextWrapped("%s", m.content.c_str());
    } else if (m.role == Message::Assistant && !m.tool_calls.empty()) {
      // skip pure tool-call assistant messages in chat (shown in inspector)
      continue;
    } else if (m.role == Message::Assistant) {
      ImGui::TextColored(ImVec4(1.0, 0.18, 0.58, 1), "Aria: ");
      ImGui::SameLine();
      ImGui::TextWrapped("%s", m.content.c_str());
    }
  }
  if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f) ImGui::SetScrollHereY(1.0f);
  ImGui::EndChild();

  static bool too_long = false;
  if (too_long) ImGui::TextWrapped("%s", Kernel::context_error);
  static char buf[512] = {};
  if (ImGui::InputText("##chat_input", buf, sizeof(buf),
                       ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_EscapeClearsAll,
                       nullptr, nullptr)) {
    std::string line = buf;
    buf[0] = '\0';
    if (!line.empty()) {
      ctx.submit([&ctx, line] {
        too_long = ctx.kernel.handle_user_input(line) == Err::ContextExceeded;
      });
    }
  }
  ImGui::End();
}
