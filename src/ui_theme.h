#pragma once
// Settings tab themes. ReShade draws the window; a theme only recolours ReLimiter's own tab while it draws,
// and gives every colour and size back afterwards, so ReShade and other add-ons keep their look.
//
// 0 = ReShade (no change, the default). 1 and up = the Ultra+ look in one of several colour pairs: a still
// dark backdrop tinted by the pair, see-through grey rows, one accent, a two-colour banner. Nothing in it moves.
// The picker is a row of small squares at the top of the tab, one per theme.
#include "config.h"
#include "imgui_config.h"
#include <imgui.h>
#include <cstdio>

namespace ui_theme {

constexpr int kReShade = kUiThemeReShade;

// An Ultra+ colour pair: `a` is the accent (anything clicked or on, the banner's left end), `b` the banner's
// right end. The backdrop is tinted from both.
struct Palette {
    const char* name;
    ImVec4 a;
    ImVec4 b;
};

// Index 0 is unused (the ReShade theme); the first pair is the Ultra+ Manager's own purple and blue.
constexpr Palette kPalettes[] = {
    {"ReShade", {}, {}},
    {"Ultra+ Violet: purple and blue", {0.545f, 0.361f, 0.965f, 1.0f}, {0.231f, 0.510f, 0.965f, 1.0f}},   // #8B5CF6, #3B82F6
    {"Ultra+ Magenta: pink and purple", {0.925f, 0.282f, 0.600f, 1.0f}, {0.545f, 0.361f, 0.965f, 1.0f}},  // #EC4899, #8B5CF6
    {"Ultra+ Ocean: cyan and blue", {0.024f, 0.714f, 0.831f, 1.0f}, {0.310f, 0.275f, 0.898f, 1.0f}},      // #06B6D4, #4F46E5
    {"Ultra+ Ember: orange and pink", {0.976f, 0.451f, 0.086f, 1.0f}, {0.925f, 0.282f, 0.600f, 1.0f}},    // #F97316, #EC4899
    {"Ultra+ Emerald: green and cyan", {0.063f, 0.725f, 0.506f, 1.0f}, {0.024f, 0.714f, 0.831f, 1.0f}},   // #10B981, #06B6D4
};
constexpr int kThemeCount = static_cast<int>(sizeof(kPalettes) / sizeof(kPalettes[0]));
static_assert(kReShade == kUiThemeReShade && kThemeCount == kUiThemeCount,
              "ui_theme palette bounds must match config.h");

inline int Clamp(int theme) { return theme >= 0 && theme < kThemeCount ? theme : kReShade; }

// The neutral greys every Ultra+ pair shares.
constexpr ImVec4 kRow       = {0.165f, 0.165f, 0.180f, 0.82f};  // #2A2A2E, sliders, boxes, combos
constexpr ImVec4 kRowHover  = {0.204f, 0.204f, 0.227f, 1.00f};  // #34343A
constexpr ImVec4 kRowActive = {0.239f, 0.239f, 0.271f, 1.00f};  // #3D3D45
constexpr ImVec4 kHeader    = {0.149f, 0.149f, 0.169f, 0.85f};  // #26262B, section headers
constexpr ImVec4 kText      = {0.929f, 0.929f, 0.929f, 1.00f};  // #EDEDED
constexpr ImVec4 kTextDim   = {0.541f, 0.541f, 0.576f, 1.00f};  // #8A8A93, descriptions and details

inline ImVec4 Scale(const ImVec4& c, float k, float alpha) { return ImVec4(c.x * k, c.y * k, c.z * k, alpha); }
inline ImVec4 WithAlpha(const ImVec4& c, float alpha) { return ImVec4(c.x, c.y, c.z, alpha); }
inline ImU32 Rgba(const ImVec4& c, float alpha) { return ImGui::GetColorU32(WithAlpha(c, alpha)); }
inline float PickerWidth(float box, float gap) { return kThemeCount * box + (kThemeCount - 1) * gap; }
inline int PickerColumns(float max_width, float box, float gap) {
    if (max_width <= box || box + gap <= 0.0f) return 1;
    const int cols = 1 + static_cast<int>((max_width - box) / (box + gap));
    return cols < 1 ? 1 : (cols > kThemeCount ? kThemeCount : cols);
}
inline int PickerRows(int cols) { return (kThemeCount + cols - 1) / cols; }
inline float PickerRowWidth(int cols, float box, float gap) { return cols * box + (cols - 1) * gap; }
inline float PickerTotalHeight(int rows, float box, float gap) { return rows * box + (rows - 1) * gap + 4.0f; }

// Pushes the theme in its constructor and pops exactly what it pushed in its destructor.
class Scope {
public:
    explicit Scope(int theme) {
        theme = Clamp(theme);
        if (theme == kReShade) return;
        const ImVec4& accent = kPalettes[theme].a;
        const auto col = [this](ImGuiCol idx, const ImVec4& v) { ImGui::PushStyleColor(idx, v); ++colors_; };
        const auto var = [this](ImGuiStyleVar idx, float v) { ImGui::PushStyleVar(idx, v); ++vars_; };
        const auto var2 = [this](ImGuiStyleVar idx, ImVec2 v) { ImGui::PushStyleVar(idx, v); ++vars_; };

        col(ImGuiCol_Text, kText);
        col(ImGuiCol_TextDisabled, kTextDim);
        col(ImGuiCol_FrameBg, kRow);
        col(ImGuiCol_FrameBgHovered, kRowHover);
        col(ImGuiCol_FrameBgActive, kRowActive);
        col(ImGuiCol_Header, kHeader);
        col(ImGuiCol_HeaderHovered, WithAlpha(accent, 0.30f));
        col(ImGuiCol_HeaderActive, WithAlpha(accent, 0.45f));
        col(ImGuiCol_Button, kRow);
        col(ImGuiCol_ButtonHovered, Scale(accent, 0.55f, 1.0f));
        col(ImGuiCol_ButtonActive, Scale(accent, 0.45f, 1.0f));
        col(ImGuiCol_CheckMark, accent);
        col(ImGuiCol_SliderGrab, accent);
        col(ImGuiCol_SliderGrabActive, Scale(accent, 0.9f, 1.0f));
        col(ImGuiCol_Separator, kRowActive);
        col(ImGuiCol_PopupBg, ImVec4(0.110f, 0.110f, 0.122f, 0.98f));

        var(ImGuiStyleVar_FrameRounding, 4.0f);
        var(ImGuiStyleVar_GrabRounding, 4.0f);
        var(ImGuiStyleVar_PopupRounding, 4.0f);
        var(ImGuiStyleVar_FrameBorderSize, 0.0f);
        var2(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 5.0f));
        var2(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 6.0f));
    }
    ~Scope() {
        if (vars_ > 0) ImGui::PopStyleVar(vars_);
        if (colors_ > 0) ImGui::PopStyleColor(colors_);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    int colors_ = 0;
    int vars_ = 0;
};

