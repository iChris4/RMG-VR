/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "VRMenu.hpp"
#include "VRMenuWidgets.hpp"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>

#include <string>

#include <QCoreApplication>
#include <QMetaObject>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>

#include <backends/imgui_impl_opengl3.h>
#include <imgui.h>

#include <RMG-Core/Callback.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/RomHeader.hpp>
#include <RMG-Core/RomSettings.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/SpeedLimiter.hpp>

#ifndef GL_FRAMEBUFFER_SRGB
#define GL_FRAMEBUFFER_SRGB 0x8DB9
#endif

using namespace std::chrono_literals;

namespace VR
{
namespace
{
constexpr float CANVAS_WIDTH = static_cast<float>(CORE_VR_MENU_CANVAS_WIDTH);
constexpr float CANVAS_HEIGHT = static_cast<float>(CORE_VR_MENU_CANVAS_HEIGHT);
constexpr float IMAGE_WIDTH = static_cast<float>(CORE_VR_MENU_IMAGE_WIDTH);
constexpr float IMAGE_HEIGHT = static_cast<float>(CORE_VR_MENU_IMAGE_HEIGHT);
constexpr float STRIP_WIDTH = static_cast<float>(CORE_VR_MENU_STRIP_WIDTH);
constexpr float RING_SIZE = static_cast<float>(CORE_VR_MENU_RING_SIZE);
constexpr float TOAST_WIDTH = static_cast<float>(CORE_VR_MENU_TOAST_WIDTH);
constexpr float TOAST_HEIGHT = static_cast<float>(CORE_VR_MENU_TOAST_HEIGHT);

constexpr float FONT_SIZE = 28.0f;
constexpr float TITLE_FONT_SIZE = 38.0f;
constexpr float TOAST_FONT_SIZE = 34.0f;
constexpr float ROW_THUMBNAIL = 64.0f;
constexpr float SELECTED_THUMBNAIL = 176.0f;

// how often the video plugin's picker is polled for the numpad key and its notices
constexpr auto POLL_INTERVAL = 100ms;
// how long an edit wins over the state, until the emulation thread has it (settings written on the
// UI thread take longer to reach the video plugin)
constexpr auto EDIT_GRACE = 700ms;
constexpr auto SETTINGS_GRACE = 1500ms;    // the video plugin reads the game's config section every second
constexpr auto CONFIG_SAVE_DELAY = 1000ms; // after the last change of the game's mode or camera
// how long an element gone from the frame keeps its row
constexpr auto ROW_HOLD = 3s;
constexpr auto STATUS_TIME = 4s;
constexpr uint32_t NOTICE_MIN_MS = 1500;
constexpr size_t MAX_THUMBNAILS = 400;

void LogWarning(const char* format, ...)
{
    char text[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    CoreAddCallbackMessage(CoreDebugMessageType::Warning, text);
}

constexpr ImU32 POINTER_COLORS[2] = {IM_COL32(255, 170, 35, 255), IM_COL32(35, 210, 255, 255)};
constexpr ImVec4 PICK_COLOR{1.0f, 0.45f, 0.85f, 1.0f};
constexpr ImVec4 ERROR_COLOR{1.0f, 0.45f, 0.45f, 1.0f};

// the game settings written on the UI thread
enum GameSetting
{
    SettingMode,
    SettingCameraHeight,
    SettingCameraForward,
};

std::string Format(const char* format, ...)
{
    char buffer[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return buffer;
}

bool SameSignature(const vragent_signature& a, const vragent_signature& b)
{
    return a.kind == b.kind && a.after_3d == b.after_3d && a.texture == b.texture && a.combiner == b.combiner;
}

const char* KindName(int kind)
{
    switch (kind)
    {
    case VRAGENT_KIND_SCENE:
        return "3D scene";
    case VRAGENT_KIND_INSET:
        return "3D inset";
    case VRAGENT_KIND_FLAT:
        return "Flat triangles";
    case VRAGENT_KIND_TEXRECT:
        return "Texture rectangle";
    case VRAGENT_KIND_FILLRECT:
        return "Fill rectangle";
    default:
        return "Unknown";
    }
}

const char* PlacementName(int placement)
{
    switch (placement)
    {
    case VRAGENT_PLACE_AUTO:
        return "Auto";
    case VRAGENT_PLACE_SCENE:
        return "3D in the world";
    case VRAGENT_PLACE_SCREEN:
        return "Screen";
    case VRAGENT_PLACE_BACKGROUND:
        return "Background";
    case VRAGENT_PLACE_WHOLE_VIEW:
        return "Whole view";
    case VRAGENT_PLACE_HIDDEN:
        return "Hidden";
    case VRAGENT_PLACE_BACKDROP:
        return "Backdrop";
    default:
        return "?";
    }
}

const char* DrawnText(const vragent_signature& signature)
{
    // a 3D scene draw is the 3D itself: GLideN64 always counts it after the 3D
    if (signature.kind == VRAGENT_KIND_SCENE)
    {
        return "in the 3D";
    }
    return signature.after_3d != 0 ? "after the 3D" : "before the 3D";
}

std::string FormatName(uint32_t format, uint32_t bits)
{
    static const char* const names[] = {"RGBA", "YUV", "CI", "IA", "I"};
    const std::string name = format < 5 ? names[format] : std::to_string(format);
    return name + std::to_string(4u << std::min(bits, 3u));
}

std::string TextureText(const vragent_signature& signature, const vragent_element* element)
{
    if (signature.kind == VRAGENT_KIND_FILLRECT)
    {
        return Format("fill colour %08X", static_cast<unsigned int>(signature.combiner & 0xFFFFFFFFu));
    }
    if (signature.texture == 0)
    {
        return "no texture";
    }
    if (element == nullptr)
    {
        return Format("texture %016llX", static_cast<unsigned long long>(signature.texture));
    }
    if (element->tex_frame_buffer != 0)
    {
        return "a frame buffer the game drew";
    }
    return Format("%u×%u %s", element->tex_width, element->tex_height,
                  FormatName(element->tex_format, element->tex_bits).c_str());
}

std::string AreaText(const float bounds[4])
{
    return Format("%.0f, %.0f to %.0f, %.0f  (%.0f×%.0f)", bounds[0], bounds[1], bounds[2], bounds[3],
                  bounds[2] - bounds[0], bounds[3] - bounds[1]);
}

std::string RuleText(const vragent_element& element)
{
    if (element.rule == VRAGENT_PLACE_AUTO)
    {
        return std::string();
    }
    std::string text = PlacementName(element.rule);
    if (element.rule_exact == 0)
    {
        text += " (a broader rule)";
    }
    if (element.rule_session != 0)
    {
        text += " (unsaved)";
    }
    return text;
}

const vragent_element* FindElement(const SelectorState& state, const vragent_signature& signature)
{
    for (const vragent_element& element : state.elements)
    {
        if (SameSignature(element.signature, signature))
        {
            return &element;
        }
    }
    return nullptr;
}

// Makes a context current for the scope and puts the previous one back: the OSD's context is the
// global one, on the same thread
class ScopedImGuiContext
{
  public:
    explicit ScopedImGuiContext(ImGuiContext* context) : m_previous(ImGui::GetCurrentContext())
    {
        ImGui::SetCurrentContext(context);
    }
    ~ScopedImGuiContext()
    {
        ImGui::SetCurrentContext(m_previous);
    }
    ScopedImGuiContext(const ScopedImGuiContext&) = delete;
    ScopedImGuiContext& operator=(const ScopedImGuiContext&) = delete;

  private:
    ImGuiContext* m_previous;
};

// The GL state the menu changes besides what ImGui's backend puts back itself: the video plugin
// keeps a cache of its state, which must stay true
struct SavedGL
{
    GLint drawFramebuffer = 0;
    GLint readFramebuffer = 0;
    GLint unpackBuffer = 0;
    GLint unpackAlignment = 4;
    GLint unpackRowLength = 0;
    GLint unpackSkipRows = 0;
    GLint unpackSkipPixels = 0;
    GLint activeTexture = GL_TEXTURE0;
    GLint texture2D = 0;
    GLboolean colorMask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    GLfloat clearColor[4] = {};
    GLboolean scissorTest = GL_FALSE;
    GLboolean srgb = GL_FALSE;

    void Save(QOpenGLExtraFunctions* gl)
    {
        gl->glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer);
        gl->glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
        gl->glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer);
        gl->glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpackAlignment);
        gl->glGetIntegerv(GL_UNPACK_ROW_LENGTH, &unpackRowLength);
        gl->glGetIntegerv(GL_UNPACK_SKIP_ROWS, &unpackSkipRows);
        gl->glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &unpackSkipPixels);
        gl->glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
        gl->glActiveTexture(GL_TEXTURE0);
        gl->glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture2D);
        gl->glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
        gl->glGetFloatv(GL_COLOR_CLEAR_VALUE, clearColor);
        scissorTest = gl->glIsEnabled(GL_SCISSOR_TEST);
        srgb = gl->glIsEnabled(GL_FRAMEBUFFER_SRGB);
        // what the menu's uploads need: no unpack buffer and tight rows
        gl->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        gl->glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        gl->glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    }

    void Restore(QOpenGLExtraFunctions* gl)
    {
        gl->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(drawFramebuffer));
        gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(readFramebuffer));
        gl->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(unpackBuffer));
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, unpackAlignment);
        gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, unpackRowLength);
        gl->glPixelStorei(GL_UNPACK_SKIP_ROWS, unpackSkipRows);
        gl->glPixelStorei(GL_UNPACK_SKIP_PIXELS, unpackSkipPixels);
        gl->glActiveTexture(GL_TEXTURE0);
        gl->glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture2D));
        gl->glActiveTexture(static_cast<GLenum>(activeTexture));
        gl->glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
        gl->glClearColor(clearColor[0], clearColor[1], clearColor[2], clearColor[3]);
        if (scissorTest)
        {
            gl->glEnable(GL_SCISSOR_TEST);
        }
        else
        {
            gl->glDisable(GL_SCISSOR_TEST);
        }
        if (srgb)
        {
            gl->glEnable(GL_FRAMEBUFFER_SRGB);
        }
        else
        {
            gl->glDisable(GL_FRAMEBUFFER_SRGB);
        }
    }
};

