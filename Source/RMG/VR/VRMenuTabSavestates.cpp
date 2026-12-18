/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

// The VR menu's Savestates tab (DolphinXR's VRMenuTabSavestates): Save and Load for slots 0-9 (the
// desktop's slot files, without changing its selected slot), a second press to overwrite a used
// slot or to load, and:
// - Undo Load State: the state is saved to "<game>.undo_load.st" before each load, and loaded back;
// - Undo Save State: a used slot's file is copied to "<game>.undo_save.stN" before it is
//   overwritten, and put back.
//
// The core runs one savestate job at a time, at the end of an interrupt (one frame is stepped while
// paused), and reports it through its state callback (Menu::OnCoreStateChanged): a load waits for
// its backup's save. The files are looked at and copied on the UI thread.

#include "VRMenu.hpp"
#include "VRMenuWidgets.hpp"

#include <QCoreApplication>
#include <QMetaObject>

#include <imgui.h>

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/SaveState.hpp>

#include <ctime>
#include <format>

using namespace std::chrono_literals;

namespace VR
{
namespace
{
constexpr auto STATE_TIMEOUT = 5s;
constexpr auto FILES_INTERVAL = 1s;

std::filesystem::path UndoSavePath(const std::filesystem::path& base, int slot)
{
    std::filesystem::path path = base;
    path += std::format(".undo_save.st{}", slot);
    return path;
}

// "18 Dec 2026, 14:02" when the file is there
bool FileDate(const std::filesystem::path& path, std::string& date)
{
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error))
    {
        return false;
    }
    const auto time = std::filesystem::last_write_time(path, error);
    if (error)
    {
        date = "?";
        return true;
    }
    const std::time_t seconds =
        std::chrono::system_clock::to_time_t(std::chrono::clock_cast<std::chrono::system_clock>(time));
    std::tm tm{};
#ifdef _WIN32
    const bool converted = localtime_s(&tm, &seconds) == 0;
#else
    const bool converted = localtime_r(&seconds, &tm) != nullptr;
#endif
    char text[64] = "?";
    if (converted)
    {
        std::strftime(text, sizeof(text), "%d %b %Y, %H:%M", &tm);
    }
    date = text;
    return true;
}
} // namespace

// The slots' paths and dates, read on the UI thread (the ROM's settings name the files)
void Menu::RequestStateFiles()
{
    const auto now = std::chrono::steady_clock::now();
    if (m_filesRequested && now - m_filesRequestedAt < 2 * FILES_INTERVAL)
    {
        return;
    }
    m_filesRequested = true;
    m_filesRequestedAt = now;
    QMetaObject::invokeMethod(
        QCoreApplication::instance(),
        [this] {
            StateFiles files;
            files.valid = true;
            for (int slot = 0; slot < 10 && files.valid; slot++)
            {
                files.valid = CoreGetSaveStatePath(slot, files.slotPaths[static_cast<size_t>(slot)]);
            }
            if (files.valid)
            {
                files.base = files.slotPaths[0];
                files.base.replace_extension(); // ".st0"
                files.undoLoad = files.base;
                files.undoLoad += ".undo_load.st";
                for (size_t slot = 0; slot < 10; slot++)
                {
                    files.used[slot] = FileDate(files.slotPaths[slot], files.dates[slot]);
                }
                files.haveUndoLoad = FileDate(files.undoLoad, files.undoLoadDate);
                // the latest overwrite's (there is one: each overwrite removes the others)
                std::filesystem::file_time_type newest{};
                for (int slot = 0; slot < 10; slot++)
                {
                    const std::filesystem::path path = UndoSavePath(files.base, slot);
                    std::error_code error;
                    if (!std::filesystem::is_regular_file(path, error))
                    {
                        continue;
                    }
                    const auto time = std::filesystem::last_write_time(path, error);
                    if (files.undoSaveSlot < 0 || (!error && time > newest))
                    {
                        newest = time;
                        files.undoSaveSlot = slot;
                        FileDate(path, files.undoSaveDate);
                    }
                }
            }
            std::lock_guard lock(m_loadedMutex);
            m_loadedFiles = files;
            ++m_loadedFilesSerial;
        },
        Qt::QueuedConnection);
}

void Menu::TakeStateFiles()
{
    std::lock_guard lock(m_loadedMutex);
    if (m_loadedFilesSerial == m_takenFilesSerial)
    {
        return;
    }
    m_takenFilesSerial = m_loadedFilesSerial;
    m_files = m_loadedFiles;
    m_filesRequested = false;
}

