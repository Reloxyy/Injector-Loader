#include "ui/theme.h"

#include <windows.h>

namespace rlx::ui {
namespace {

Fonts        g_fonts;
float        g_dpiScale = 1.0f;
ThemeColors  g_themeColors;

ImFont* AddFirstExisting(ImGuiIO& io, const wchar_t* const* candidates, int count, float pixelSize) {
    char utf8[MAX_PATH]{};
    for (int i = 0; i < count; ++i) {
        if (GetFileAttributesW(candidates[i]) == INVALID_FILE_ATTRIBUTES) continue;
        if (WideCharToMultiByte(CP_UTF8, 0, candidates[i], -1, utf8, static_cast<int>(sizeof(utf8)), nullptr,
                                nullptr) <= 0) {
            continue;
        }
        if (ImFont* font = io.Fonts->AddFontFromFileTTF(utf8, pixelSize)) return font;
    }
    return nullptr;
}

ImU32 Lerp(ImU32 from, ImU32 to, float t) {
    const ImVec4 a = ImGui::ColorConvertU32ToFloat4(from);
    const ImVec4 b = ImGui::ColorConvertU32ToFloat4(to);
    return ImGui::ColorConvertFloat4ToU32(
        ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t));
}

// Two blue -> violet -> green ramps, one for the card hairline, one for tiles.
struct Ramp {
    ImU32 first;
    ImU32 second;
    ImU32 third;
};

constexpr Ramp kStripRamp = {IM_COL32(56, 132, 255, 255), IM_COL32(138, 92, 246, 255), IM_COL32(74, 222, 128, 255)};

constexpr Ramp kTileRamps[] = {
    {IM_COL32(64, 92, 200, 255), IM_COL32(40, 52, 120, 255), IM_COL32(28, 34, 68, 255)},
    {IM_COL32(168, 96, 64, 255), IM_COL32(104, 56, 40, 255), IM_COL32(56, 32, 26, 255)},
    {IM_COL32(72, 148, 104, 255), IM_COL32(40, 88, 64, 255), IM_COL32(24, 48, 36, 255)},
    {IM_COL32(148, 84, 176, 255), IM_COL32(88, 52, 108, 255), IM_COL32(46, 30, 56, 255)},
    {IM_COL32(84, 122, 168, 255), IM_COL32(48, 72, 104, 255), IM_COL32(28, 40, 60, 255)},
    {IM_COL32(176, 128, 72, 255), IM_COL32(104, 78, 44, 255), IM_COL32(56, 42, 26, 255)},
};

} // namespace

ThemeColors& GetThemeColors() {
    return g_themeColors;
}

void ResetThemeColors() {
    g_themeColors = ThemeColors{};
}

const Fonts& GetFonts() {
    return g_fonts;
}

float GetDpiScale() {
    return g_dpiScale;
}

ImVec4 Color(ImU32 colour) {
    return ImGui::ColorConvertU32ToFloat4(colour);
}

void LoadFonts(float dpiScale) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    g_dpiScale = dpiScale < 1.0f ? 1.0f : dpiScale;

    static const wchar_t* const regularCandidates[] = {L"C:\\Windows\\Fonts\\segoeui.ttf",
                                                       L"C:\\Windows\\Fonts\\tahoma.ttf"};
    static const wchar_t* const titleCandidates[]   = {L"C:\\Windows\\Fonts\\segoeuib.ttf",
                                                       L"C:\\Windows\\Fonts\\segoeui.ttf",
                                                       L"C:\\Windows\\Fonts\\tahoma.ttf"};
    static const wchar_t* const smallCandidates[]   = {L"C:\\Windows\\Fonts\\segoeui.ttf",
                                                       L"C:\\Windows\\Fonts\\tahoma.ttf"};
    static const wchar_t* const monoCandidates[]    = {L"C:\\Windows\\Fonts\\consola.ttf",
                                                       L"C:\\Windows\\Fonts\\cour.ttf"};

    g_fonts.regular = AddFirstExisting(io, regularCandidates, 2, 15.0f * dpiScale);
    g_fonts.title   = AddFirstExisting(io, titleCandidates, 3, 19.0f * dpiScale);
    g_fonts.small   = AddFirstExisting(io, smallCandidates, 2, 12.0f * dpiScale);
    g_fonts.mono    = AddFirstExisting(io, monoCandidates, 2, 13.0f * dpiScale);

    if (!g_fonts.regular) g_fonts.regular = io.Fonts->AddFontDefault();
    if (!g_fonts.title) g_fonts.title = g_fonts.regular;
    if (!g_fonts.small) g_fonts.small = g_fonts.regular;
    if (!g_fonts.mono) g_fonts.mono = g_fonts.regular;
}

