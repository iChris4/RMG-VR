/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "VRMenuWidgets.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace VR::MenuWidgets
{
namespace
{
constexpr ImVec4 CHOSEN_COLOR{0.20f, 0.45f, 0.80f, 1.0f};
constexpr ImVec4 CHOSEN_HOVERED_COLOR{0.26f, 0.53f, 0.90f, 1.0f};
constexpr ImVec4 CHOSEN_ACTIVE_COLOR{0.30f, 0.60f, 0.98f, 1.0f};
constexpr ImVec4 CONFIRM_COLOR{0.75f, 0.35f, 0.10f, 1.0f};
constexpr ImVec4 CONFIRM_HOVERED_COLOR{0.90f, 0.45f, 0.15f, 1.0f};
constexpr ImVec4 CONFIRM_ACTIVE_COLOR{0.98f, 0.52f, 0.20f, 1.0f};
constexpr double CONFIRM_TIMEOUT = 4.0; // seconds

// the button waiting for its second press, and until when
ImGuiID l_confirmId = 0;
double l_confirmUntil = 0.0;

ImVec2 BigButtonSize()
{
    return {std::min(ImGui::GetFontSize() * 22.0f, ImGui::GetContentRegionAvail().x), ImGui::GetFrameHeight() * 1.6f};
}

void CenterNext(float width)
{
    const float x = (ImGui::GetContentRegionAvail().x - width) * 0.5f;
    if (x > 0.0f)
    {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + x);
    }
}

float LabelColumnWidth()
{
    return ImGui::GetFontSize() * 11.0f;
}

float StepButtonWidth()
{
    return ImGui::GetFrameHeight() * 1.4f;
}

float StepValue(float value, const FloatRange& range, int direction)
{
    float result;
    if (range.stepRatio > 1.0f)
    {
        result = direction > 0 ? value * range.stepRatio : value / range.stepRatio;
    }
    else
    {
        // on the step grid, so that repeated presses land on round values
        result = std::round((value + static_cast<float>(direction) * range.step) / range.step) * range.step;
    }
    return std::clamp(result, range.min, range.max);
}
} // namespace

void SectionHeader(const char* text)
{
    ImGui::Spacing();
    ImGui::SeparatorText(text);
}