// The laser beams' strips beside the canvas: a white core with a coloured glow toward the edges,
// the far end (the top) fading out (DolphinXR's VRLaser)
void DrawStrips(ImDrawList* list)
{
    const ImU32 glow[2] = {IM_COL32(70, 200, 255, 70), IM_COL32(255, 60, 215, 90)};
    const ImU32 core[2] = {IM_COL32(225, 245, 255, 255), IM_COL32(255, 215, 245, 255)};
    const ImU32 clear = IM_COL32(0, 0, 0, 0);
    const float fadeEnd = CANVAS_HEIGHT * 0.3f;
    for (int style = 0; style < 2; style++)
    {
        const float left = CANVAS_WIDTH + static_cast<float>(style) * STRIP_WIDTH;
        const float mid = left + STRIP_WIDTH * 0.5f;
        const float right = left + STRIP_WIDTH;
        list->AddRectFilledMultiColor({left, fadeEnd}, {mid, CANVAS_HEIGHT}, glow[style], core[style], core[style],
                                      glow[style]);
        list->AddRectFilledMultiColor({mid, fadeEnd}, {right, CANVAS_HEIGHT}, core[style], glow[style], glow[style],
                                      core[style]);
        list->AddRectFilledMultiColor({left, 0.0f}, {mid, fadeEnd}, clear, clear, core[style], glow[style]);
        list->AddRectFilledMultiColor({mid, 0.0f}, {right, fadeEnd}, clear, clear, glow[style], core[style]);
    }
}

// The pick's ring at the top of its square, beside the strips
void DrawRing(ImDrawList* list)
{
    const ImVec2 centre{CANVAS_WIDTH + 2.0f * STRIP_WIDTH + RING_SIZE * 0.5f, RING_SIZE * 0.5f};
    list->AddCircle(centre, RING_SIZE * 0.34f, IM_COL32(255, 60, 215, 80), 48, 14.0f);
    list->AddCircle(centre, RING_SIZE * 0.34f, IM_COL32(255, 215, 245, 255), 48, 5.0f);
}
} // namespace

std::atomic<uint32_t> Menu::s_saves{0};
std::atomic<uint32_t> Menu::s_loads{0};
std::atomic<int> Menu::s_saveResult{0};
std::atomic<int> Menu::s_loadResult{0};
std::atomic<uint32_t> Menu::s_screenshots{0};

Menu& Menu::Get()
{
    static Menu menu;
    return menu;
}

void Menu::SetHostActions(HostActions actions)
{
    m_host = std::move(actions);
}

bool Menu::RequestTab(const std::string& name)
{
    static const std::pair<const char*, Tab> tabs[] = {
        {"main", Tab::Main},           {"vr", Tab::Settings},          {"graphics", Tab::Graphics},
        {"elements", Tab::Elements},   {"controllers", Tab::Controllers}, {"savestates", Tab::Savestates},
    };
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto& [tabName, tab] : tabs)
    {
        if (lower == tabName)
        {
            m_tabRequest = static_cast<int>(tab);
            return true;
        }
    }
    return false;
}

void Menu::OnCoreStateChanged(CoreStateCallbackType type, int value)
{
    switch (type)
    {
    case CoreStateCallbackType::SaveStateSaved:
        s_saveResult = value;
        ++s_saves;
        break;
    case CoreStateCallbackType::SaveStateLoaded:
        s_loadResult = value;
        ++s_loads;
        break;
    case CoreStateCallbackType::ScreenshotCaptured:
        ++s_screenshots;
        break;
    default:
        break;
    }
}

void Menu::Register()
{
    if (m_registered || !CoreHasVRMenu())
    {
        return;
    }
    m_registered = CoreVRMenuSetCallback(&Menu::Callback, this);
}

void Menu::Unregister()
{
    if (!m_registered)
    {
        return;
    }
    CoreVRMenuSetCallback(nullptr, nullptr);
    m_registered = false;
}

void Menu::Callback(void* context, const CoreVRMenuFrame& frame)
{
    // called from the core's C code: nothing may unwind through it
    // an exception is logged once (in a row): it would come back every frame
    static std::string last;
    std::string error;
    try
    {
        static_cast<Menu*>(context)->OnFrame(frame);
        return;
    }
    catch (const std::exception& exception)
    {
        error = exception.what();
    }
    catch (...)
    {
        error = "an unknown exception";
    }
    if (error != last)
    {
        last = error;
        LogWarning("VR menu: %s; this frame of the menu is not drawn", error.c_str());
    }
}

// ---------------------------------------------------------------- frames

void Menu::OnFrame(const CoreVRMenuFrame& frame)
{
    if (frame.sessionEnd)
    {
        EndSession();
        return;
    }
    if (!m_session)
    {
        BeginSession();
    }

    const auto now = std::chrono::steady_clock::now();
    if (now - m_lastPoll >= POLL_INTERVAL)
    {
        m_lastPoll = now;
        PollPlugin();
    }
    if (m_configSaveDue && now - m_configEdited >= CONFIG_SAVE_DELAY)
    {
        SaveConfig();
    }
    if (const int tab = m_tabRequest.exchange(0); tab != 0)
    {
        m_requestTab = static_cast<Tab>(tab);
    }
    m_haveInputs = frame.haveInputs;
    m_inputs = frame.inputs;
    TakeControls();
    TakeStateFiles();
    UpdateStateJob();
    UpdateGraphics();
    if (m_capturePhase != CapturePhase::Off)
    {
        UpdateCapture(frame);
    }
    if (const uint32_t screenshots = s_screenshots; screenshots != m_seenScreenshots)
    {
        m_seenScreenshots = screenshots;
        ShowResult("Screenshot saved");
    }

    if (frame.open && (!m_open || frame.openSerial != m_openSerial))
    {
        if (m_open)
        {
            OnClose();
        }
        OnOpen(frame);
    }
    else if (!frame.open && m_open)
    {
        OnClose();
    }
    m_pickArmed = frame.pickArmed;

    if (m_open)
    {
        m_paused = CoreIsEmulationPaused();
        m_speedLimited = CoreIsSpeedLimiterEnabled();
        ElementSelector& selector = ElementSelector::Get();
        selector.Update();
        const std::string error = m_state.error;
        m_state = selector.GetState();
        if (!m_state.error.empty() && m_state.error != error)
        {
            SetStatus(m_state.error);
        }
        TakePicks(frame);
        UpdateRows();
        TrackSelection();
    }

    if (frame.texture != 0 && !m_failed)
    {
        Draw(frame);
    }
}

void Menu::BeginSession()
{
    m_session = true;
    m_failed = false;
    m_pluginSeen = false;
    m_lastPoll = {};
    ElementSelector::Get().SetMenuActive(true);

    // the game's own settings section, for its flat mode and camera
    m_gameSection.clear();
    m_gameTitle.clear();
    m_gameId.clear();
    CoreRomSettings settings;
    if (CoreGetCurrentRomSettings(settings))
    {
        m_gameSection = settings.MD5;
        m_gameTitle = settings.GoodName;
    }
    CoreRomHeader header;
    if (CoreGetCurrentRomHeader(header))
    {
        if (m_gameTitle.empty())
        {
            m_gameTitle = header.Name;
        }
        m_gameId = header.GameID;
        if (!header.Region.empty())
        {
            m_gameId += m_gameId.empty() ? header.Region : "  " + header.Region;
        }
    }
    m_seenScreenshots = s_screenshots;

    // the Graphics tab reads GLideN64's settings when it shows
    m_haveGraphics = false;
    m_graphics.clear();
    m_graphicsTarget = -1;
    m_graphicsWaiting = false;
    m_graphicsChange.clear();
    m_gammaDue = false;

    // the Controllers and Savestates tabs' settings and files
    m_haveControls = false;
    m_files = StateFiles();
    RequestControls();
    RequestStateFiles();
}

