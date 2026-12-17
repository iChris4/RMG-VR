/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef VR_VRMENUWIDGETS_HPP
#define VR_VRMENUWIDGETS_HPP

// ImGui rows for the VR menu (ported from DolphinXR's VRMenuWidgets): the label on the left, the
// control on the right, made for a laser pointer (large targets, [-] / [+] steps, no text entry).

#include <imgui.h>

#include <vector>
#include <string>
#include <utility>

namespace VR::MenuWidgets
{
struct FloatRange
{
    float min = 0.0f;
    float max = 1.0f;
    // the [-] / [+] step; with stepRatio set, they divide or multiply by it instead (logarithmic
    // ranges such as the world scale)
    float step = 0.1f;
    float stepRatio = 0.0f;
    const char* format = "%.2f";
    bool logarithmic = false;
};

void SectionHeader(const char* text);

// the wrapped tooltip of the last item (shown while it is disabled too)
void ItemTooltip(const char* text);

// Starts a row: the label (and its tooltip), then the cursor at the control column
void BeginRow(const char* label, const char* tooltip);
// width left for the control on the current row
float ControlWidth();

// A text row
void ValueRow(const char* label, const std::string& value, const char* tooltip = nullptr);

// [-] slider [+] for `*value`, `width` wide (0: the rest of the row); true when it changed
bool SliderControl(float* value, const FloatRange& range, float width = 0.0f);
bool SliderFloat(const char* label, const char* tooltip, float* value, const FloatRange& range);

bool Checkbox(const char* label, const char* tooltip, bool* value);

// A combo box `width` wide (0: the rest of the row); true with `*value` set when another item was
// picked
bool ComboControl(int* value, const std::vector<std::pair<int, const char*>>& items, float width = 0.0f);
bool Combo(const char* label, const char* tooltip, int* value, const std::vector<std::pair<int, const char*>>& items);

// A button drawn selected (a choice among several)
bool ChoiceButton(const char* label, bool selected, const ImVec2& size);
} // namespace VR::MenuWidgets

#endif // VR_VRMENUWIDGETS_HPP