// The backdrop behind the whole tab, drawn before the settings so every setting sits on top of it.
// Only corner-to-corner gradients, which the GPU blends smoothly: a dark shade of `a` at the top left, of `b` at
// the bottom right, near black between, and a faint light of `a` along the top.
inline void Backdrop(int theme) {
    theme = Clamp(theme);
    if (theme == kReShade) return;
    const Palette& p = kPalettes[theme];
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 min = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    const ImVec2 max(min.x + size.x, min.y + size.y);
    const ImVec4 mid((p.a.x + p.b.x) * 0.5f, (p.a.y + p.b.y) * 0.5f, (p.a.z + p.b.z) * 0.5f, 1.0f);
    const ImU32 top_left = ImGui::GetColorU32(Scale(p.a, 0.27f, 0.97f));
    const ImU32 top_right = ImGui::GetColorU32(Scale(mid, 0.18f, 0.97f));
    const ImU32 bottom_right = ImGui::GetColorU32(Scale(p.b, 0.20f, 0.97f));
    const ImU32 bottom_left = ImGui::GetColorU32(ImVec4(0.055f, 0.055f, 0.071f, 0.97f));  // #0E0E12
    draw->AddRectFilledMultiColor(min, max, top_left, top_right, bottom_right, bottom_left);

    const float sheen = size.y * 0.35f;
    draw->AddRectFilledMultiColor(min, ImVec2(max.x, min.y + sheen), Rgba(p.a, 0.10f), Rgba(p.a, 0.04f),
                                  Rgba(p.a, 0.0f), Rgba(p.a, 0.0f));
}

