#pragma once

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cstring>

namespace ue5mem::ui {

// Centre the visible glyphs, including merged icon fonts, rather than the
// font's ascent/descent box. ImGui still owns button sizing and interaction.
inline void DrawCentredText(const char* label, const ImVec2 min, const ImVec2 max,
    const ImU32 color, const bool hide_after_double_hash = true) {
    ImFont* const font = ImGui::GetFont();
    const float font_size = ImGui::GetFontSize();
    const float scale = font_size / font->FontSize;
    const char* const end = hide_after_double_hash
        ? ImGui::FindRenderedTextEnd(label)
        : label + std::strlen(label);
    ImVec2 ink_min(FLT_MAX, FLT_MAX), ink_max(-FLT_MAX, -FLT_MAX);
    float advance = 0.0f;
    for (const char* text = label; text < end;) {
        unsigned int codepoint{};
        text += ImTextCharFromUtf8(&codepoint, text, end);
        if (codepoint > IM_UNICODE_CODEPOINT_MAX) codepoint = IM_UNICODE_CODEPOINT_INVALID;
        const ImFontGlyph* const glyph = font->FindGlyph(static_cast<ImWchar>(codepoint));
        if (glyph->Visible) {
            ink_min.x = std::min(ink_min.x, advance + glyph->X0 * scale);
            ink_min.y = std::min(ink_min.y, glyph->Y0 * scale);
            ink_max.x = std::max(ink_max.x, advance + glyph->X1 * scale);
            ink_max.y = std::max(ink_max.y, glyph->Y1 * scale);
        }
        advance += glyph->AdvanceX * scale;
    }
    if (ink_min.x == FLT_MAX) return;

    ImDrawList* const list = ImGui::GetWindowDrawList();
    list->PushClipRect(min, max, true);
    list->AddText(font, font_size,
        ImVec2((min.x + max.x - ink_min.x - ink_max.x) * 0.5f,
            (min.y + max.y - ink_min.y - ink_max.y) * 0.5f),
        color, label, end);
    list->PopClipRect();
}

inline bool CentredButton(const char* label, const ImVec2 size = {}) {
    if (ImGui::GetCurrentWindow()->SkipItems) return false;
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    const bool pressed = ImGui::Button(label, size);
    ImGui::PopStyleColor();
    if (ImGui::IsItemVisible()) {
        DrawCentredText(label, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), color);
    }
    return pressed;
}

inline void SameLineCentredText(const char* text, const ImU32 color, const float spacing) {
    const ImVec2 frame_min = ImGui::GetItemRectMin();
    const ImVec2 frame_max = ImGui::GetItemRectMax();
    ImGui::SameLine(0.0f, spacing);
    const ImVec2 min(ImGui::GetCursorScreenPos().x, frame_min.y);
    const ImVec2 size(ImGui::CalcTextSize(text).x, frame_max.y - frame_min.y);
    ImGui::SetCursorScreenPos(min);
    // TextUnformatted would inherit the previous input's baseline padding.
    ImGui::Dummy(size);
    if (ImGui::IsItemVisible()) {
        DrawCentredText(text, min, ImVec2(min.x + size.x, frame_max.y), color, false);
    }
}

}  // namespace ue5mem::ui
