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

namespace VR::MenuWidgets
{
namespace
{
constexpr ImVec4 CHOSEN_COLOR{0.20f, 0.45f, 0.80f, 1.0f};
constexpr ImVec4 CHOSEN_HOVERED_COLOR{0.26f, 0.53f, 0.90f, 1.0f};
constexpr ImVec4 CHOSEN_ACTIVE_COLOR{0.30f, 0.60f, 0.98f, 1.0f};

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

void BeginRow(const char* label, const char* tooltip)
{
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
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
} // namespace VR::MenuWidgets
