#include "ui/theme.hpp"

namespace {
ImVec4 rgb(unsigned hex, float alpha = 1.f) {
  return {((hex >> 16) & 255) / 255.f, ((hex >> 8) & 255) / 255.f, (hex & 255) / 255.f, alpha};
}
}  // namespace

void apply_theme() {
  auto& s = ImGui::GetStyle();
  s.WindowPadding = {12, 10};
  s.FramePadding = {8, 5};
  s.ItemSpacing = {7, 6};
  s.CellPadding = {6, 4};
  s.IndentSpacing = 14;
  s.WindowRounding = s.PopupRounding = 6;
  s.FrameRounding = s.ScrollbarRounding = s.GrabRounding = s.TabRounding = 4;
  s.ScrollbarSize = 11;
  s.TabBarBorderSize = 1;
  s.TabBarOverlineSize = 2;

  const auto pink = rgb(0xff469f);
  const auto edge = rgb(0x383643);
  const auto panel = rgb(0x191921);
  const auto active = rgb(0x443048);
  auto* c = s.Colors;
  c[ImGuiCol_Text] = rgb(0xeeeef5);
  c[ImGuiCol_TextDisabled] = rgb(0xaaa9bc);
  c[ImGuiCol_WindowBg] = rgb(0x111118);
  c[ImGuiCol_PopupBg] = panel;
  c[ImGuiCol_Border] = edge;
  c[ImGuiCol_BorderShadow] = rgb(0, 0);
  c[ImGuiCol_FrameBg] = rgb(0x23232f);
  c[ImGuiCol_FrameBgHovered] = rgb(0x2c2b39);
  c[ImGuiCol_FrameBgActive] = rgb(0x342938);
  c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgCollapsed] = panel;
  c[ImGuiCol_TitleBgActive] = rgb(0x201e2a);
  c[ImGuiCol_MenuBarBg] = panel;
  c[ImGuiCol_ScrollbarBg] = rgb(0x15151d);
  c[ImGuiCol_ScrollbarGrab] = rgb(0x434251);
  c[ImGuiCol_ScrollbarGrabHovered] = rgb(0x5e5b70);
  c[ImGuiCol_ScrollbarGrabActive] = rgb(0x82798f);
  c[ImGuiCol_CheckMark] = c[ImGuiCol_SliderGrab] = pink;
  c[ImGuiCol_SliderGrabActive] = rgb(0xff8bc4);
  c[ImGuiCol_Button] = rgb(0x2b2a37);
  c[ImGuiCol_ButtonHovered] = active;
  c[ImGuiCol_ButtonActive] = rgb(0x733354);
  c[ImGuiCol_Header] = rgb(0x39263a);
  c[ImGuiCol_HeaderHovered] = rgb(0x383342);
  c[ImGuiCol_HeaderActive] = active;
  c[ImGuiCol_TableHeaderBg] = panel;
  c[ImGuiCol_TableBorderStrong] = c[ImGuiCol_Separator] = edge;
  c[ImGuiCol_TableBorderLight] = rgb(0x2b2a34);
  c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = pink;
  c[ImGuiCol_ResizeGrip] = edge;
  c[ImGuiCol_ResizeGripHovered] = c[ImGuiCol_ResizeGripActive] = pink;
  c[ImGuiCol_Tab] = c[ImGuiCol_TabDimmed] = panel;
  c[ImGuiCol_TabHovered] = active;
  c[ImGuiCol_TabSelected] = rgb(0x543049);
  c[ImGuiCol_TabDimmedSelected] = rgb(0x2a2934);
  c[ImGuiCol_TabSelectedOverline] = pink;
  c[ImGuiCol_TabDimmedSelectedOverline] = rgb(0x6c556e);
  c[ImGuiCol_TextSelectedBg] = rgb(0xff469f, 0.28f);
  c[ImGuiCol_DockingPreview] = rgb(0xff469f, 0.35f);
  c[ImGuiCol_NavCursor] = pink;
}