void Menu::EndSession()
{
    if (!m_session)
    {
        return;
    }
    // the video plugin is ending the VR session: it is not called back now
    if (m_open)
    {
        m_open = false;
        ElementSelector::Get().ReleaseOnEmuThread(false);
    }
    ElementSelector::Get().SetMenuActive(false);
    DestroyGL();
    SaveConfig();

    m_session = false;
    m_failed = false;
    m_pluginSeen = false;
    m_pickArmed = false;
    m_showPick = false;
    m_pickRequested = false;
    m_notice.clear();
    m_status.clear();
    m_rows.clear();
    m_rowsRevision = 0;
    m_haveSelection = false;
    m_haveSettings = false;
    m_state = SelectorState();
    m_lastFrameNs = 0;
    m_mouseDown = false;
    if (m_capturePhase != CapturePhase::Off)
    {
        m_capturePhase = CapturePhase::Off;
        m_captureRow = -1;
    }
    m_jobKind = StateJobKind::None;
    m_jobStep = StateStep::Idle;
    m_haveInputs = false;
    m_haveGraphics = false;
    m_graphics.clear();
    m_graphicsTarget = -1;
    m_graphicsWaiting = false;
    m_graphicsChange.clear();
    m_gammaDue = false;
}

// The video plugin's picker: the menu shows its notices (no text in the eyes), and its numpad key
// opens and closes the menu
void Menu::PollPlugin()
{
    if (!CoreHasAgentGfxPicker())
    {
        m_pluginSeen = false;
        return;
    }
    vragent_picker picker{};
    if (!CoreAgentGfxGetPicker(picker))
    {
        return;
    }
    if ((picker.flags & VRAGENT_PICKER_FRONTEND) == 0)
    {
        vragent_picker frontend{};
        frontend.size = sizeof(frontend);
        frontend.flags = VRAGENT_PICKER_FRONTEND;
        CoreAgentGfxSetPicker(frontend, VRAGENT_SET_FRONTEND);
    }
    if (!m_pluginSeen)
    {
        m_pluginSeen = true;
        m_openRequests = picker.open_requests;
        m_noticeSerial = picker.notice_serial;
        return;
    }
    if (picker.open_requests != m_openRequests)
    {
        // the key turns the picker on or off: the menu follows
        m_openRequests = picker.open_requests;
        const bool on = (picker.flags & VRAGENT_PICKER_ON) != 0;
        CoreVRMenuSetOpen(on);
        if (on)
        {
            m_requestTab = Tab::Elements;
        }
    }
    if (picker.notice_serial != m_noticeSerial)
    {
        m_noticeSerial = picker.notice_serial;
        picker.notice[sizeof(picker.notice) - 1] = '\0';
        ShowNotice(picker.notice, picker.notice_ms);
    }
}

void Menu::ShowNotice(const std::string& text, uint32_t milliseconds)
{
    if (text.empty())
    {
        return;
    }
    const uint32_t ms = std::max(milliseconds, NOTICE_MIN_MS);
    m_notice = text;
    m_noticeUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    // the toast shows it while the menu is closed, the footer while it is open
    CoreVRMenuShowToast(ms);
}

void Menu::SetStatus(const std::string& text)
{
    m_status = text;
    m_statusUntil = std::chrono::steady_clock::now() + STATUS_TIME;
}

void Menu::OnOpen(const CoreVRMenuFrame& frame)
{
    m_open = true;
    m_openSerial = frame.openSerial;
    // presses and scrolling from before the menu opened are not menu input
    for (int hand = 0; hand < 2; hand++)
    {
        m_seenPresses[hand] = frame.hand[hand].presses;
        m_seenReleases[hand] = frame.hand[hand].releases;
        m_seenWheel[hand] = frame.hand[hand].wheel;
    }
    m_activeHand = 1;
    m_resetMouse = true;
    m_seenPicks = frame.picks;
    m_showPick = false;
    m_pickRequested = false;
    MenuWidgets::ResetConfirm();
    m_paused = CoreIsEmulationPaused();
    m_speedLimited = CoreIsSpeedLimiterEnabled();
    RequestControls();
    RequestStateFiles();

    // the picked element shows in the headset while the menu is open
    ElementSelector& selector = ElementSelector::Get();
    selector.AcquireOnEmuThread();
    selector.SetHighlightOn(true);
    m_state = selector.GetState();
    m_rowsRevision = 0;
    CoreAddCallbackMessage(CoreDebugMessageType::Info, "VR menu opened");
}

void Menu::OnClose()
{
    m_open = false;
    if (m_pickArmed)
    {
        CoreVRMenuSetPick(false);
        m_pickArmed = false;
    }
    m_showPick = false;
    m_pickRequested = false;
    if (m_capturePhase != CapturePhase::Off)
    {
        EndCapture("");
    }
    MenuWidgets::ResetConfirm();
    SaveConfig();
    FlushGamma();
    // the highlight the menu turned on goes off (unless the VR Elements window shows it)
    ElementSelector::Get().ReleaseOnEmuThread();
    CoreAddCallbackMessage(CoreDebugMessageType::Info, "VR menu closed");
}

// A laser pick on the game: the elements under the point, from the video plugin
void Menu::TakePicks(const CoreVRMenuFrame& frame)
{
    if (frame.picks == m_seenPicks)
    {
        return;
    }
    m_seenPicks = frame.picks;
    if (!frame.pickInPicture)
    {
        SetStatus("The pick missed the game's picture: point at the game.");
        return;
    }
    m_statusUntil = std::chrono::steady_clock::now(); // the hint to point at the game is done
    m_pickBaseline = m_state.havePick ? m_state.pick.id : 0;
    m_pickRequested = true;
    m_showPick = true;
    ElementSelector::Get().Pick(0, frame.pickU, frame.pickV);
}

// The rows stay where they are while the game runs (animated sprites change their element every
// few frames): an element new in the frame goes after the one drawn before it, and one gone from
// the frame stays, greyed, for ROW_HOLD before its row goes (as in the VR Elements window)
void Menu::UpdateRows()
{
    if (m_state.revision == m_rowsRevision)
    {
        return;
    }
    m_rowsRevision = m_state.revision;

    const auto now = std::chrono::steady_clock::now();
    const bool all = now - m_optionsEdited < EDIT_GRACE ? m_editedAll
                                                         : (m_state.pickerState.flags & VRAGENT_PICKER_ALL) != 0;
    std::vector<const vragent_element*> frame;
    for (const vragent_element& element : m_state.elements)
    {
        if (all || element.signature.kind != VRAGENT_KIND_SCENE)
        {
            frame.push_back(&element);
        }
    }

    std::vector<bool> placed(frame.size(), false);
    for (Row& row : m_rows)
    {
        row.present = false;
        for (size_t i = 0; i < frame.size(); i++)
        {
            if (!placed[i] && SameSignature(frame[i]->signature, row.element.signature))
            {
                row.element = *frame[i];
                row.present = true;
                row.lastSeen = now;
                placed[i] = true;
                break;
            }
        }
    }
    m_rows.erase(std::remove_if(m_rows.begin(), m_rows.end(),
                                [this, all, now](const Row& row) {
                                    if (row.present)
                                    {
                                        return false;
                                    }
                                    const bool selected =
                                        m_haveSelection && SameSignature(row.element.signature, m_selected);
                                    return (!all && row.element.signature.kind == VRAGENT_KIND_SCENE) ||
                                           (!selected && now - row.lastSeen > ROW_HOLD);
                                }),
                 m_rows.end());
    for (size_t i = 0; i < frame.size(); i++)
    {
        if (placed[i])
        {
            continue;
        }
        // after the row of the nearest element drawn before it
        size_t at = 0;
        for (size_t previous = i; previous-- > 0;)
        {
            const auto found = std::find_if(m_rows.begin(), m_rows.end(), [&](const Row& row) {
                return SameSignature(row.element.signature, frame[previous]->signature);
            });
            if (found != m_rows.end())
            {
                at = static_cast<size_t>(found - m_rows.begin()) + 1;
                break;
            }
        }
        m_rows.insert(m_rows.begin() + static_cast<std::ptrdiff_t>(at), Row{*frame[i], true, now});
    }
}

