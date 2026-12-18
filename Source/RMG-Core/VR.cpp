/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#define CORE_INTERNAL
#include "VR.hpp"
#include "Library.hpp"
#include "Settings.hpp"
#include "Error.hpp"

#include "m64p/Api.hpp"

#include <cstddef>
#include <string>

//
// Local Variables
//

static void (*l_MenuCallback)(void* context, const CoreVRMenuFrame& frame) = nullptr;
static void* l_MenuContext = nullptr;

//
// Local Functions
//

static void vr_menu_callback(void*, const m64p_vr_menu_frame_v1* core)
{
    if (l_MenuCallback == nullptr || core == nullptr)
    {
        return;
    }

    CoreVRMenuFrame frame;
    frame.sessionEnd = core->event == 2;
    frame.texture = core->texture;
    frame.srgb = core->is_srgb != 0;
    frame.open = core->open != 0;
    frame.openSerial = core->open_serial;
    frame.toast = core->toast != 0;
    frame.pickArmed = core->pick_armed != 0;
    frame.pickHand = core->pick_hand;
    frame.picks = core->picks;
    frame.pickU = core->pick_u;
    frame.pickV = core->pick_v;
    frame.pickInPicture = core->pick_in_picture != 0;
    frame.timeNs = core->time_ns;
    for (int hand = 0; hand < 2; hand++)
    {
        const m64p_vr_menu_hand_v1& from = core->hand[hand];
        CoreVRMenuHand& to = frame.hand[hand];
        to.tracked = from.tracked != 0;
        to.onPanel = from.on_panel != 0;
        to.x = from.x;
        to.y = from.y;
        to.presses = from.presses;
        to.releases = from.releases;
        to.wheel = from.wheel;
    }
    if (core->size >= offsetof(m64p_vr_menu_frame_v1, capture) + sizeof(core->capture))
    {
        frame.haveInputs = true;
        for (int hand = 0; hand < 2; hand++)
        {
            frame.inputs.stick[hand][0] = core->inputs.stick[hand][0];
            frame.inputs.stick[hand][1] = core->inputs.stick[hand][1];
            frame.inputs.trigger[hand] = core->inputs.trigger[hand];
            frame.inputs.grip[hand] = core->inputs.grip[hand];
        }
        frame.inputs.buttons = core->inputs.buttons;
        frame.inputs.readable = core->inputs.readable != 0;
        frame.capture = core->capture != 0;
    }
    l_MenuCallback(l_MenuContext, frame);
}

static bool vr_menu_result(const char* function, m64p_error ret)
{
    if (ret != M64ERR_SUCCESS)
    {
        std::string error = function;
        error += " Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }
    return ret == M64ERR_SUCCESS;
}

//
// Exported Functions
//

CORE_EXPORT bool CoreHasVR(void)
{
    // a core built without OpenXR exports the same functions as stubs,
    // only one built with it adds the version key of its VR section
    return m64p::Core.IsHooked() &&
            m64p::Core.VRRecenter != nullptr &&
            CoreSettingsKeyExists("VR", "Version");
}

CORE_EXPORT bool CoreIsVREnabled(void)
{
    return CoreHasVR() &&
            m64p::Core.VRIsEnabled != nullptr &&
            m64p::Core.VRIsEnabled() != 0;
}

CORE_EXPORT bool CoreVRRecenter(void)
{
    std::string error;
    m64p_error ret;

    // no settings calls here: hotkeys call this from the emulation thread
    if (!m64p::Core.IsHooked() || m64p::Core.VRRecenter == nullptr)
    {
        return false;
    }

    ret = m64p::Core.VRRecenter();
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreVRRecenter m64p::Core.VRRecenter() Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreHasVRMenu(void)
{
    // the stubs of a core built without OpenXR return M64ERR_UNSUPPORTED
    return CoreHasVR() &&
            m64p::Core.VRMenuSetCallback != nullptr &&
            m64p::Core.VRMenuSetOpen != nullptr &&
            m64p::Core.VRMenuSetPick != nullptr &&
            m64p::Core.VRMenuShowToast != nullptr &&
            m64p::Core.VRMenuPulse != nullptr;
}

CORE_EXPORT bool CoreVRMenuSetCallback(void (*callback)(void* context, const CoreVRMenuFrame& frame), void* context)
{
    if (!m64p::Core.IsHooked() || m64p::Core.VRMenuSetCallback == nullptr)
    {
        CoreSetError("CoreVRMenuSetCallback Failed: the core has no VR menu");
        return false;
    }

    // set while no game runs: a headset frame running meanwhile may
    // still call the old one
    m64p_error ret = m64p::Core.VRMenuSetCallback(nullptr, nullptr);
    l_MenuCallback = callback;
    l_MenuContext = context;
    if (ret == M64ERR_SUCCESS && callback != nullptr)
    {
        ret = m64p::Core.VRMenuSetCallback(vr_menu_callback, nullptr);
    }
    return vr_menu_result("CoreVRMenuSetCallback m64p::Core.VRMenuSetCallback()", ret);
}

CORE_EXPORT bool CoreVRMenuSetOpen(bool open)
{
    if (!m64p::Core.IsHooked() || m64p::Core.VRMenuSetOpen == nullptr)
    {
        return false;
    }
    return vr_menu_result("CoreVRMenuSetOpen m64p::Core.VRMenuSetOpen()", m64p::Core.VRMenuSetOpen(open ? 1 : 0));
}

CORE_EXPORT bool CoreVRMenuSetPick(bool armed)
{
    if (!m64p::Core.IsHooked() || m64p::Core.VRMenuSetPick == nullptr)
    {
        return false;
    }
    return vr_menu_result("CoreVRMenuSetPick m64p::Core.VRMenuSetPick()", m64p::Core.VRMenuSetPick(armed ? 1 : 0));
}

CORE_EXPORT bool CoreVRMenuShowToast(unsigned int ms)
{
    if (!m64p::Core.IsHooked() || m64p::Core.VRMenuShowToast == nullptr)
    {
        return false;
    }
    return vr_menu_result("CoreVRMenuShowToast m64p::Core.VRMenuShowToast()", m64p::Core.VRMenuShowToast(ms));
}

CORE_EXPORT bool CoreVRMenuPulse(int hand, float amplitude, unsigned int ms)
{
    if (!m64p::Core.IsHooked() || m64p::Core.VRMenuPulse == nullptr)
    {
        return false;
    }
    return vr_menu_result("CoreVRMenuPulse m64p::Core.VRMenuPulse()", m64p::Core.VRMenuPulse(hand, amplitude, ms));
}

CORE_EXPORT bool CoreHasVRMenuCapture(void)
{
    return m64p::Core.IsHooked() && m64p::Core.VRMenuSetCapture != nullptr;
}

CORE_EXPORT bool CoreVRMenuSetCapture(bool on)
{
    if (!m64p::Core.IsHooked() || m64p::Core.VRMenuSetCapture == nullptr)
    {
        return false;
    }
    return vr_menu_result("CoreVRMenuSetCapture m64p::Core.VRMenuSetCapture()", m64p::Core.VRMenuSetCapture(on ? 1 : 0));
}
