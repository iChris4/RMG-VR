// The picker's keys (VRElements), read from the keyboard directly: kept apart
// so that windows.h stays out of the renderer's headers.

#include "VR/VRKeys.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace vr {

#ifdef _WIN32
static const int s_virtualKeys[] = {
	VK_MULTIPLY,
	VK_NUMPAD4, VK_NUMPAD6,
	VK_NUMPAD8, VK_NUMPAD2,
	VK_NUMPAD5, VK_NUMPAD0, VK_DECIMAL,
	VK_NUMPAD7, VK_NUMPAD9,
	VK_NUMPAD1, VK_NUMPAD3,
	VK_SUBTRACT, VK_ADD,
	VK_DIVIDE,
};
static_assert(sizeof(s_virtualKeys) / sizeof(s_virtualKeys[0]) == static_cast<int>(Key::Count), "one virtual key per Key");
#endif

bool readKeys(bool _down[])
{
#ifdef _WIN32
	// Only while the emulator has the focus: keys typed elsewhere are not ours
	DWORD process = 0;
	const HWND window = GetForegroundWindow();
	if (window == nullptr || GetWindowThreadProcessId(window, &process) == 0 || process != GetCurrentProcessId())
		return false;
	for (int i = 0; i < static_cast<int>(Key::Count); ++i)
		_down[i] = (GetAsyncKeyState(s_virtualKeys[i]) & 0x8000) != 0;
	return true;
#else
	(void)_down;
	return false;
#endif
}

} // namespace vr