// The selection follows the video plugin's (the numpad keys change it too), but not right after
// the menu changed it
void Menu::TrackSelection()
{
    if (std::chrono::steady_clock::now() - m_selectionEdited < EDIT_GRACE)
    {
        return;
    }
    m_haveSelection = (m_state.pickerState.flags & VRAGENT_PICKER_SELECTION) != 0;
    if (m_haveSelection)
    {
        m_selected = m_state.pickerState.selected;
    }
}

// ---------------------------------------------------------------- drawing

void Menu::Draw(const CoreVRMenuFrame& frame)
{
    QOpenGLContext* context = QOpenGLContext::currentContext();
    if (context == nullptr)
    {
        m_failed = true;
        CoreAddCallbackMessage(CoreDebugMessageType::Warning, "VR menu: no GL context is current; the menu is not drawn");
        return;
    }
    m_gl = context->extraFunctions();

    SavedGL saved;
    saved.Save(m_gl);
    {
        ScopedImGuiContext scope(nullptr);
        if (CreateContext())
        {
            ImGui::SetCurrentContext(m_context);
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = {IMAGE_WIDTH, IMAGE_HEIGHT};
            io.DeltaTime = m_lastFrameNs == 0 ? 1.0f / 90.0f
                                              : std::clamp(static_cast<float>(frame.timeNs - m_lastFrameNs) / 1e9f,
                                                           1.0f / 240.0f, 0.25f);
            m_lastFrameNs = frame.timeNs;
            if (frame.open)
            {
                FeedInput(frame);
            }
            else
            {
                if (m_mouseDown)
                {
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                    m_mouseDown = false;
                }
                io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            }

            ImGui_ImplOpenGL3_NewFrame();
            ImGui::NewFrame();
            if (frame.open)
            {
                DrawPanel(frame);
                DrawPointers(frame);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsAnyItemHovered())
                {
                    CoreVRMenuPulse(m_activeHand, 0.3f, 15);
                }
            }
            else
            {
                DrawToast();
            }
            ImGui::Render();

            // into the core's image, cleared to transparent: ImGui's blending over it gives the
            // premultiplied colours the layer wants, written as they are (no sRGB encoding)
            if (m_framebuffer == 0)
            {
                m_gl->glGenFramebuffers(1, &m_framebuffer);
            }
            m_gl->glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
            m_gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, frame.texture, 0);
            const GLenum status = m_gl->glCheckFramebufferStatus(GL_FRAMEBUFFER);
            if (status == GL_FRAMEBUFFER_COMPLETE)
            {
                m_gl->glDisable(GL_SCISSOR_TEST);
                m_gl->glDisable(GL_FRAMEBUFFER_SRGB);
                m_gl->glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                m_gl->glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                m_gl->glClear(GL_COLOR_BUFFER_BIT);
                ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            }
            else
            {
                m_failed = true;
                LogWarning("VR menu: the panel image (GL texture %u) can't be drawn into (framebuffer status 0x%x); "
                           "the menu is not drawn",
                           frame.texture, status);
            }
            m_gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        }
    }
    saved.Restore(m_gl);
}

bool Menu::CreateContext()
{
    if (m_context != nullptr)
    {
        return true;
    }

    IMGUI_CHECKVERSION();
    m_context = ImGui::CreateContext();
    if (m_context == nullptr)
    {
        m_failed = true;
        return false;
    }
    ImGui::SetCurrentContext(m_context);

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.DisplaySize = {IMAGE_WIDTH, IMAGE_HEIGHT};
    // a laser pointer wobbles: generous before a press turns into a drag
    io.MouseDragThreshold = 12.0f;

    // the font GLideN64 draws its text with
    const std::filesystem::path fontPath = CoreGetSharedDataDirectory() / "font.ttf";
    std::error_code error;
    if (std::filesystem::exists(fontPath, error))
    {
        const std::string path = fontPath.string();
        m_font = io.Fonts->AddFontFromFileTTF(path.c_str(), FONT_SIZE);
        m_titleFont = io.Fonts->AddFontFromFileTTF(path.c_str(), TITLE_FONT_SIZE);
        m_toastFont = io.Fonts->AddFontFromFileTTF(path.c_str(), TOAST_FONT_SIZE);
    }
    if (m_font == nullptr || m_titleFont == nullptr || m_toastFont == nullptr)
    {
        io.Fonts->Clear();
        ImFontConfig config;
        config.SizePixels = FONT_SIZE;
        m_font = io.Fonts->AddFontDefault(&config);
        config.SizePixels = TITLE_FONT_SIZE;
        m_titleFont = io.Fonts->AddFontDefault(&config);
        config.SizePixels = TOAST_FONT_SIZE;
        m_toastFont = io.Fonts->AddFontDefault(&config);
    }
    io.FontDefault = m_font;

    // DolphinXR's VR menu style
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsDark(&style);
    style.ScaleAllSizes(2.0f);
    style.WindowPadding = {24.0f, 20.0f};
    style.FramePadding = {16.0f, 10.0f};
    style.ItemSpacing = {16.0f, 14.0f};
    style.ItemInnerSpacing = {12.0f, 10.0f};
    style.FrameRounding = 10.0f;
    style.GrabRounding = 10.0f;
    style.GrabMinSize = 34.0f;
    style.TabRounding = 10.0f;
    style.ScrollbarSize = 30.0f;
    style.ScrollbarRounding = 12.0f;
    style.WindowRounding = 16.0f;
    style.ChildRounding = 10.0f;
    style.Colors[ImGuiCol_WindowBg] = {0.035f, 0.045f, 0.06f, 1.0f};
    style.Colors[ImGuiCol_PopupBg] = {0.06f, 0.07f, 0.09f, 1.0f};
    // popups and tooltips stay on the canvas, off the strips beside it
    style.DisplaySafeAreaPadding.x = IMAGE_WIDTH - CANVAS_WIDTH + 4.0f;

    if (!ImGui_ImplOpenGL3_Init())
    {
        ImGui::DestroyContext(m_context);
        m_context = nullptr;
        m_failed = true;
        CoreAddCallbackMessage(CoreDebugMessageType::Warning, "VR menu: ImGui's OpenGL renderer failed; the menu is not drawn");
        return false;
    }
    return true;
}

// With the video plugin's context current (the session ends while it is)
void Menu::DestroyGL()
{
    QOpenGLContext* context = QOpenGLContext::currentContext();
    QOpenGLExtraFunctions* gl = context != nullptr ? context->extraFunctions() : nullptr;
    if (m_context != nullptr)
    {
        {
            ScopedImGuiContext scope(m_context);
            if (gl != nullptr)
            {
                ImGui_ImplOpenGL3_Shutdown();
            }
        }
        ImGui::DestroyContext(m_context);
        m_context = nullptr;
        m_font = m_titleFont = m_toastFont = nullptr;
    }
    if (gl != nullptr)
    {
        for (const auto& [key, thumbnail] : m_thumbnails)
        {
            gl->glDeleteTextures(1, &thumbnail.name);
        }
        if (m_framebuffer != 0)
        {
            gl->glDeleteFramebuffers(1, &m_framebuffer);
        }
    }
    m_thumbnails.clear();
    m_thumbnailsRom.clear();
    m_framebuffer = 0;
    m_gl = nullptr;
}

// DolphinXR's FeedInput: the active hand's laser is the mouse; its presses and releases since the
// last frame are replayed in order, so that a click shorter than a frame still registers
void Menu::FeedInput(const CoreVRMenuFrame& frame)
{
    ImGuiIO& io = ImGui::GetIO();
    if (m_resetMouse)
    {
        if (m_mouseDown)
        {
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        }
        m_mouseDown = false;
        m_resetMouse = false;
    }

    // the cursor follows the hand that clicked last; while idle, whichever hand points at the panel
    const int other = 1 - m_activeHand;
    if (frame.hand[other].presses != m_seenPresses[other])
    {
        if (m_mouseDown)
        {
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            m_mouseDown = false;
        }
        m_seenPresses[m_activeHand] = frame.hand[m_activeHand].presses;
        m_seenReleases[m_activeHand] = frame.hand[m_activeHand].releases;
        m_activeHand = other;
    }
    else if (!m_mouseDown && !frame.hand[m_activeHand].onPanel && frame.hand[other].onPanel)
    {
        m_activeHand = other;
    }

    const CoreVRMenuHand& hand = frame.hand[m_activeHand];
    if (hand.onPanel)
    {
        io.AddMousePosEvent(hand.x, hand.y);
    }
    else if (!m_mouseDown)
    {
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }
    // while a drag is held off the panel, the cursor stays at its last position

    uint32_t presses = hand.presses - m_seenPresses[m_activeHand];
    uint32_t releases = hand.releases - m_seenReleases[m_activeHand];
    if (m_mouseDown && releases > 0)
    {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        m_mouseDown = false;
        --releases;
    }
    while (presses > 0)
    {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        m_mouseDown = true;
        --presses;
        if (releases > 0)
        {
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            m_mouseDown = false;
            --releases;
        }
    }
    for (int i = 0; i < 2; i++)
    {
        m_seenPresses[i] = frame.hand[i].presses;
        m_seenReleases[i] = frame.hand[i].releases;
    }

    float wheel = 0.0f;
    for (int i = 0; i < 2; i++)
    {
        wheel += frame.hand[i].wheel - m_seenWheel[i];
        m_seenWheel[i] = frame.hand[i].wheel;
    }
    if (wheel != 0.0f)
    {
        io.AddMouseWheelEvent(0.0f, wheel);
    }
}