void Menu::DrawSavestatesTab()
{
    using namespace MenuWidgets;

    const auto now = std::chrono::steady_clock::now();
    if (now - m_filesRequestedAt >= FILES_INTERVAL)
    {
        RequestStateFiles();
    }
    if (!m_files.valid)
    {
        ImGui::TextDisabled("%s", m_takenFilesSerial == 0 ? "Looking at the slots..." :
                                                            "The slots show while a game runs.");
        return;
    }

    const bool busy = m_jobKind != StateJobKind::None;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float buttonWidth = ImGui::CalcTextSize("Overwrite?").x + style.FramePadding.x * 2.0f;
    const float labelWidth = ImGui::CalcTextSize("Slot 0").x + style.ItemSpacing.x * 2.0f;

    SectionHeader("Slots");
    for (int slot = 0; slot < 10; slot++)
    {
        const size_t index = static_cast<size_t>(slot);
        const bool used = m_files.used[index];
        ImGui::PushID(slot);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Slot %d", slot);
        ImGui::SameLine(labelWidth);
        ImGui::BeginDisabled(busy);
        if (ConfirmButton("save", "Save", used ? "Overwrite?" : nullptr, buttonWidth))
        {
            StartStateJob(StateJobKind::Save, slot);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!used);
        if (ConfirmButton("load", "Load", "Load?", buttonWidth))
        {
            StartStateJob(StateJobKind::Load, slot);
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        if (used)
        {
            ImGui::TextUnformatted(m_files.dates[index].c_str());
        }
        else
        {
            ImGui::TextDisabled("Empty");
        }
        ImGui::PopID();
    }

    SectionHeader("Undo");
    ImGui::BeginDisabled(busy || !m_files.haveUndoLoad);
    if (ConfirmButton("undo_load", "Undo Load State", "Undo the load?"))
    {
        StartStateJob(StateJobKind::UndoLoad, -1);
    }
    ImGui::EndDisabled();
    const std::string undoLoad =
        m_files.haveUndoLoad ? "Loads the state the game was in before the last load, " + m_files.undoLoadDate
                             : "Loads the state the game was in before the last load (none yet)";
    ItemTooltip(undoLoad.c_str());
    ImGui::SameLine();
    ImGui::BeginDisabled(busy || m_files.undoSaveSlot < 0);
    if (ConfirmButton("undo_save", "Undo Save State", "Undo the save?"))
    {
        StartStateJob(StateJobKind::UndoSave, m_files.undoSaveSlot);
    }
    ImGui::EndDisabled();
    const std::string undoSave =
        m_files.undoSaveSlot >= 0 ? std::format("Gives slot {} back the state it had before it was overwritten, {}",
                                                m_files.undoSaveSlot, m_files.undoSaveDate)
                                  : std::string("Gives the last overwritten slot back its state (none yet)");
    ItemTooltip(undoSave.c_str());
    if (busy)
    {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Waiting for the core...");
    }
}

void Menu::StartStateJob(StateJobKind kind, int slot)
{
    if (m_jobKind != StateJobKind::None || !m_files.valid)
    {
        return;
    }
    if (slot >= 10 || (slot < 0 && kind != StateJobKind::UndoLoad))
    {
        return;
    }
    m_jobKind = kind;
    m_jobSlot = slot;
    m_jobDeadline = std::chrono::steady_clock::now() + STATE_TIMEOUT;
    const StateFiles files = m_files;

    switch (kind)
    {
    case StateJobKind::Save:
        if (!files.used[static_cast<size_t>(slot)])
        {
            IssueSave(files.slotPaths[static_cast<size_t>(slot)], StateStep::Saving);
            return;
        }
        // the slot's state is kept for Undo Save first
        m_jobStep = StateStep::Files;
        m_filesResult = 0;
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [this, files, slot] {
                std::error_code error;
                for (int other = 0; other < 10; other++)
                {
                    std::filesystem::remove(UndoSavePath(files.base, other), error);
                }
                error.clear();
                std::filesystem::copy_file(files.slotPaths[static_cast<size_t>(slot)], UndoSavePath(files.base, slot),
                                           std::filesystem::copy_options::overwrite_existing, error);
                if (error)
                {
                    std::lock_guard lock(m_loadedMutex);
                    m_filesError = error.message();
                }
                m_filesResult = error ? -1 : 1;
            },
            Qt::QueuedConnection);
        return;
    case StateJobKind::Load:
        // the state now is kept for Undo Load first
        IssueSave(files.undoLoad, StateStep::SavingBackup);
        return;
    case StateJobKind::UndoLoad:
        IssueLoad(files.undoLoad);
        return;
    case StateJobKind::UndoSave:
        m_jobStep = StateStep::Files;
        m_filesResult = 0;
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [this, files, slot] {
                std::error_code error;
                const std::filesystem::path kept = UndoSavePath(files.base, slot);
                std::filesystem::copy_file(kept, files.slotPaths[static_cast<size_t>(slot)],
                                           std::filesystem::copy_options::overwrite_existing, error);
                if (!error)
                {
                    std::filesystem::remove(kept, error);
                    error.clear();
                }
                if (error)
                {
                    std::lock_guard lock(m_loadedMutex);
                    m_filesError = error.message();
                }
                m_filesResult = error ? -1 : 1;
            },
            Qt::QueuedConnection);
        return;
    default:
        m_jobKind = StateJobKind::None;
        return;
    }
}

