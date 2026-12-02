#pragma once

// The VR_* functions of the mupen64plus core (m64p_vr.h). The core owns the
// OpenXR session; the plugin only renders into the eye images it hands out.
// Filled by the mupen64plus API layer from the core library handle. Null
// pointers (another core, another plugin API) simply mean "no VR".

#include "m64p_vr.h"

namespace vr {

// The plugin's share of the core's [VR] config section.
struct Settings
{
	bool screenStereo = true;        // ScreenStereo
	float screenDepth = 0.6f;        // ScreenDepth: parallax at infinity / eye distance
	float screenConvergence = 0.0f;  // ScreenConvergence: game w units, 0 = automatic
	int flatMode = 0;                // FlatMode: 0 = automatic, 1 = always the screen, 2 = always immersive
};

struct CoreApi
{
	// Reads Settings through the core config API (set by the plugin API layer).
	void (*ReadSettings)(Settings & _settings) = nullptr;

	ptr_VR_IsEnabled IsEnabled = nullptr;
	ptr_VR_Init Init = nullptr;
	ptr_VR_Shutdown Shutdown = nullptr;
	ptr_VR_GetState GetState = nullptr;
	ptr_VR_GetFrame GetFrame = nullptr;
	ptr_VR_AcquireImage AcquireImage = nullptr;
	ptr_VR_ReleaseImage ReleaseImage = nullptr;
	ptr_VR_Submit Submit = nullptr;
	ptr_VR_Recenter Recenter = nullptr;

	bool isComplete() const
	{
		return IsEnabled != nullptr && Init != nullptr && Shutdown != nullptr && GetState != nullptr
			&& GetFrame != nullptr && AcquireImage != nullptr && ReleaseImage != nullptr && Submit != nullptr;
	}
};

CoreApi & coreApi();

} // namespace vr