void Menu::DrawPointers(const CoreVRMenuFrame& frame)
{
    ImDrawList* list = ImGui::GetForegroundDrawList();
    DrawStrips(list);
    DrawRing(list);
    for (int hand = 0; hand < 2; hand++)
    {
        if (!frame.hand[hand].onPanel)
        {
            continue;
        }
        const ImVec2 position{frame.hand[hand].x, frame.hand[hand].y};
        if (hand == m_activeHand)
        {
            const float radius = m_mouseDown ? 15.0f : 11.0f;
            list->AddCircleFilled(position, radius, POINTER_COLORS[hand]);
            list->AddCircle(position, radius + 4.0f, IM_COL32(255, 255, 255, 255), 0, 3.0f);
            list->AddCircleFilled(position, 3.0f, IM_COL32(255, 255, 255, 255));
        }
        else
        {
            list->AddCircle(position, 9.0f, POINTER_COLORS[hand], 0, 3.0f);
        }
    }
}

void Menu::DrawToast()
{
    if (m_notice.empty())
    {
        return;
    }
    ImGui::SetNextWindowPos({0.0f, 0.0f});
    ImGui::SetNextWindowSize({TOAST_WIDTH, TOAST_HEIGHT});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 28.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {32.0f, 16.0f});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.035f, 0.045f, 0.06f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.35f, 0.55f, 0.85f, 0.9f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 3.0f);
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                                       ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##vr_toast", nullptr, flags))
    {
        ImGui::PushFont(m_toastFont);
        const float wrap = TOAST_WIDTH - 64.0f;
        const ImVec2 size = ImGui::CalcTextSize(m_notice.c_str(), nullptr, false, wrap);
        ImGui::SetCursorPos({std::max(32.0f, (TOAST_WIDTH - size.x) * 0.5f),
                             std::max(8.0f, (TOAST_HEIGHT - size.y) * 0.5f)});
        ImGui::PushTextWrapPos(TOAST_WIDTH - 32.0f);
        ImGui::TextUnformatted(m_notice.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

void Menu::DrawPanel(const CoreVRMenuFrame& frame)
{
    ImGui::SetNextWindowPos({0.0f, 0.0f});
    ImGui::SetNextWindowSize({CANVAS_WIDTH, CANVAS_HEIGHT});
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoBringToFrontOnFocus |
                                       ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNav;
    if (!ImGui::Begin("##vr_menu", nullptr, flags))
    {
        ImGui::End();
        return;
    }
    const ImGuiStyle& style = ImGui::GetStyle();

    // header: the title and game on the left, Recenter and Close on the right
    ImGui::PushFont(m_titleFont);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("RMG VR");
    ImGui::PopFont();
    if (!m_state.rom.empty())
    {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", m_state.rom.c_str());
    }
    const float recenterWidth = ImGui::CalcTextSize("Recenter").x + style.FramePadding.x * 2.0f;
    const float closeWidth = ImGui::CalcTextSize("Close").x + style.FramePadding.x * 2.0f;
    ImGui::SameLine(ImGui::GetWindowWidth() - style.WindowPadding.x - recenterWidth - closeWidth - style.ItemSpacing.x);
    if (ImGui::Button("Recenter"))
    {
        CoreVRRecenter();
    }
    MenuWidgets::ItemTooltip("Makes where you look now the front, and puts the menu back in front of you");
    ImGui::SameLine();
    if (ImGui::Button("Close"))
    {
        CoreVRMenuSetOpen(false);
    }

    // while an input is bound, the menu takes no clicks: nothing else changes meanwhile
    const bool capturing = m_capturePhase != CapturePhase::Off;
    if (ImGui::BeginTabBar("##tabs"))
    {
        const float footerHeight = ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y;
        const auto flags = [this, capturing](Tab tab) {
            if (capturing)
            {
                return tab == Tab::Controllers ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            }
            return m_requestTab == tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        };
        const ImGuiTabItemFlags mainFlags = flags(Tab::Main);
        const ImGuiTabItemFlags settingsFlags = flags(Tab::Settings);
        const ImGuiTabItemFlags graphicsFlags = flags(Tab::Graphics);
        const ImGuiTabItemFlags elementsFlags = flags(Tab::Elements);
        const ImGuiTabItemFlags controllersFlags = flags(Tab::Controllers);
        const ImGuiTabItemFlags savestatesFlags = flags(Tab::Savestates);
        m_requestTab = Tab::None;
        if (ImGui::BeginTabItem("Main", nullptr, mainFlags))
        {
            ImGui::BeginChild("##main", {0.0f, -footerHeight});
            DrawMainTab();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("VR", nullptr, settingsFlags))
        {
            ImGui::BeginChild("##settings", {0.0f, -footerHeight});
            DrawSettingsTab();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Graphics", nullptr, graphicsFlags))
        {
            ImGui::BeginChild("##graphics", {0.0f, -footerHeight});
            DrawGraphicsTab();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Elements", nullptr, elementsFlags))
        {
            ImGui::BeginChild("##elements", {0.0f, -footerHeight});
            DrawElementsTab(frame);
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Controllers", nullptr, controllersFlags))
        {
            ImGui::BeginChild("##controllers", {0.0f, -footerHeight});
            DrawControllersTab();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Savestates", nullptr, savestatesFlags))
        {
            ImGui::BeginChild("##savestates", {0.0f, -footerHeight});
            DrawSavestatesTab();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    // footer: the last result, a notice, or how to use the menu
    ImGui::Separator();
    ImGui::AlignTextToFramePadding();
    const auto now = std::chrono::steady_clock::now();
    if (capturing)
    {
        ImGui::TextColored(PICK_COLOR, "%s: cancel", MenuToggleName());
    }
    else if (now < m_statusUntil && !m_status.empty())
    {
        const bool error = !m_state.error.empty() && m_status == m_state.error;
        if (error)
        {
            ImGui::TextColored(ERROR_COLOR, "%s", m_status.c_str());
        }
        else
        {
            ImGui::TextUnformatted(m_status.c_str());
        }
    }
    else if (now < m_noticeUntil && !m_notice.empty())
    {
        ImGui::TextUnformatted(m_notice.c_str());
    }
    else if (m_pickArmed)
    {
        ImGui::TextColored(PICK_COLOR, "Point at the game, off the menu, and pull the trigger");
    }
    else
    {
        ImGui::TextDisabled("Trigger: select    Thumbstick: scroll    %s: close", MenuToggleName());
    }

    ImGui::End();
}

// ---------------------------------------------------------------- Elements tab

void Menu::DrawElementsTab(const CoreVRMenuFrame&)
{
    if (!m_state.picker)
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("%s", m_state.game ? "The video plugin has no element picker: it takes GLideN64-VR."
                                               : "The elements are listed while a game runs.");
        ImGui::PopTextWrapPos();
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const ImGuiStyle& style = ImGui::GetStyle();

    // options: the pick, the list's 3D elements, the highlight
    if (m_pickArmed)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.15f, 0.42f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.68f, 0.20f, 0.52f, 1.0f));
        if (ImGui::Button("Cancel the pick"))
        {
            CoreVRMenuSetPick(false);
        }
        ImGui::PopStyleColor(2);
    }
    else if (ImGui::Button("Pick on the game"))
    {
        CoreVRMenuSetPick(true);
        SetStatus("Point at the game, off the menu, and pull the trigger.");
    }
    MenuWidgets::ItemTooltip("Lists every element under the point you pick, the top one first: a sky behind "
                             "the HUD too");

    const bool editing = now - m_optionsEdited < EDIT_GRACE;
    bool all = editing ? m_editedAll : (m_state.pickerState.flags & VRAGENT_PICKER_ALL) != 0;
    bool on = editing ? m_editedOn : (m_state.pickerState.flags & VRAGENT_PICKER_ON) != 0;
    int highlight = editing ? m_editedHighlight : m_state.pickerState.highlight;
    ImGui::SameLine(0.0f, style.ItemSpacing.x * 2.0f);
    if (ImGui::Checkbox("3D elements", &all))
    {
        m_optionsEdited = now;
        m_editedAll = all;
        m_editedOn = on;
        m_editedHighlight = highlight;
        m_rowsRevision = 0;
        ElementSelector::Get().SetShowAll(all);
    }
    MenuWidgets::ItemTooltip("Lists the game's 3D scene too (the numpad picker steps through it as well)");
    ImGui::SameLine(0.0f, style.ItemSpacing.x * 2.0f);
    if (ImGui::Checkbox("Highlight", &on))
    {
        m_optionsEdited = now;
        m_editedAll = all;
        m_editedOn = on;
        m_editedHighlight = highlight;
        ElementSelector::Get().SetHighlightOn(on);
    }
    MenuWidgets::ItemTooltip("Shows the selected element in the game this way");
    ImGui::SameLine();
    ImGui::PushID("highlight");
    static const std::vector<std::pair<int, const char*>> highlights = {
        {VRAGENT_HIGHLIGHT_BLINK, "Blink"},
        {VRAGENT_HIGHLIGHT_HIDE, "Hide it"},
        {VRAGENT_HIGHLIGHT_ONLY, "Only this one"},
    };
    if (MenuWidgets::ComboControl(&highlight, highlights, ImGui::GetFontSize() * 8.0f))
    {
        m_optionsEdited = now;
        m_editedAll = all;
        m_editedOn = on;
        m_editedHighlight = highlight;
        ElementSelector::Get().SetHighlight(highlight);
    }
    ImGui::PopID();

    // the list (or the pick's) on the left, the selected element on the right
    const float listWidth = std::floor(ImGui::GetContentRegionAvail().x * 0.47f);
    ImGui::BeginChild("##list", {listWidth, 0.0f}, ImGuiChildFlags_Borders);
    if (m_showPick)
    {
        DrawPickList();
    }
    else
    {
        DrawElementList();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##selected", {0.0f, 0.0f}, ImGuiChildFlags_Borders);
    DrawSelected();
    ImGui::EndChild();
}

void Menu::DrawElementList()
{
    if (m_rows.empty())
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("%s", m_state.vr ? "No element in the last frame." : "The elements are listed while the headset shows the game.");
        ImGui::PopTextWrapPos();
        return;
    }
    for (size_t i = 0; i < m_rows.size(); i++)
    {
        const Row& row = m_rows[i];
        const vragent_element& element = row.element;
        const bool selected = m_haveSelection && SameSignature(element.signature, m_selected);
        std::string note = Format("%s, %u draw%s", TextureText(element.signature, &element).c_str(), element.draws,
                                  element.draws == 1 ? "" : "s");
        const std::string rule = RuleText(element);
        note += rule.empty() ? std::string("  ") + PlacementName(element.automatic) : "  > " + rule;
        ImGui::PushID(static_cast<int>(i));
        if (DrawElementRow(element.signature, &element, selected, row.present, note))
        {
            SelectSignature(element.signature);
        }
        ImGui::PopID();
    }
}

void Menu::DrawPickList()
{
    if (ImGui::Button("Back to the list"))
    {
        m_showPick = false;
        return;
    }
    const bool current = m_state.havePick && (!m_pickRequested || m_state.pick.id != m_pickBaseline);
    ImGui::PushTextWrapPos(0.0f);
    if (!current || m_state.pick.state == VRAGENT_PICK_WAITING)
    {
        ImGui::TextDisabled("Looking under the point...");
        ImGui::PopTextWrapPos();
        return;
    }
    if (m_state.pick.state == VRAGENT_PICK_NO_PICTURE)
    {
        ImGui::TextColored(ERROR_COLOR, "No picture of the game came: pick again while it runs.");
        ImGui::PopTextWrapPos();
        return;
    }
    if (m_state.pickDraws.empty())
    {
        ImGui::TextDisabled("Nothing was drawn there.");
        ImGui::PopTextWrapPos();
        return;
    }
    ImGui::TextDisabled("Under the point, the top one first:");
    ImGui::PopTextWrapPos();
    for (size_t i = 0; i < m_state.pickDraws.size(); i++)
    {
        const vragent_pick_draw& draw = m_state.pickDraws[i];
        const vragent_element* element = FindElement(m_state, draw.signature);
        const bool selected = m_haveSelection && SameSignature(draw.signature, m_selected);
        std::string note = Format("%s  > %s", TextureText(draw.signature, element).c_str(), PlacementName(draw.placement));
        if (draw.warped != 0)
        {
            note += " (warped)";
        }
        ImGui::PushID(static_cast<int>(i));
        if (DrawElementRow(draw.signature, element, selected, true, note))
        {
            SelectSignature(draw.signature);
        }
        ImGui::PopID();
    }
}

bool Menu::DrawElementRow(const vragent_signature& signature, const vragent_element*, bool selected, bool present,
                          const std::string& note)
{
    constexpr float padding = 8.0f;
    const float height = ROW_THUMBNAIL + 2.0f * padding;
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::Selectable("##row", selected, ImGuiSelectableFlags_None, {0.0f, height});

    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 thumbnail{start.x + padding, start.y + padding};
    list->AddRectFilled(thumbnail, {thumbnail.x + ROW_THUMBNAIL, thumbnail.y + ROW_THUMBNAIL},
                        IM_COL32(20, 24, 30, 255), 6.0f);
    uint32_t width = 0, textureHeight = 0;
    const uint32_t texture = ThumbnailTexture(signature.texture, width, textureHeight);
    if (texture != 0 && width > 0 && textureHeight > 0)
    {
        // the thinner side at least a quarter of the box: a sky of 64×1 shows as a band
        const float aspect = static_cast<float>(width) / static_cast<float>(textureHeight);
        float w = aspect >= 1.0f ? ROW_THUMBNAIL : ROW_THUMBNAIL * aspect;
        float h = aspect >= 1.0f ? ROW_THUMBNAIL / aspect : ROW_THUMBNAIL;
        w = std::max(w, ROW_THUMBNAIL * 0.25f);
        h = std::max(h, ROW_THUMBNAIL * 0.25f);
        const ImVec2 min{thumbnail.x + (ROW_THUMBNAIL - w) * 0.5f, thumbnail.y + (ROW_THUMBNAIL - h) * 0.5f};
        list->AddImage(static_cast<ImTextureID>(texture), min, {min.x + w, min.y + h}, {0.0f, 0.0f}, {1.0f, 1.0f},
                       present ? IM_COL32_WHITE : IM_COL32(255, 255, 255, 110));
    }

    const ImU32 text = ImGui::GetColorU32(present ? ImGuiCol_Text : ImGuiCol_TextDisabled);
    const ImU32 dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const float x = thumbnail.x + ROW_THUMBNAIL + padding * 2.0f;
    const std::string title = std::string(KindName(signature.kind)) + ", " + DrawnText(signature);
    list->AddText({x, start.y + padding}, text, title.c_str());
    list->AddText({x, start.y + padding + ImGui::GetFontSize() + 4.0f}, dim, note.c_str());
    return clicked;
}

void Menu::DrawThumbnail(uint64_t key, float size)
{
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImGui::Dummy({size, size});
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(start, {start.x + size, start.y + size}, IM_COL32(20, 24, 30, 255), 8.0f);
    uint32_t width = 0, height = 0;
    const uint32_t texture = ThumbnailTexture(key, width, height);
    if (texture == 0 || width == 0 || height == 0)
    {
        const char* text = key == 0 ? "no texture" : "...";
        const ImVec2 textSize = ImGui::CalcTextSize(text);
        list->AddText({start.x + (size - textSize.x) * 0.5f, start.y + (size - textSize.y) * 0.5f},
                      ImGui::GetColorU32(ImGuiCol_TextDisabled), text);
        return;
    }
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    float w = aspect >= 1.0f ? size : size * aspect;
    float h = aspect >= 1.0f ? size / aspect : size;
    w = std::max(w, size * 0.25f);
    h = std::max(h, size * 0.25f);
    const ImVec2 min{start.x + (size - w) * 0.5f, start.y + (size - h) * 0.5f};
    list->AddImage(static_cast<ImTextureID>(texture), min, {min.x + w, min.y + h});
}

// A texture's thumbnail as a GL texture of the menu, uploaded once fetched (0 until then)
uint32_t Menu::ThumbnailTexture(uint64_t key, uint32_t& width, uint32_t& height)
{
    if (key == 0 || m_gl == nullptr)
    {
        return 0;
    }
    // another game: its textures
    if (m_thumbnailsRom != m_state.rom || m_thumbnails.size() > MAX_THUMBNAILS)
    {
        for (const auto& [texture, thumbnail] : m_thumbnails)
        {
            m_gl->glDeleteTextures(1, &thumbnail.name);
        }
        m_thumbnails.clear();
        m_thumbnailsRom = m_state.rom;
    }
    const auto found = m_thumbnails.find(key);
    if (found != m_thumbnails.end())
    {
        width = found->second.width;
        height = found->second.height;
        return found->second.name;
    }
    const std::shared_ptr<const Thumbnail> thumbnail = ElementSelector::Get().GetThumbnail(key);
    if (thumbnail == nullptr || thumbnail->width == 0 || thumbnail->height == 0 ||
        thumbnail->rgba.size() < static_cast<size_t>(thumbnail->width) * thumbnail->height * 4)
    {
        return 0;
    }
    GLThumbnail uploaded;
    uploaded.width = thumbnail->width;
    uploaded.height = thumbnail->height;
    m_gl->glGenTextures(1, &uploaded.name);
    m_gl->glBindTexture(GL_TEXTURE_2D, uploaded.name);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    // pixel art stays sharp when enlarged
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    m_gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(uploaded.width),
                       static_cast<GLsizei>(uploaded.height), 0, GL_RGBA, GL_UNSIGNED_BYTE, thumbnail->rgba.data());
    m_thumbnails[key] = uploaded;
    width = uploaded.width;
    height = uploaded.height;
    return uploaded.name;
}

void Menu::DrawSelected()
{
    if (!m_haveSelection)
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("Select an element in the list, or pick one on the game.");
        ImGui::PopTextWrapPos();
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const ImGuiStyle& style = ImGui::GetStyle();
    const vragent_element* element = FindElement(m_state, m_selected);
    if (element == nullptr)
    {
        // gone from the frame: its last row
        for (const Row& row : m_rows)
        {
            if (SameSignature(row.element.signature, m_selected))
            {
                element = &row.element;
                break;
            }
        }
    }

    // the thumbnail and what the element is
    DrawThumbnail(m_selected.texture, SELECTED_THUMBNAIL);
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted(KindName(m_selected.kind));
    ImGui::TextDisabled("Drawn %s", DrawnText(m_selected));
    ImGui::TextDisabled("%s", TextureText(m_selected, element).c_str());
    if (element != nullptr)
    {
        ImGui::TextDisabled("%s", AreaText(element->bounds).c_str());
        ImGui::TextDisabled("%u draw%s, automatically %s", element->draws, element->draws == 1 ? "" : "s",
                            PlacementName(element->automatic));
    }
    else
    {
        ImGui::TextDisabled("Not in the last frame");
    }
    ImGui::EndGroup();

    // the placement in the headset
    const bool exact = element != nullptr && element->rule_exact != 0 && element->rule != VRAGENT_PLACE_AUTO;
    const bool editing = now - m_ruleEdited < EDIT_GRACE;
    const int placement = editing ? m_editedPlacement : (exact ? element->rule : VRAGENT_PLACE_AUTO);
    const int match = editing ? m_editedMatch : (exact ? element->rule_match : m_state.pickerState.match);
    const int depth = editing ? m_editedDepth : (exact ? element->rule_depth : m_newRuleDepth);

    MenuWidgets::SectionHeader("In the headset");
    static const struct
    {
        int placement;
        const char* text;
        const char* tooltip;
    } placements[] = {
        {VRAGENT_PLACE_AUTO, "Auto", "No rule: placed automatically (removes this element's rule)"},
        {VRAGENT_PLACE_SCREEN, "Screen", "On the virtual screen, with the game's 2D"},
        {VRAGENT_PLACE_BACKGROUND, "Background", "At infinity behind the 3D, with the background mode's fill around it (a sky)"},
        {VRAGENT_PLACE_BACKDROP, "Backdrop", "At infinity behind the 3D, without the background mode's fill around it"},
        {VRAGENT_PLACE_WHOLE_VIEW, "Whole view", "Over the eye's whole view, as the game drew it"},
        {VRAGENT_PLACE_HIDDEN, "Hidden", "Not drawn"},
    };
    const float buttonWidth = std::floor((ImGui::GetContentRegionAvail().x - 2.0f * style.ItemSpacing.x) / 3.0f);
    int index = 0;
    for (const auto& choice : placements)
    {
        if (index % 3 != 0)
        {
            ImGui::SameLine();
        }
        if (MenuWidgets::ChoiceButton(choice.text, placement == choice.placement, {buttonWidth, 0.0f}))
        {
            SetPlacement(choice.placement);
        }
        MenuWidgets::ItemTooltip(choice.tooltip);
        index++;
    }

    static const std::vector<std::pair<int, const char*>> matches = {
        {VRAGENT_MATCH_TEXTURE_COMBINER, "Texture and combiner"},
        {VRAGENT_MATCH_TEXTURE, "Texture"},
        {VRAGENT_MATCH_COMBINER, "Combiner"},
    };
    static const std::vector<std::pair<int, const char*>> depths = {
        {VRAGENT_DEPTH_ANY, "Any draw"},
        {VRAGENT_DEPTH_ON, "Comparing depth"},
        {VRAGENT_DEPTH_OFF, "Not comparing depth"},
    };
    int newMatch = match;
    if (MenuWidgets::Combo("Rule matches", "The draws its rule applies to: those with this texture and combiner, "
                           "this texture, or this combiner (of the same kind, before or after the 3D)",
                           &newMatch, matches))
    {
        SetMatch(newMatch);
    }
    int newDepth = depth;
    if (MenuWidgets::Combo("Depth", "Only the draws that compare depth, or only those that don't (when two elements "
                           "share a texture or combiner)",
                           &newDepth, depths))
    {
        SetDepth(newDepth);
    }
    if (element != nullptr && element->rule != VRAGENT_PLACE_AUTO && element->rule_exact == 0)
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("A broader rule places it: %s. A placement here makes one for this element.",
                            PlacementName(element->rule));
        ImGui::PopTextWrapPos();
    }

    // through the list
    ImGui::Spacing();
    const float stepWidth = std::floor((ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) / 2.0f);
    if (ImGui::Button("<< Previous", {stepWidth, 0.0f}))
    {
        StepSelection(-1);
    }
    ImGui::SameLine();
    if (ImGui::Button("Next >>", {stepWidth, 0.0f}))
    {
        StepSelection(1);
    }
}

// ---------------------------------------------------------------- VR tab

void Menu::DrawSettingsTab()
{
    const auto now = std::chrono::steady_clock::now();
    if (now - m_settingsEdited >= SETTINGS_GRACE && m_state.haveSettings)
    {
        m_settings = m_state.settings;
        m_haveSettings = true;
    }
    if (!m_haveSettings)
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("%s", m_state.game ? "The video plugin has no VR settings for the menu: it takes GLideN64-VR."
                                               : "The game's VR settings show while it runs.");
        ImGui::PopTextWrapPos();
        return;
    }
    using namespace MenuWidgets;
    vragent_game_settings& settings = m_settings;

    SectionHeader("This game's background");
    static const std::vector<std::pair<int, const char*>> modes = {
        {VRAGENT_BACKGROUND_BLACK, "Black"},   {VRAGENT_BACKGROUND_FILL, "Fill"},
        {VRAGENT_BACKGROUND_SCALE, "Scale"},   {VRAGENT_BACKGROUND_STRETCH, "Stretch"},
        {VRAGENT_BACKGROUND_SPHERE, "Sphere"}, {VRAGENT_BACKGROUND_TILE, "Tile"},
    };
    int mode = settings.background_mode;
    if (Combo("Background", "What fills the view around a 2D background: Black (nothing), Fill (its mean colour), "
              "Scale (it larger), Stretch (its edges drawn out), Sphere (a dome continuing its rows), Tile (a "
              "repeating sky continued all around; else Sphere)",
              &mode, modes))
    {
        settings.background_mode = mode;
        ApplyPluginSettings();
    }
    FloatRange scaleRange;
    scaleRange.min = 1.0f;
    scaleRange.max = 8.0f;
    scaleRange.step = 0.1f;
    scaleRange.format = "×%.2f";
    if (SliderFloat("Background size", "Its size in the Fill, Stretch, Sphere and Tile modes", &settings.background_scale,
                    scaleRange))
    {
        ApplyPluginSettings();
    }

    SectionHeader("This game's world");
    {
        ImGui::PushID("world");
        BeginRow("World scale", "Game units per metre: more makes the world smaller");
        const bool isDefault = settings.units_per_meter <= 0.0f;
        float units = isDefault ? settings.configured_units_per_meter : settings.units_per_meter;
        FloatRange range;
        range.min = 1.0f;
        range.max = 10000.0f;
        range.stepRatio = 1.1f;
        range.logarithmic = true;
        range.format = isDefault ? "%.0f units/m (VR settings)" : "%.0f units/m";
        const float defaultWidth = ImGui::CalcTextSize("Default").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        if (SliderControl(&units, range, ControlWidth() - defaultWidth - ImGui::GetStyle().ItemSpacing.x))
        {
            settings.units_per_meter = units;
            ApplyPluginSettings();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(isDefault);
        if (ImGui::Button("Default"))
        {
            settings.units_per_meter = 0.0f;
            ApplyPluginSettings();
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    static const std::vector<std::pair<int, const char*>> flatModes = {
        {-1, "VR settings' mode"},
        {0, "Auto: immersive in 3D scenes"},
        {1, "Screen"},
        {2, "Immersive"},
    };
    // the video plugin reads these from the game's config section (not in a test rules file's run)
    const bool viewEditable = settings.stored == VRAGENT_STORED_CONFIG && !m_gameSection.empty();
    ImGui::BeginDisabled(!viewEditable);
    int flatMode = settings.flat_mode;
    if (Combo("Mode", "How this game shows: immersive in its 3D scenes and on a screen otherwise (Auto), always on "
              "a screen, or always immersive",
              &flatMode, flatModes))
    {
        settings.flat_mode = flatMode;
        ApplyGameSetting(SettingMode);
    }

    const auto cameraRow = [this, &settings](const char* id, const char* label, const char* tooltip, int32_t& have,
                                             float& value, int which) {
        ImGui::PushID(id);
        BeginRow(label, tooltip);
        FloatRange range;
        range.min = -2.0f;
        range.max = 2.0f;
        range.step = 0.05f;
        range.format = have != 0 ? "%.2f m" : "%.2f m (VR settings)";
        const float defaultWidth = ImGui::CalcTextSize("Default").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        if (SliderControl(&value, range, ControlWidth() - defaultWidth - ImGui::GetStyle().ItemSpacing.x))
        {
            have = 1;
            ApplyGameSetting(which);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(have == 0);
        if (ImGui::Button("Default"))
        {
            have = 0;
            ApplyGameSetting(which);
        }
        ImGui::EndDisabled();
        ImGui::PopID();
        (void)settings;
    };
    cameraRow("height", "Camera height", "Raises (or lowers) the game's camera, in metres", settings.have_camera_height,
              settings.camera_height, SettingCameraHeight);
    cameraRow("forward", "Camera forward", "Moves the game's camera forward (or back), in metres",
              settings.have_camera_forward, settings.camera_forward, SettingCameraForward);
    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::PushTextWrapPos(0.0f);
    switch (settings.stored)
    {
    case VRAGENT_STORED_CONFIG:
        ImGui::TextDisabled("Saved at once in this game's settings (Settings > VR for the game).");
        break;
    case VRAGENT_STORED_TEST_FILE:
        ImGui::TextDisabled("The background and world scale are saved in the test rules file's [Game] section; "
                            "the mode and camera are read from it when the game starts.");
        break;
    default:
        ImGui::TextDisabled("For this session only: the game has no settings section.");
        break;
    }
    ImGui::PopTextWrapPos();
}

// ---------------------------------------------------------------- changes

void Menu::SelectSignature(const vragent_signature& signature)
{
    if (m_haveSelection && SameSignature(signature, m_selected))
    {
        return;
    }
    m_haveSelection = true;
    m_selected = signature;
    m_selectionEdited = std::chrono::steady_clock::now();
    m_ruleEdited = {};
    ElementSelector::Get().Select(signature);
}

void Menu::StepSelection(int direction)
{
    if (m_rows.empty())
    {
        return;
    }
    int index = -1;
    for (size_t i = 0; i < m_rows.size(); i++)
    {
        if (m_haveSelection && SameSignature(m_rows[i].element.signature, m_selected))
        {
            index = static_cast<int>(i);
            break;
        }
    }
    const int count = static_cast<int>(m_rows.size());
    index = index < 0 ? (direction > 0 ? 0 : count - 1) : (index + direction + count) % count;
    m_showPick = false;
    SelectSignature(m_rows[static_cast<size_t>(index)].element.signature);
}

void Menu::SetPlacement(int placement)
{
    if (!m_haveSelection)
    {
        return;
    }
    const vragent_element* element = FindElement(m_state, m_selected);
    const bool exact = element != nullptr && element->rule_exact != 0 && element->rule != VRAGENT_PLACE_AUTO;
    const bool editing = std::chrono::steady_clock::now() - m_ruleEdited < EDIT_GRACE;
    const int match = editing ? m_editedMatch : (exact ? element->rule_match : m_state.pickerState.match);
    const int depth = editing ? m_editedDepth : (exact ? element->rule_depth : m_newRuleDepth);
    m_ruleEdited = std::chrono::steady_clock::now();
    m_editedPlacement = placement;
    m_editedMatch = match;
    m_editedDepth = placement == VRAGENT_PLACE_AUTO ? VRAGENT_DEPTH_ANY : depth;
    ElementSelector::Get().SetRule(m_selected, match, placement, m_editedDepth);
    SetStatus(Format("%s: %s (saved)", KindName(m_selected.kind), PlacementName(placement)));
}

void Menu::SetMatch(int match)
{
    if (!m_haveSelection)
    {
        return;
    }
    const vragent_element* element = FindElement(m_state, m_selected);
    const bool exact = element != nullptr && element->rule_exact != 0 && element->rule != VRAGENT_PLACE_AUTO;
    m_ruleEdited = std::chrono::steady_clock::now();
    m_editedPlacement = exact ? element->rule : VRAGENT_PLACE_AUTO;
    m_editedMatch = match;
    m_editedDepth = exact ? element->rule_depth : m_newRuleDepth;
    ElementSelector::Get().SetMatch(match);
    if (exact)
    {
        ElementSelector::Get().SetRule(m_selected, match, element->rule, element->rule_depth);
    }
}

void Menu::SetDepth(int depth)
{
    if (!m_haveSelection)
    {
        return;
    }
    const vragent_element* element = FindElement(m_state, m_selected);
    const bool exact = element != nullptr && element->rule_exact != 0 && element->rule != VRAGENT_PLACE_AUTO;
    m_ruleEdited = std::chrono::steady_clock::now();
    m_editedPlacement = exact ? element->rule : VRAGENT_PLACE_AUTO;
    m_editedMatch = exact ? element->rule_match : m_state.pickerState.match;
    m_editedDepth = depth;
    m_newRuleDepth = depth;
    if (exact)
    {
        ElementSelector::Get().SetRule(m_selected, element->rule_match, element->rule, depth);
    }
}

// the background and world scale, through the video plugin (applied and saved at once)
void Menu::ApplyPluginSettings()
{
    m_settingsEdited = std::chrono::steady_clock::now();
    ElementSelector::Get().SetGameSettings(m_settings);
}

// the flat mode and camera: the game's keys in RMG's settings, which the video plugin reads within a
// second; written and saved on the UI thread, as the settings dialog does
void Menu::ApplyGameSetting(int which)
{
    m_settingsEdited = std::chrono::steady_clock::now();
    m_configEdited = m_settingsEdited;
    if (m_gameSection.empty())
    {
        SetStatus("The game has no settings section: its mode and camera can't change here.");
        return;
    }
    const std::string section = m_gameSection;
    const vragent_game_settings settings = m_settings;
    QMetaObject::invokeMethod(
        QCoreApplication::instance(),
        [section, settings, which] {
            static const char* const modes[] = {"Auto", "Screen", "Immersive"};
            switch (which)
            {
            case SettingMode:
                if (settings.flat_mode < 0 || settings.flat_mode > 2)
                {
                    CoreSettingsDeleteKey(section, "VR_Mode");
                }
                else
                {
                    CoreSettingsSetValue(SettingsID::Game_VR_Mode, section, std::string(modes[settings.flat_mode]));
                }
                break;
            case SettingCameraHeight:
                if (settings.have_camera_height == 0)
                {
                    CoreSettingsDeleteKey(section, "VR_CameraHeight");
                }
                else
                {
                    CoreSettingsSetValue(SettingsID::Game_VR_CameraHeight, section, settings.camera_height);
                }
                break;
            case SettingCameraForward:
                if (settings.have_camera_forward == 0)
                {
                    CoreSettingsDeleteKey(section, "VR_CameraForward");
                }
                else
                {
                    CoreSettingsSetValue(SettingsID::Game_VR_CameraForward, section, settings.camera_forward);
                }
                break;
            default:
                return;
            }
        },
        Qt::QueuedConnection);
    // the video plugin reads the config itself; the file is written once the edits stop
    m_configSaveDue = true;
}

void Menu::SaveConfig()
{
    if (!m_configSaveDue)
    {
        return;
    }
    m_configSaveDue = false;
    QMetaObject::invokeMethod(QCoreApplication::instance(), [] { CoreSettingsSave(); }, Qt::QueuedConnection);
}

// A result in the footer while the menu is open, and in the toast once it is closed
void Menu::ShowResult(const std::string& text)
{
    SetStatus(text);
    ShowNotice(text, static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(STATUS_TIME).count()));
}
} // namespace VR
