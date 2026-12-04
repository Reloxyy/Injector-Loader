#pragma once

#include <imgui.h>

namespace rlx::ui {

// Shell palette. Deliberately free of payload colours: this is chrome.
inline constexpr ImU32 kWindowBg    = IM_COL32(16, 17, 20, 255);
inline constexpr ImU32 kPanel       = IM_COL32(35, 35, 38, 255);
inline constexpr ImU32 kPanelDeep   = IM_COL32(25, 26, 29, 255);
inline constexpr ImU32 kField       = IM_COL32(21, 22, 25, 255);
inline constexpr ImU32 kBorder      = IM_COL32(58, 59, 64, 255);
inline constexpr ImU32 kBorderSoft  = IM_COL32(46, 47, 52, 255);
inline constexpr ImU32 kText        = IM_COL32(232, 233, 236, 255);
inline constexpr ImU32 kTextDim     = IM_COL32(138, 140, 148, 255);
inline constexpr ImU32 kTextFaint   = IM_COL32(96, 98, 106, 255);
inline constexpr ImU32 kLabel       = IM_COL32(190, 166, 96, 255);
inline constexpr ImU32 kOk          = IM_COL32(96, 196, 110, 255);
inline constexpr ImU32 kWarn        = IM_COL32(216, 182, 74, 255);
inline constexpr ImU32 kErr         = IM_COL32(226, 102, 90, 255);
inline constexpr ImU32 kAccent      = IM_COL32(124, 92, 255, 255);
inline constexpr ImU32 kAccentHover = IM_COL32(146, 118, 255, 255);
inline constexpr ImU32 kAccentDown  = IM_COL32(104, 74, 230, 255);

struct Fonts {
    ImFont* regular = nullptr;
    ImFont* title   = nullptr;
    ImFont* small   = nullptr;
    ImFont* mono    = nullptr;
};

struct ThemeColors {
    ImVec4 text    = ImVec4(0.910f, 0.914f, 0.925f, 1.0f);
    ImVec4 accent1 = ImVec4(0.486f, 0.361f, 1.000f, 1.0f);
    ImVec4 accent2 = ImVec4(0.329f, 0.251f, 0.729f, 1.0f);
};

ThemeColors& GetThemeColors();
void         ResetThemeColors();

const Fonts& GetFonts();

// Monitor scale captured at start-up. Layout constants multiply by it so a 150%
// display does not render a 100% panel inside a 150% window.
float GetDpiScale();

void LoadFonts(float dpiScale);
void ApplyTheme(float dpiScale);

ImVec4 Color(ImU32 colour);

// Panel chrome: a rounded card with a gradient hairline along its top edge.
// BeginCard opens a child window at `pos` (window-local) with `size`.
void BeginCard(const char* id, ImVec2 pos, ImVec2 size);
void EndCard();
void DrawGradientStrip(ImDrawList* list, ImVec2 min, ImVec2 max);

void SectionLabel(const char* text);
void DimLabel(const char* text);

// Flat gradient button: `id` is the ImGui identifier, `label` the visible text.
// A disabled button still occupies its slot, draws muted, and never returns true.
bool GradientButton(const char* id, const char* label, ImVec2 size, bool accent, bool enabled = true);

// Rounded gradient tile with a single letter centred in it. Used as the card
// thumbnail so the loader ships no artwork of its own.
void ProfileTile(ImDrawList* list, ImVec2 pos, float size, const char* monogram, int paletteIndex);

} // namespace rlx::ui
