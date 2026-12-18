/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

// The VR menu's Main tab (DolphinXR's VRMenuTabMain): the game, and MainWindow's Pause, Limit FPS
// (fast forward), Screenshot, Reset and Shutdown, run on the UI thread as from its menus, so its
// checkmarks follow. No Record (DolphinXR's is Android's) or Change Disc (no discs).

#include "VRMenu.hpp"
#include "VRMenuWidgets.hpp"

#include <QCoreApplication>
#include <QMetaObject>

#include <imgui.h>

namespace VR
{
void Menu::RunHostAction(const std::function<void()>& action, const char* status)
{
    if (!action)
    {
        SetStatus("RMG has not given the menu this action.");
        return;
    }
    QMetaObject::invokeMethod(QCoreApplication::instance(), action, Qt::QueuedConnection);
    if (status != nullptr)
    {
        SetStatus(status);
    }
}

void Menu::DrawMainTab()
{
    using namespace MenuWidgets;

    ImGui::Spacing();
    ImGui::PushFont(m_titleFont);
    CenteredText(m_gameTitle.empty() ? "The game" : m_gameTitle);
    ImGui::PopFont();
    const std::string state = m_paused ? "Paused" : (m_speedLimited ? "Running" : "Running, fast forward");
    CenteredText(m_gameId.empty() ? state : m_gameId + "    " + state, true);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (BigButton(m_paused ? "Resume Emulation" : "Pause Emulation"))
    {
        RunHostAction(m_host.togglePause, m_paused ? "Resuming" : "Pausing");
        m_paused = !m_paused;
    }

    // the speed limiter off: the game runs as fast as it can
    const bool fast = !m_speedLimited;
    if (fast)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.45f, 0.80f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.53f, 0.90f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.30f, 0.60f, 0.98f, 1.0f));
    }
    if (BigButton(fast ? "Fast Forward: On###fast" : "Fast Forward: Off###fast"))
    {
        RunHostAction(m_host.toggleSpeedLimiter, fast ? "Normal speed" : "Fast forward: the speed limiter is off");
        m_speedLimited = fast;
    }
    if (fast)
    {
        ImGui::PopStyleColor(3);
    }
    ItemTooltip("Turns the speed limiter off: the game runs as fast as it can (System > Limit FPS on the desktop)");

    if (BigButton("Take Screenshot"))
    {
        RunHostAction(m_host.screenshot, "Taking a screenshot");
    }

    // the core resets a running game only
    ImGui::BeginDisabled(m_paused);
    if (ConfirmButton("reset", "Reset", "Reset the game?", 0.0f, true))
    {
        RunHostAction(m_host.softReset, "Reset");
    }
    ImGui::EndDisabled();
    ItemTooltip(m_paused ? "Resume first: the game resets while it runs" :
                           "The console's Reset button; press again within 4 s to reset");

    if (ConfirmButton("exit", "Exit", "Exit the game?", 0.0f, true))
    {
        RunHostAction(m_host.stop, "Stopping the game");
    }
    ItemTooltip("Stops the game (System > Shut Down); press again within 4 s");
}
} // namespace VR