void ItemTooltip(const char* text)
{
    if (text == nullptr || !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        return;
    }
    // long descriptions wrap instead of running off the panel
    if (ImGui::BeginTooltip())
    {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void BeginRow(const char* label, const char* tooltip, const ImVec4* labelColor)
{
    ImGui::AlignTextToFramePadding();
    if (labelColor != nullptr)
    {
        ImGui::TextColored(*labelColor, "%s", label);
    }
    else
    {
        ImGui::TextUnformatted(label);
    }
    ItemTooltip(tooltip);
    ImGui::SameLine(LabelColumnWidth());
}

float ControlWidth()
{
    return std::max(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 4.0f);
}

void ValueRow(const char* label, const std::string& value, const char* tooltip)
{
    BeginRow(label, tooltip);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(value.c_str());
}

bool SliderControl(float* value, const FloatRange& range, float width)
{
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const float buttonWidth = StepButtonWidth();
    const float total = width > 0.0f ? width : ControlWidth();
    float newValue = *value;

    if (ImGui::Button("-", {buttonWidth, 0.0f}))
    {
        newValue = StepValue(*value, range, -1);
    }
    ImGui::SameLine(0.0f, spacing);

    float shown = *value;
    ImGui::SetNextItemWidth(std::max(total - 2.0f * (buttonWidth + spacing), ImGui::GetFontSize() * 3.0f));
    ImGuiSliderFlags flags = ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput;
    if (range.logarithmic)
    {
        flags |= ImGuiSliderFlags_Logarithmic;
    }
    if (ImGui::SliderFloat("##slider", &shown, range.min, range.max, range.format, flags))
    {
        newValue = shown;
    }

    ImGui::SameLine(0.0f, spacing);
    if (ImGui::Button("+", {buttonWidth, 0.0f}))
    {
        newValue = StepValue(*value, range, 1);
    }

    const bool changed = newValue != *value;
    *value = newValue;
    return changed;
}

bool SliderFloat(const char* label, const char* tooltip, float* value, const FloatRange& range)
{
    ImGui::PushID(label);
    BeginRow(label, tooltip);
    const bool changed = SliderControl(value, range);
    ImGui::PopID();
    return changed;
}

bool Checkbox(const char* label, const char* tooltip, bool* value)
{
    ImGui::PushID(label);
    BeginRow(label, tooltip);
    const bool changed = ImGui::Checkbox("##checkbox", value);
    ImGui::PopID();
    return changed;
}

bool ComboControl(int* value, const std::vector<std::pair<int, const char*>>& items, float width)
{
    const char* preview = "?";
    for (const auto& [itemValue, itemName] : items)
    {
        if (itemValue == *value)
        {
            preview = itemName;
        }
    }

    bool changed = false;
    ImGui::SetNextItemWidth(width > 0.0f ? width : ControlWidth());
    if (ImGui::BeginCombo("##combo", preview, ImGuiComboFlags_HeightLargest))
    {
        for (const auto& [itemValue, itemName] : items)
        {
            const bool selected = itemValue == *value;
            if (ImGui::Selectable(itemName, selected) && !selected)
            {
                *value = itemValue;
                changed = true;
            }
            if (selected)
            {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

bool Combo(const char* label, const char* tooltip, int* value, const std::vector<std::pair<int, const char*>>& items)
{
    ImGui::PushID(label);
    BeginRow(label, tooltip);
    const bool changed = ComboControl(value, items);
    ImGui::PopID();
    return changed;
}

bool ChoiceButton(const char* label, bool selected, const ImVec2& size)
{
    if (selected)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, CHOSEN_COLOR);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, CHOSEN_HOVERED_COLOR);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, CHOSEN_ACTIVE_COLOR);
    }
    const bool pressed = ImGui::Button(label, size);
    if (selected)
    {
        ImGui::PopStyleColor(3);
    }
    return pressed;
}

bool BigButton(const char* label)
{
    const ImVec2 size = BigButtonSize();
    CenterNext(size.x);
    return ImGui::Button(label, size);
}

void CenteredText(const std::string& text, bool disabled)
{
    const float wrap = ImGui::GetContentRegionAvail().x;
    const ImVec2 size = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap);
    CenterNext(size.x);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + size.x + 1.0f);
    if (disabled)
    {
        ImGui::TextDisabled("%s", text.c_str());
    }
    else
    {
        ImGui::TextUnformatted(text.c_str());
    }
    ImGui::PopTextWrapPos();
}

bool ConfirmButton(const char* id, const char* label, const char* confirmLabel, float width, bool big)
{
    ImGui::PushID(id);
    const ImGuiID key = ImGui::GetID("##confirm");
    const double now = ImGui::GetTime();
    if (l_confirmId == key && now >= l_confirmUntil)
    {
        l_confirmId = 0;
    }
    const bool confirming = confirmLabel != nullptr && l_confirmId == key;
    if (confirming)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, CONFIRM_COLOR);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, CONFIRM_HOVERED_COLOR);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, CONFIRM_ACTIVE_COLOR);
    }
    const std::string text = std::string(confirming ? confirmLabel : label) + "###button";
    ImVec2 size{width, 0.0f};
    if (big)
    {
        size = BigButtonSize();
        CenterNext(size.x);
    }
    const bool pressed = ImGui::Button(text.c_str(), size);
    if (confirming)
    {
        ImGui::PopStyleColor(3);
    }
    ImGui::PopID();

    if (!pressed)
    {
        return false;
    }
    if (confirmLabel == nullptr || confirming)
    {
        l_confirmId = 0;
        return true;
    }
    l_confirmId = key;
    l_confirmUntil = now + CONFIRM_TIMEOUT;
    return false;
}

void ResetConfirm()
{
    l_confirmId = 0;
}
} // namespace VR::MenuWidgets
