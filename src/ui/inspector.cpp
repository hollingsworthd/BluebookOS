#include "ui/inspector.hpp"
#include "core/hash.hpp"
#include "vcs/index.hpp"

#include <imgui.h>

namespace {
// A commit can move HEAD without changing the VFS epoch. Refresh from the
// reference store after SQLite writes, without issuing a kernel tool call.
const std::string& head_hash(Persist& persist) {
  static sqlite3* last_db = nullptr;
  static sqlite3_int64 last_changes = -1;
  static std::string head;
  auto* db = persist.db().handle();
  const auto changes = sqlite3_total_changes64(db);
  if (last_db != db || last_changes != changes) {
    Hash hash{};
    const auto status = Refs(persist.db()).get("HEAD", hash);
    head = is_ok(status) ? hex_encode(hash) : "";
    last_db = db;
    last_changes = changes;
  }
  return head;
}
}  // namespace

void render_inspector(UiContext& ctx) {
  if (!ImGui::Begin("Inspector")) { ImGui::End(); return; }
  const auto& head = head_hash(ctx.persist);
  if (ImGui::BeginTable("##kernel", 3, ImGuiTableFlags_SizingStretchSame)) {
    ImGui::TableNextColumn();
    ImGui::TextDisabled("HEAD");
    ImGui::TextColored(ImVec4(1.f, .65f, .83f, 1.f), "%.8s", head.empty() ? "No HEAD" : head.c_str());
    if (!head.empty()) ImGui::SetItemTooltip("%s", head.c_str());
    ImGui::TableNextColumn();
    ImGui::TextDisabled("VFS epoch");
    ImGui::Text("%llu", (unsigned long long)ctx.vfs.epoch());
    ImGui::TableNextColumn();
    ImGui::TextDisabled("Boot count");
    ImGui::Text("%llu", (unsigned long long)ctx.persist.boot_count());
    ImGui::EndTable();
  }
  ImGui::Separator();
  ImGui::Text("Tool activity");
  const auto& events = ctx.tools.events();
  if (ImGui::BeginChild("##events", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()))) {
    if (events.empty()) ImGui::TextDisabled("No tool calls yet");
    for (const auto& event : events) ImGui::TextWrapped("%s", event.c_str());
  }
  ImGui::EndChild();
  if (ImGui::Button("Clear session")) {
    ctx.submit([&ctx] {
      ctx.kernel.session().history.clear();
      ctx.kernel.save_session();
      ctx.term_lines.clear();
      ctx.term_clear = true;
    });
  }
  ImGui::End();
}
