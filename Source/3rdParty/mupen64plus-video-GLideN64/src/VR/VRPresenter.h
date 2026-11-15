#pragma once

// Presents GLideN64's output to an OpenXR headset through the mupen64plus core
// (m64p_vr.h). The core owns the session and the frame loop; this class fills
// the eye images and says which layer to show.

#include <array>

#include "Types.h"
#include "GraphicsDrawer.h"
#include "Graphics/ObjectHandle.h"
#include "VR/VRCoreApi.h"

struct CachedTexture;
struct FrameBuffer;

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

	// Before each display list: decides whether it is walked once per eye.
	void beginDisplayList();

	// One rect copy drawn for the window: its source N64 buffer, and its
	// parameters in window coordinates with Y measured from the top (invertY).
	struct ScreenPart
	{
		FrameBuffer * source;
		GraphicsDrawer::CopyRectParams params;
	};

	// Shows the picture composed for the window on the virtual screen: in 3D
	// when the frame was walked once per eye, otherwise the same image to both
	// eyes. The picture area is [_areaX, _areaX + _areaWidth] x
	// [_areaY, _areaY + _areaHeight] in window coordinates; it is stretched over
	// the whole eye image, and the screen gets the area's aspect ratio.
	void presentScreen(const ScreenPart * _parts, u32 _count,
		s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight);

private:
	Presenter() = default;

	bool _drawEye(u32 _eye, bool _stereo, const ScreenPart * _parts, u32 _count,
		s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight);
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
	Settings m_settings;
	bool m_enabled = false;
	bool m_session = false;
	bool m_stereoFrame = false;   // the displayed frame was walked once per eye
	f32 m_aspect = 4.0f / 3.0f;   // of the last picture
	f32 m_ipd = 0.063f;           // metres, from the eye positions
	u32 m_presented = 0;
};

} // namespace vr