bool Menu::IssueSave(const std::filesystem::path& path, StateStep step)
{
    m_jobBaseline = s_saves;
    if (!CoreSaveState(path))
    {
        FinishStateJob("The core refused the save.");
        return false;
    }
    m_jobStep = step;
    m_jobDeadline = std::chrono::steady_clock::now() + STATE_TIMEOUT;
    // the core saves at the end of an interrupt, which a paused game reaches in one step
    if (CoreIsEmulationPaused())
    {
        CoreAdvanceFrame();
    }
    return true;
}

bool Menu::IssueLoad(const std::filesystem::path& path)
{
    m_jobBaseline = s_loads;
    if (!CoreLoadSaveState(path))
    {
        FinishStateJob("The core refused the load.");
        return false;
    }
    m_jobStep = StateStep::Loading;
    m_jobDeadline = std::chrono::steady_clock::now() + STATE_TIMEOUT;
    if (CoreIsEmulationPaused())
    {
        CoreAdvanceFrame();
    }
    return true;
}

// Each frame, on the emulation thread: the job's next step once the core or the UI thread is done
void Menu::UpdateStateJob()
{
    if (m_jobKind == StateJobKind::None)
    {
        return;
    }
    const int slot = m_jobSlot;
    if (std::chrono::steady_clock::now() >= m_jobDeadline)
    {
        FinishStateJob(m_jobStep == StateStep::Files ? "The slot's file could not be copied in time."
                                                     : "The core did not finish the savestate in time.");
        return;
    }

    switch (m_jobStep)
    {
    case StateStep::Files:
    {
        const int result = m_filesResult;
        if (result == 0)
        {
            return;
        }
        if (result < 0)
        {
            std::string error;
            {
                std::lock_guard lock(m_loadedMutex);
                error = m_filesError;
            }
            FinishStateJob(m_jobKind == StateJobKind::Save
                               ? std::format("Slot {} not saved: its state could not be kept to undo ({})", slot, error)
                               : std::format("Slot {} could not be put back ({})", slot, error));
            return;
        }
        if (m_jobKind == StateJobKind::Save)
        {
            IssueSave(m_files.slotPaths[static_cast<size_t>(slot)], StateStep::Saving);
        }
        else
        {
            FinishStateJob(std::format("Slot {} has its state from before the last save again", slot));
        }
        return;
    }
    case StateStep::Saving:
    case StateStep::SavingBackup:
    {
        if (s_saves == m_jobBaseline)
        {
            return;
        }
        const bool saved = s_saveResult != 0;
        if (m_jobStep == StateStep::Saving)
        {
            FinishStateJob(saved ? std::format("Saved to slot {}", slot) : std::format("Could not save to slot {}", slot));
        }
        else if (!saved)
        {
            FinishStateJob(std::format("Slot {} not loaded: the state now could not be kept to undo", slot));
        }
        else
        {
            IssueLoad(m_files.slotPaths[static_cast<size_t>(slot)]);
        }
        return;
    }
    case StateStep::Loading:
    {
        if (s_loads == m_jobBaseline)
        {
            return;
        }
        const bool loaded = s_loadResult != 0;
        if (m_jobKind == StateJobKind::UndoLoad)
        {
            FinishStateJob(loaded ? "Back to the state before the last load" : "Could not undo the load");
        }
        else
        {
            FinishStateJob(loaded ? std::format("Loaded slot {}", slot) : std::format("Could not load slot {}", slot));
        }
        return;
    }
    default:
        return;
    }
}

void Menu::FinishStateJob(const std::string& status)
{
    m_jobKind = StateJobKind::None;
    m_jobStep = StateStep::Idle;
    m_jobSlot = -1;
    ShowResult(status);
    CoreAddCallbackMessage(CoreDebugMessageType::Info, "VR menu: " + status);
    // the dates and undos as they are now
    m_filesRequested = false;
    RequestStateFiles();
}
} // namespace VR
