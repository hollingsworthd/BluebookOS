#include "ui/files.hpp"
#include "fs/vfs.hpp"
#include "util/path.hpp"

#include <algorithm>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

void render_files(UiContext& ctx) {
  if (!ImGui::Begin("Files")) { ImGui::End(); return; }
  if (ctx.listing_epoch != ctx.vfs.epoch()) {
    ctx.listings.clear();
    ctx.listing_epoch = ctx.vfs.epoch();
  }
  auto listing = [&](const std::string& path) -> const Result<std::vector<DirEnt>>& {
    auto [it, inserted] = ctx.listings.try_emplace(path);
    if (inserted) it->second = ctx.vfs.list(path);
    return it->second;
  };
  const auto& cwd = ctx.kernel.session().cwd;
  if (ctx.files_dir.empty()) ctx.files_dir = cwd;
  ImGui::BeginDisabled(ctx.files_dir == "/");
  if (ImGui::Button("Up")) ctx.files_dir = parent_path(ctx.files_dir);
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(ctx.files_dir == cwd);
  if (ImGui::Button("Terminal folder")) ctx.files_dir = cwd;
  ImGui::EndDisabled();
  ImGui::SetItemTooltip("Open %s", cwd.c_str());
  ImGui::TextWrapped("%s", ctx.files_dir.c_str());
  ImGui::Separator();

  auto child = [](const std::string& dir, const std::string& name) {
    return dir == "/" ? dir + name : dir + "/" + name;
  };
  const float height = ctx.file_edit_path.empty()
      ? std::max(ImGui::GetContentRegionAvail().y - 2 * ImGui::GetFrameHeight(), 60.f)
      : 5 * ImGui::GetTextLineHeightWithSpacing();
  if (ImGui::BeginTable("##browser", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupColumn("Folders", ImGuiTableColumnFlags_WidthStretch, .42f);
    ImGui::TableSetupColumn("Contents", ImGuiTableColumnFlags_WidthStretch, .58f);
    ImGui::TableHeadersRow();
    ImGui::TableNextColumn();
    auto directory = [&](auto& self, const std::string& path, const char* label) -> void {
      auto flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
      if (ctx.files_dir == path) flags |= ImGuiTreeNodeFlags_Selected;
      if (path == "/" || path == "/home") flags |= ImGuiTreeNodeFlags_DefaultOpen;
      bool open = ImGui::TreeNodeEx(path.c_str(), flags, "%s", label);
      if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) ctx.files_dir = path;
      if (!open) return;
      const auto& entries = listing(path);
      for (const auto& item : entries.value)
        if (item.kind == NodeKind::Dir) self(self, child(path, item.name), item.name.c_str());
      ImGui::TreePop();
    };
    if (ImGui::BeginChild("##folders", ImVec2(0, height))) directory(directory, "/", "/");
    ImGui::EndChild();
    ImGui::TableNextColumn();
    ImGui::BeginChild("##contents", ImVec2(0, height));
    // Keep the listing stable until the next frame if a folder is opened.
    const auto dir = ctx.files_dir;
    const auto& entries = listing(dir);
    if (!is_ok(entries.err)) ImGui::TextWrapped("%s", entries.msg.c_str());
    else if (entries.value.empty()) ImGui::TextDisabled("Empty folder");
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(entries.value.size()));
    while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
      const auto& item = entries.value[i];
      const bool folder = item.kind == NodeKind::Dir;
      auto path = child(dir, item.name);
      auto label = item.name + (folder ? "/" : "");
      ImGui::PushID(i);
      if (folder) ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(249, 160, 205, 255));
      bool selected = ImGui::Selectable(label.c_str(), !folder && ctx.file_edit_path == path);
      if (folder) ImGui::PopStyleColor();
      if (folder) ImGui::SetItemTooltip("%s", path.c_str());
      else ImGui::SetItemTooltip("%s\n%lld bytes", path.c_str(), (long long)item.size);
      if (selected) {
        if (folder) ctx.files_dir = path;
        else {
          auto rd = ctx.vfs.read_text(path);
          if (is_ok(rd.err) && rd.value.find('\0') == std::string::npos) {
            ctx.file_edit_path = path;
            ctx.file_edit_text = std::move(rd.value);
            ctx.file_dirty = false;
          } else ctx.term_out("Cannot open " + path + " as text.");
        }
      }
      ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::EndTable();
  }
  // editor for selected text file
  if (!ctx.file_edit_path.empty()) {
    ImGui::Separator();
    ImGui::Text("%s%s", ctx.file_dirty ? "* " : "", ctx.file_edit_path.c_str());
    if (ImGui::InputTextMultiline("##edit", &ctx.file_edit_text,
                                  ImVec2(-1, 180), ImGuiInputTextFlags_AutoSelectAll)) {
      ctx.file_dirty = true;
    }
    if ((ImGui::Button("Save (Ctrl+S)") || ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S))
        && ctx.file_dirty) {
      ctx.submit([&ctx] {
        auto w = ctx.vfs.write(ctx.file_edit_path,
                               ByteVec(ctx.file_edit_text.begin(), ctx.file_edit_text.end()),
                               Create::May, false);
        if (is_ok(w.err) && is_ok(ctx.persist.flush(ctx.vfs))) {
          ctx.file_dirty = false;
        } else {
          ctx.term_out("Could not save " + ctx.file_edit_path);
        }
      });
    }
    ImGui::SameLine();
    if (ImGui::Button("Close")) ctx.file_edit_path.clear();
  }
  ImGui::End();
}
