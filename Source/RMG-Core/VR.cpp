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

#include <string>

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