// The theme picker: one small square per theme, laid out in `cols` columns starting at `(left_x, top_y)`. A colour
// pair shows as its two colours corner to corner; ReShade shows as grey with ReShade's blue. Returns true when clicked.
inline bool Picker(int* theme, float left_x, float top_y, float box, float gap, int cols = kThemeCount) {
    if (cols < 1) cols = 1;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 back = ImGui::GetCursorScreenPos();
    const int current = Clamp(*theme);
    bool changed = false;
    for (int i = 0; i < kThemeCount; ++i) {
        const int col = i % cols;
        const int row = i / cols;
        const ImVec2 min(left_x + col * (box + gap), top_y + row * (box + gap));
        const ImVec2 max(min.x + box, min.y + box);
        ImGui::SetCursorScreenPos(min);
        char id[24];
        std::snprintf(id, sizeof(id), "##relimiter_theme%d", i);
        if (ImGui::InvisibleButton(id, ImVec2(box, box)) && i != *theme) {
            *theme = i;
            changed = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) ImGui::SetTooltip("Settings theme: %s", kPalettes[i].name);
        if (i == kReShade) {
            draw->AddRectFilled(min, max, IM_COL32(36, 36, 36, 255));
            draw->AddRectFilled(ImVec2(min.x, max.y - box * 0.38f), max, IM_COL32(66, 150, 250, 255));
        } else {
            const ImU32 a = ImGui::GetColorU32(kPalettes[i].a);
            const ImU32 b = ImGui::GetColorU32(kPalettes[i].b);
            const ImU32 ab = ImGui::GetColorU32(ImVec4((kPalettes[i].a.x + kPalettes[i].b.x) * 0.5f,
                                                       (kPalettes[i].a.y + kPalettes[i].b.y) * 0.5f,
                                                       (kPalettes[i].a.z + kPalettes[i].b.z) * 0.5f, 1.0f));
            draw->AddRectFilledMultiColor(min, max, a, ab, b, ab);
        }
        const ImU32 edge = i == current ? IM_COL32(255, 255, 255, 255)
                           : hovered    ? IM_COL32(255, 255, 255, 150)
                                        : IM_COL32(0, 0, 0, 120);
        draw->AddRect(ImVec2(min.x - 1.0f, min.y - 1.0f), ImVec2(max.x + 1.0f, max.y + 1.0f), edge, 0.0f, 0,
                      i == current ? 1.5f : 1.0f);
    }
    ImGui::SetCursorScreenPos(back);
    return changed;
}

inline bool WrappedPicker(int* theme, float left_x, float avail_width, float box, float gap) {
    // Reserve 1 px on each side for the active swatch border when computing columns.
    const int cols = PickerColumns(avail_width - 2.0f, box, gap);
    const int rows = PickerRows(cols);
    const float grid_w = PickerRowWidth(cols, box, gap) + 2.0f;
    const float total_h = PickerTotalHeight(rows, box, gap);
    const ImVec2 row = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(grid_w, total_h));
    return Picker(theme, left_x + 1.0f, row.y + 2.0f, box, gap, cols);
}

// The top of the tab. ReShade theme: the plain version line. Ultra+ themes: a strip in the pair's two colours
// with the name and version, and a faint line of light under it. Both carry the theme picker on the right when
// there is room, or wrapped onto one or more rows directly below on narrow panels. Returns true when changed.
inline bool Header(int* theme, const char* title, const char* version) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float text_height = ImGui::GetTextLineHeight();
    const float box = text_height * 0.8f;
    const float gap = box * 0.45f;
    const float picker_width = PickerWidth(box, gap);
    const int current = Clamp(*theme);
    if (current == kReShade) {
        char label[128];
        std::snprintf(label, sizeof(label), "%s %s", title, version);
        const float label_width = ImGui::CalcTextSize(label).x;
        ImGui::TextDisabled("%s", label);
        if (width >= label_width + 10.0f + picker_width) {
            return Picker(theme, pos.x + width - picker_width, pos.y + (text_height - box) * 0.5f, box, gap);
        }
        return WrappedPicker(theme, pos.x, width, box, gap);
    }
    const Palette& p = kPalettes[current];
    const float height = text_height + 14.0f;
    const ImU32 left = ImGui::GetColorU32(p.a);
    const ImU32 right = ImGui::GetColorU32(p.b);
    draw->AddRectFilledMultiColor(pos, ImVec2(pos.x + width, pos.y + height), left, right, right, left);
    draw->AddRectFilledMultiColor(ImVec2(pos.x, pos.y + height), ImVec2(pos.x + width, pos.y + height + 6.0f),
                                  Rgba(p.a, 0.30f), Rgba(p.b, 0.30f), Rgba(p.b, 0.0f), Rgba(p.a, 0.0f));
    const float text_y = pos.y + 7.0f;
    draw->AddText(ImVec2(pos.x + 11.0f, text_y + 1.0f), IM_COL32(0, 0, 0, 90), title);
    draw->AddText(ImVec2(pos.x + 10.0f, text_y), IM_COL32(255, 255, 255, 255), title);
    const float title_width = ImGui::CalcTextSize(title).x;
    const float version_width = ImGui::CalcTextSize(version).x;
    const float version_x = pos.x + width - version_width - 10.0f;
    if (10.0f + title_width + 8.0f + version_width + 10.0f <= width) {
        draw->AddText(ImVec2(version_x, text_y), IM_COL32(255, 255, 255, 210), version);
    }
    ImGui::Dummy(ImVec2(width, height + 6.0f));
    if (10.0f + title_width + 12.0f + picker_width + 14.0f + version_width + 10.0f <= width) {
        return Picker(theme, version_x - 14.0f - picker_width, pos.y + (height - box) * 0.5f, box, gap);
    }
    return WrappedPicker(theme, pos.x, width, box, gap);
}

}  // namespace ui_theme
