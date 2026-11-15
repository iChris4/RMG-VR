#pragma once

// Presents GLideN64's output to an OpenXR headset through the mupen64plus core
// (m64p_vr.h). The core owns the session and the frame loop; this class only
// fills the eye images and says which layer to show.

#include <array>

#include "Types.h"
#include "GraphicsDrawer.h"
#include "Graphics/ObjectHandle.h"
#include "VR/VRCoreApi.h"

namespace vr {

class Presenter
{
public:
	static Presenter & get();

	// Before the window exists: the settings a VR session needs.
	void applyConfigOverrides();
	// After the window, the context and the graphics objects exist.
	void start();
	// Before the context goes away.
	void stop();

	// The headset is taking frames.
	bool isPresenting() const;

	// Shows the picture composed for the window on the virtual screen (mono quad).
	// _copies are the rect copies drawn for the window, in window coordinates
	// with Y measured from the top (invertY). The picture area is
	// [_areaX, _areaX + _areaWidth] x [_areaY, _areaY + _areaHeight] in those
	// coordinates; it is stretched over the whole eye image, and the screen in
	// the headset gets the area's aspect ratio.
	void presentScreen(const GraphicsDrawer::CopyRectParams * _copies, u32 _count,
		s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight);

private:
	Presenter() = default;

	graphics::ObjectHandle _eyeFramebuffer(u32 _eye, u32 _texture);
	void _deleteFramebuffers();

	static constexpr u32 MaxImages = 8;
	struct EyeTarget
	{
		u32 texture = 0;
		graphics::ObjectHandle fbo;
	};
	std::array<std::array<EyeTarget, MaxImages>, 2> m_targets{};
	m64p_vr_swapchain_info m_info{};
	bool m_enabled = false;
	bool m_session = false;
	u32 m_presented = 0;
};

} // namespace vr