void ApplyTheme(float dpiScale) {
    ImGuiStyle& style = ImGui::GetStyle();
    style             = ImGuiStyle();

    ImVec4* colors = style.Colors;

    colors[ImGuiCol_Text]                 = Color(kText);
    colors[ImGuiCol_TextDisabled]         = Color(kTextDim);
    colors[ImGuiCol_WindowBg]             = Color(kWindowBg);
    colors[ImGuiCol_ChildBg]              = Color(kPanel);
    colors[ImGuiCol_PopupBg]              = ImVec4(0.105f, 0.105f, 0.117f, 0.990f);
    colors[ImGuiCol_Border]               = Color(kBorder);
    colors[ImGuiCol_BorderShadow]         = ImVec4(0.000f, 0.000f, 0.000f, 0.000f);
    colors[ImGuiCol_FrameBg]              = Color(kField);
    colors[ImGuiCol_FrameBgHovered]       = ImVec4(0.113f, 0.114f, 0.125f, 1.000f);
    colors[ImGuiCol_FrameBgActive]        = ImVec4(0.133f, 0.134f, 0.145f, 1.000f);
    colors[ImGuiCol_TitleBg]              = Color(kPanelDeep);
    colors[ImGuiCol_TitleBgActive]        = Color(kPanelDeep);
    colors[ImGuiCol_MenuBarBg]            = Color(kPanelDeep);
    colors[ImGuiCol_ScrollbarBg]          = ImVec4(0.000f, 0.000f, 0.000f, 0.000f);
    colors[ImGuiCol_ScrollbarGrab]        = ImVec4(0.235f, 0.239f, 0.255f, 1.000f);
    colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.290f, 0.294f, 0.310f, 1.000f);
    colors[ImGuiCol_ScrollbarGrabActive]  = Color(kAccent);
    colors[ImGuiCol_CheckMark]            = Color(kAccent);
    colors[ImGuiCol_SliderGrab]           = Color(kAccent);
    colors[ImGuiCol_SliderGrabActive]     = Color(kAccentHover);
    colors[ImGuiCol_Button]               = ImVec4(0.180f, 0.184f, 0.196f, 1.000f);
    colors[ImGuiCol_ButtonHovered]        = ImVec4(0.235f, 0.239f, 0.255f, 1.000f);
    colors[ImGuiCol_ButtonActive]         = ImVec4(0.290f, 0.294f, 0.310f, 1.000f);
    colors[ImGuiCol_Header]               = ImVec4(0.196f, 0.180f, 0.290f, 0.850f);
    colors[ImGuiCol_HeaderHovered]        = ImVec4(0.239f, 0.220f, 0.361f, 0.900f);
    colors[ImGuiCol_HeaderActive]         = ImVec4(0.290f, 0.263f, 0.447f, 1.000f);
    colors[ImGuiCol_Separator]            = Color(kBorderSoft);
    colors[ImGuiCol_SeparatorHovered]     = Color(kAccent);
    colors[ImGuiCol_SeparatorActive]      = Color(kAccentHover);
    colors[ImGuiCol_ResizeGrip]           = ImVec4(0.145f, 0.157f, 0.192f, 0.000f);
    colors[ImGuiCol_ResizeGripHovered]    = Color(kAccent);
    colors[ImGuiCol_ResizeGripActive]     = Color(kAccentHover);
    colors[ImGuiCol_TextSelectedBg]       = ImVec4(0.486f, 0.361f, 1.000f, 0.350f);
    colors[ImGuiCol_ModalWindowDimBg]     = ImVec4(0.000f, 0.000f, 0.000f, 0.600f);

    style.WindowRounding    = 0.0f;
    style.ChildRounding     = 8.0f;
    style.FrameRounding     = 5.0f;
    style.PopupRounding     = 8.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding      = 5.0f;
    style.WindowBorderSize  = 0.0f;
    style.ChildBorderSize   = 1.0f;
    style.FrameBorderSize   = 1.0f;
    style.WindowPadding     = ImVec2(0.0f, 0.0f);
    style.FramePadding      = ImVec2(9.0f, 5.0f);
    style.ItemSpacing       = ImVec2(8.0f, 7.0f);
    style.ItemInnerSpacing  = ImVec2(6.0f, 5.0f);
    style.ScrollbarSize     = 11.0f;
    style.GrabMinSize       = 10.0f;
    style.IndentSpacing     = 16.0f;

    style.ScaleAllSizes(dpiScale);
}

void DrawGradientStrip(ImDrawList* list, ImVec2 min, ImVec2 max) {
    const float third = (max.x - min.x) / 3.0f;
    const ImVec2 a0(min.x, min.y);
    const ImVec2 a1(min.x + third, max.y);
    const ImVec2 b0(min.x + third, min.y);
    const ImVec2 b1(min.x + third * 2.0f, max.y);
    const ImVec2 c0(min.x + third * 2.0f, min.y);
    const ImVec2 c1(max.x, max.y);
    const ImU32  mid = Lerp(kStripRamp.second, kStripRamp.third, 0.5f);

    list->AddRectFilledMultiColor(a0, a1, kStripRamp.first, kStripRamp.second, kStripRamp.second, kStripRamp.first);
    list->AddRectFilledMultiColor(b0, b1, kStripRamp.second, mid, mid, kStripRamp.second);
    list->AddRectFilledMultiColor(c0, c1, mid, kStripRamp.third, kStripRamp.third, mid);
}

