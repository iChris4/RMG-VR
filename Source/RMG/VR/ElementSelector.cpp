/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "ElementSelector.hpp"

#include <algorithm>

#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Error.hpp>

#include "Agent/EmuThread.hpp"

using namespace std::chrono_literals;

namespace VR
{
namespace
{
// thumbnails fetched per tick, and their size
constexpr size_t THUMBNAILS_PER_TICK = 12;
constexpr uint32_t THUMBNAIL_SIZE = 128;
// a paused game steps this many frames at most for a pick or a picture
constexpr int MAX_STEPS = 3;

bool IsGameLoaded()
{
    return CoreIsEmulationRunning() || CoreIsEmulationPaused();
}

bool SameSignature(const vragent_signature& a, const vragent_signature& b)
{
    return a.kind == b.kind && a.after_3d == b.after_3d && a.texture == b.texture && a.combiner == b.combiner;
}

bool SetPicker(uint32_t flags, uint32_t fields, const vragent_signature* selected = nullptr, int match = 0,
               int highlight = 0)
{
    vragent_picker picker{};
    picker.size = sizeof(picker);
    picker.flags = flags;
    if (selected != nullptr)
    {
        picker.selected = *selected;
    }
    picker.match = match;
    picker.highlight = highlight;
    return CoreAgentGfxSetPicker(picker, fields);
}
} // namespace

ElementSelector& ElementSelector::Get()
{
    static ElementSelector selector;
    return selector;
}

bool ElementSelector::Acquire()
{
    if (!Agent::EmuThread::Get().Acquire())
    {
        return false;
    }
    std::lock_guard lock(m_mutex);
    AddUser();
    ++m_tickUsers;
    if (!m_ticking)
    {
        m_ticking = true;
        ScheduleTick(m_generation);
    }
    return true;
}

void ElementSelector::Release()
{
    uint32_t fields = 0;
    {
        std::lock_guard lock(m_mutex);
        if (m_tickUsers == 0)
        {
            return;
        }
        if (--m_tickUsers == 0)
        {
            // the tick job may be dropped with the emulation thread's queue: a new one next time
            m_ticking = false;
            ++m_generation;
        }
        fields = RemoveUser();
    }
    // GLideN64 shows its picker and notices again, and the headset stops highlighting what the
    // window or menu picked
    if (fields != 0 && IsGameLoaded())
    {
        Agent::EmuThread::Get().Run<bool>([fields] { return SetPicker(0, fields); }, 300ms);
    }
    Agent::EmuThread::Get().Release();
}

void ElementSelector::AcquireOnEmuThread()
{
    std::lock_guard lock(m_mutex);
    AddUser();
}

void ElementSelector::ReleaseOnEmuThread(bool callPlugin)
{
    uint32_t fields = 0;
    {
        std::lock_guard lock(m_mutex);
        if (m_users <= m_tickUsers)
        {
            return;
        }
        fields = RemoveUser();
    }
    if (fields != 0 && callPlugin && IsGameLoaded())
    {
        SetPicker(0, fields);
    }
}

void ElementSelector::SetMenuActive(bool active)
{
    std::lock_guard lock(m_mutex);
    m_menuActive = active;
}

void ElementSelector::AddUser()
{
    if (++m_users == 1)
    {
        // the users show the picker and the notices
        m_commands.push_back([] { return SetPicker(VRAGENT_PICKER_FRONTEND, VRAGENT_SET_FRONTEND); });
    }
}

uint32_t ElementSelector::RemoveUser()
{
    if (m_users == 0 || --m_users > 0)
    {
        return 0;
    }
    const bool turnedOn = m_turnedOn;
    m_turnedOn = false;
    m_commands.clear();
    return (m_menuActive ? 0u : VRAGENT_SET_FRONTEND) | (turnedOn ? VRAGENT_SET_ON : 0u);
}

void ElementSelector::ScheduleTick(uint64_t generation)
{
    Agent::EmuThread::Get().Queue([this, generation] {
        {
            std::lock_guard lock(m_mutex);
            if (generation != m_generation || m_users == 0)
            {
                return;
            }
        }
        Update();
        std::lock_guard lock(m_mutex);
        if (generation == m_generation && m_users > 0)
        {
            ScheduleTick(generation);
        }
    });
}

SelectorState ElementSelector::GetState() const
{
    std::lock_guard lock(m_mutex);
    SelectorState state = m_state;
    // without a game no tick refreshes it
    state.game = IsGameLoaded();
    if (!state.game)
    {
        state.picker = false;
        state.vr = false;
    }
    return state;
}

std::shared_ptr<const Thumbnail> ElementSelector::GetThumbnail(uint64_t texture)
{
    if (texture == 0)
    {
        return nullptr;
    }
    std::lock_guard lock(m_mutex);
    const auto found = m_thumbnails.find(texture);
    if (found != m_thumbnails.end())
    {
        return found->second;
    }
    if (m_noThumbnail.count(texture) == 0)
    {
        m_thumbnailsAsked.insert(texture);
    }
    return nullptr;
}

void ElementSelector::Post(std::function<bool()> command)
{
    std::lock_guard lock(m_mutex);
    m_commands.push_back(std::move(command));
}

void ElementSelector::Select(const vragent_signature& signature)
{
    Post([signature] { return SetPicker(VRAGENT_PICKER_SELECTION, VRAGENT_SET_SELECTION, &signature); });
}

void ElementSelector::ClearSelection()
{
    Post([] { return SetPicker(0, VRAGENT_SET_SELECTION); });
}

void ElementSelector::SetHighlightOn(bool on)
{
    {
        std::lock_guard lock(m_mutex);
        m_turnedOn = m_turnedOn || on;
    }
    Post([on] { return SetPicker(on ? VRAGENT_PICKER_ON : 0, VRAGENT_SET_ON); });
}

void ElementSelector::SetHighlight(int highlight)
{
    Post([highlight] { return SetPicker(0, VRAGENT_SET_HIGHLIGHT, nullptr, 0, highlight); });
}

void ElementSelector::SetShowAll(bool all)
{
    Post([all] { return SetPicker(all ? VRAGENT_PICKER_ALL : 0, VRAGENT_SET_ALL); });
}

void ElementSelector::SetMatch(int match)
{
    Post([match] { return SetPicker(0, VRAGENT_SET_MATCH, nullptr, match); });
}

void ElementSelector::SetRule(const vragent_signature& signature, int match, int placement, int depth)
{
    Post([signature, match, placement, depth] { return CoreAgentGfxSetUserRule(signature, match, placement, depth); });
}

void ElementSelector::SetGameSettings(int backgroundMode, float backgroundScale, float unitsPerMeter)
{
    Post([backgroundMode, backgroundScale, unitsPerMeter] {
        vragent_game_settings settings{};
        if (!CoreAgentGfxGetGameSettings(settings))
        {
            return false;
        }
        settings.background_mode = backgroundMode;
        settings.background_scale = std::clamp(backgroundScale, 1.0f, 8.0f);
        settings.units_per_meter = std::clamp(unitsPerMeter, 0.0f, 100000.0f);
        return CoreAgentGfxSetGameSettings(settings);
    });
}

void ElementSelector::SetGameSettings(const vragent_game_settings& wanted)
{
    Post([wanted] {
        vragent_game_settings settings{};
        if (!CoreAgentGfxGetGameSettings(settings))
        {
            return false;
        }
        settings.background_mode = wanted.background_mode;
        settings.background_scale = std::clamp(wanted.background_scale, 1.0f, 8.0f);
        settings.units_per_meter = std::clamp(wanted.units_per_meter, 0.0f, 100000.0f);
        settings.flat_mode = std::clamp(wanted.flat_mode, -1, 2);
        settings.have_camera_height = wanted.have_camera_height;
        settings.camera_height = std::clamp(wanted.camera_height, -10.0f, 10.0f);
        settings.have_camera_forward = wanted.have_camera_forward;
        settings.camera_forward = std::clamp(wanted.camera_forward, -10.0f, 10.0f);
        return CoreAgentGfxSetGameSettings(settings);
    });
}

void ElementSelector::Pick(int eye, float u, float v)
{
    Post([this, eye, u, v] {
        m_pickSteps = 0;
        if (CoreAgentGfxPick(eye, std::clamp(u, 0.0f, 1.0f), std::clamp(v, 0.0f, 1.0f)) < 0)
        {
            return false;
        }
        // paused: the frame that draws the pick's picture
        if (CoreIsEmulationPaused())
        {
            m_pickSteps = 1;
            m_pickStepped = std::chrono::steady_clock::now();
            CoreAdvanceFrame();
        }
        return true;
    });
}

void ElementSelector::RequestPicture()
{
    {
        std::lock_guard lock(m_mutex);
        m_state.pictureBusy = true;
    }
    Post([this] {
        CoreAgentVRInfo info;
        if (!CoreAgentGetVRInfo(info) || !CoreAgentSetEyeCapture(2))
        {
            std::lock_guard lock(m_mutex);
            m_state.pictureBusy = false;
            return false;
        }
        m_pictureWaiting = true;
        m_pictureBaseline = info.captured;
        m_pictureSince = std::chrono::steady_clock::now();
        m_pictureSteps = 0;
        return true;
    });
}

void ElementSelector::Update()
{
    std::vector<std::function<bool()>> commands;
    {
        std::lock_guard lock(m_mutex);
        commands.swap(m_commands);
    }
    std::string error;
    for (const std::function<bool()>& command : commands)
    {
        if (!command())
        {
            error = CoreGetError();
        }
    }
    if (!commands.empty())
    {
        std::lock_guard lock(m_mutex);
        m_state.error = error;
    }

    const auto now = std::chrono::steady_clock::now();
    bool asked = false;
    {
        std::lock_guard lock(m_mutex);
        asked = !m_thumbnailsAsked.empty();
    }
    if (commands.empty() && !asked && !m_pictureWaiting && now - m_lastRefresh < 100ms)
    {
        return;
    }
    m_lastRefresh = now;
    Refresh();
}

void ElementSelector::Refresh()
{
    SelectorState state;
    state.game = IsGameLoaded();
    CoreAgentVRInfo vrInfo;
    state.vr = state.game && CoreHasAgentVR() && CoreAgentGetVRInfo(vrInfo) && vrInfo.state >= 3 && vrInfo.state <= 5;
    state.picker = state.game && CoreHasAgentGfxPicker();

    std::vector<uint64_t> fetch;
    if (state.picker)
    {
        vragent_info info{};
        const bool haveInfo = CoreAgentGfxGetInfo(info);
        if (haveInfo)
        {
            state.rom = info.rom_name;
            state.rulesPath = info.rules_path;
        }
        // a game started since the last refresh (GLideN64 turned the picker off for it)
        const bool restarted = haveInfo && (info.game_frames < m_gameFrames || state.rom != m_rom);
        if (haveInfo)
        {
            m_gameFrames = info.game_frames;
        }
        if (state.rom != m_rom)
        {
            // another game: its textures
            m_rom = state.rom;
            std::lock_guard lock(m_mutex);
            m_thumbnails.clear();
            m_noThumbnail.clear();
            m_thumbnailsAsked.clear();
        }
        CoreAgentGfxGetElements(state.elements);
        if (CoreAgentGfxGetPicker(state.pickerState))
        {
            bool users = false;
            {
                std::lock_guard lock(m_mutex);
                users = m_users > 0;
            }
            if (users && (state.pickerState.flags & VRAGENT_PICKER_FRONTEND) == 0 &&
                SetPicker(VRAGENT_PICKER_FRONTEND, VRAGENT_SET_FRONTEND))
            {
                state.pickerState.flags |= VRAGENT_PICKER_FRONTEND;
            }
            const bool on = (state.pickerState.flags & VRAGENT_PICKER_ON) != 0;
            if (users && restarted && m_highlightWasOn && !on && SetPicker(VRAGENT_PICKER_ON, VRAGENT_SET_ON))
            {
                state.pickerState.flags |= VRAGENT_PICKER_ON;
            }
            else
            {
                m_highlightWasOn = on;
            }
        }
        state.haveSettings = CoreAgentGfxGetGameSettings(state.settings);

        std::vector<vragent_pick_draw> draws;
        if (CoreAgentGfxGetPick(state.pick, draws) && state.pick.state != VRAGENT_PICK_NONE)
        {
            state.havePick = true;
            // one per element, the top draw of each
            for (const vragent_pick_draw& draw : draws)
            {
                const bool seen = std::any_of(state.pickDraws.begin(), state.pickDraws.end(),
                                              [&draw](const vragent_pick_draw& other) {
                                                  return SameSignature(other.signature, draw.signature);
                                              });
                if (!seen)
                {
                    state.pickDraws.push_back(draw);
                }
            }
            // still paused before the pick's picture: another frame
            if (state.pick.state == VRAGENT_PICK_WAITING && m_pickSteps > 0 && m_pickSteps < MAX_STEPS &&
                CoreIsEmulationPaused() && std::chrono::steady_clock::now() - m_pickStepped > 150ms)
            {
                ++m_pickSteps;
                m_pickStepped = std::chrono::steady_clock::now();
                CoreAdvanceFrame();
            }
        }

        std::lock_guard lock(m_mutex);
        for (uint64_t texture : m_thumbnailsAsked)
        {
            if (fetch.size() >= THUMBNAILS_PER_TICK)
            {
                break;
            }
            fetch.push_back(texture);
        }
        for (uint64_t texture : fetch)
        {
            m_thumbnailsAsked.erase(texture);
        }
    }

    // thumbnails, outside the lock (the GPU reads)
    std::vector<std::pair<uint64_t, std::shared_ptr<const Thumbnail>>> fetched;
    for (uint64_t texture : fetch)
    {
        vragent_texture info{};
        auto thumbnail = std::make_shared<Thumbnail>();
        if (CoreAgentGfxGetTexture(texture, THUMBNAIL_SIZE, info, thumbnail->rgba))
        {
            thumbnail->width = info.width;
            thumbnail->height = info.height;
            thumbnail->textureWidth = info.texture_width;
            thumbnail->textureHeight = info.texture_height;
            fetched.emplace_back(texture, std::move(thumbnail));
        }
        else
        {
            fetched.emplace_back(texture, nullptr);
        }
    }

    // the eye picture asked for
    std::shared_ptr<const EyePicture> picture;
    bool pictureFailed = false;
    if (m_pictureWaiting)
    {
        CoreAgentVRInfo info;
        const auto now = std::chrono::steady_clock::now();
        if (CoreAgentGetVRInfo(info) && info.captured > m_pictureBaseline)
        {
            CoreAgentEyePicture eye;
            if (CoreAgentReadEye(0, eye, 1280) && eye.width > 0 && eye.height > 0)
            {
                auto read = std::make_shared<EyePicture>();
                read->rgb = std::move(eye.rgb);
                read->width = eye.width;
                read->height = eye.height;
                picture = read;
            }
            else
            {
                pictureFailed = true;
            }
            m_pictureWaiting = false;
        }
        else if (now - m_pictureSince > 3s)
        {
            pictureFailed = true;
            m_pictureWaiting = false;
        }
        else if (CoreIsEmulationPaused() && m_pictureSteps < MAX_STEPS && now - m_pictureStepped > 150ms)
        {
            ++m_pictureSteps;
            m_pictureStepped = now;
            CoreAdvanceFrame();
        }
    }

    std::lock_guard lock(m_mutex);
    for (auto& [texture, thumbnail] : fetched)
    {
        if (thumbnail != nullptr)
        {
            m_thumbnails[texture] = std::move(thumbnail);
        }
        else
        {
            m_noThumbnail.insert(texture);
        }
    }
    state.error = m_state.error;
    state.picture = picture != nullptr ? picture : m_state.picture;
    state.pictureBusy = m_pictureWaiting || (m_state.pictureBusy && picture == nullptr && !pictureFailed &&
                                             !m_commands.empty());
    if (pictureFailed)
    {
        state.error = "No picture of the left eye: the headset must show the game.";
    }
    state.revision = m_state.revision + 1;
    m_state = std::move(state);
}
} // namespace VR