void BeginCard(const char* id, ImVec2 pos, ImVec2 size) {
    const float scale = g_dpiScale;

    ImGui::SetCursorPos(pos);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 9.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * scale, 14.0f * scale));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(kPanel));
    ImGui::PushStyleColor(ImGuiCol_Border, Color(kBorder));
    ImGui::BeginChild(id, size, ImGuiChildFlags_Border);

    ImDrawList*  list   = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const float  inset  = 1.0f;
    const float  height = 2.0f * scale;

    list->PushClipRect(origin, origin + size, true);
    DrawGradientStrip(list, origin + ImVec2(inset, inset), origin + ImVec2(size.x - inset, inset + height));
    list->PopClipRect();
}

void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void SectionLabel(const char* text) {
    ImGui::PushFont(GetFonts().small);
    ImGui::PushStyleColor(ImGuiCol_Text, Color(kLabel));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

void DimLabel(const char* text) {
    ImGui::PushFont(GetFonts().small);
    ImGui::PushStyleColor(ImGuiCol_Text, Color(kTextFaint));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

bool GradientButton(const char* id, const char* label, ImVec2 size, bool accent, bool enabled) {
    const float scale    = g_dpiScale;
    const float rounding = 6.0f * scale;

    const ImU32 accent1 = ImGui::ColorConvertFloat4ToU32(g_themeColors.accent1);
    const ImU32 accent2 = ImGui::ColorConvertFloat4ToU32(g_themeColors.accent2);

    ImU32 top    = accent ? accent1 : IM_COL32(64, 65, 72, 255);
    ImU32 bottom = accent ? accent2 : IM_COL32(44, 45, 51, 255);
    ImU32 border = accent ? IM_COL32(150, 124, 255, 255) : IM_COL32(78, 80, 88, 255);
    ImU32 text   = ImGui::ColorConvertFloat4ToU32(g_themeColors.text);

    if (!enabled) {
        top    = IM_COL32(46, 47, 53, 255);
        bottom = IM_COL32(38, 39, 44, 255);
        border = IM_COL32(56, 57, 63, 255);
        text   = IM_COL32(110, 112, 120, 255);
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 resolved(size.x <= 0.0f ? avail.x : size.x, size.y <= 0.0f ? ImGui::GetFrameHeight() : size.y);

    const bool pressed = ImGui::InvisibleButton(id, resolved) && enabled;
    const ImVec2 pos   = ImGui::GetItemRectMin();
    const ImVec2 max   = ImGui::GetItemRectMax();

    const bool hovered = enabled && ImGui::IsItemHovered();
    const bool active  = enabled && ImGui::IsItemActive();

    if (active) {
        top    = accent ? IM_COL32(104, 80, 208, 255) : IM_COL32(50, 51, 58, 255);
        bottom = accent ? IM_COL32(72, 54, 166, 255) : IM_COL32(36, 37, 42, 255);
    } else if (hovered) {
        top    = accent ? IM_COL32(138, 112, 250, 255) : IM_COL32(78, 79, 88, 255);
        bottom = accent ? IM_COL32(96, 74, 202, 255) : IM_COL32(54, 55, 62, 255);
    }

    ImDrawList* list = ImGui::GetWindowDrawList();

    list->AddRectFilled(pos, max, bottom, rounding);
    list->AddRectFilled(pos, ImVec2(max.x, pos.y + (max.y - pos.y) * 0.52f), top, rounding, ImDrawFlags_RoundCornersTop);
    list->AddRect(pos, max, border, rounding, 0, 1.0f);

    ImFont*      font   = GetFonts().regular;
    const ImVec2 extent = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, label);
    const ImVec2 textPos(pos.x + (max.x - pos.x - extent.x) * 0.5f, pos.y + (max.y - pos.y - extent.y) * 0.5f);
    list->AddText(font, font->FontSize, textPos, text, label);

    return pressed;
}

void ProfileTile(ImDrawList* list, ImVec2 pos, float size, const char* monogram, int paletteIndex) {
    const Ramp&  ramp = kTileRamps[(paletteIndex < 0 ? 0 : paletteIndex) % 6];
    const ImVec2 max(pos.x + size, pos.y + size);
    const float  rounding = 7.0f * g_dpiScale;

    list->AddRectFilled(pos, max, ramp.third, rounding);
    list->AddRectFilled(pos, ImVec2(max.x, pos.y + size * 0.55f), ramp.first, rounding, ImDrawFlags_RoundCornersTop);
    list->AddRect(pos, max, IM_COL32(255, 255, 255, 28), rounding, 0, 1.0f);

    ImFont*      font   = GetFonts().title;
    const ImVec2 extent = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, monogram);
    list->AddText(font, font->FontSize, ImVec2(pos.x + (size - extent.x) * 0.5f, pos.y + (size - extent.y) * 0.5f),
                  IM_COL32(255, 255, 255, 235), monogram);
}

} // namespace rlx::ui
