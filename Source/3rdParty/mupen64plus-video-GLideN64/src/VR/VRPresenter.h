#pragma once

// Presents GLideN64's output to an OpenXR headset through the mupen64plus core
// (m64p_vr.h). The core owns the session and the frame loop; this class
// decides how each display list is walked, fills the eye images and says which
// layer to show.
//
// Two ways to show a frame:
// - Immersive: each eye renders the headset's own view of the game world
//   (VRStereo), submitted as a projection layer with the pose it was rendered
//   with. Used while the game draws 3D.
// - Screen: the game's picture on a world-locked virtual screen, in 3D (one
//   walk per eye with a horizontal shift) or flat. Used for frames without 3D
//   (title screens, menus) and when FlatMode asks for it.

#include <array>
#include <chrono>
#include <map>
#include <set>

#include "Types.h"
#include "GraphicsDrawer.h"
#include "Graphics/ObjectHandle.h"
#include "VR/VRCoreApi.h"
#include "VR/VRStereo.h"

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
	// Before the renderer drops its textures (window resized, settings
	// applied): the copies made of them go too.
	void resetRenderer();

	// The headset is taking frames.
	bool isPresenting() const;

	// Before each display list: decides how it is walked.
	void beginDisplayList();

	// A color image became current (FrameBufferList::saveBuffer). _mainPicture:
	// it is screen sized and not the depth image. Returns true when the image
	// must be cleared first: in immersive walks the game only clears what its
	// own camera sees.
	bool noteColorImage(u32 _address, u32 _width, bool _mainPicture);

	// The CPU wrote the picture in the buffer at _address (copied from RDRAM
	// at a VI, no display list since): it is one flat picture now, the same
	// for both eyes, until the game draws there again.
	void noteCpuPicture(u32 _address);

	// One rect copy drawn for the window: its source N64 buffer, and its
	// parameters in window coordinates with Y measured from the top (invertY).
	struct ScreenPart
	{
		FrameBuffer * source;
		GraphicsDrawer::CopyRectParams params;
	};

	// Shows the buffer the VI displays. _parts and the picture area
	// [_areaX, _areaX + _areaWidth] x [_areaY, _areaY + _areaHeight] describe
	// what was drawn for the window; they are used when the buffer goes on the
	// virtual screen.
	void present(FrameBuffer * _pBuffer, const ScreenPart * _parts, u32 _count,
		s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight);

	// Debug trace (M64P_VR_TRACE=<picture>): logs what the frames around that
	// picture do: display lists, walks, color images, clears, presents.
	bool tracing() const { return m_trace; }
	void trace(const char * _format, ...);

private:
	Presenter() = default;

	struct BufferRecord
	{
		bool immersive = false;   // drawn with the eyes' own views
		bool stereo = false;      // drawn once per eye
		m64p_vr_view views[2];    // views the immersive picture was drawn with
		u64 frameId = 0;          // and their frame_id
		u32 width = 0, height = 0;  // picture size in N64 pixels
		bool cpuPicture = false;  // the CPU wrote it since (noteCpuPicture)
	};

	void _readSettings(bool _logChange);
	void _lockFrame();
	void _presentScreen(const BufferRecord * _record, const ScreenPart * _parts, u32 _count,
		s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight);
	void _presentImmersive(FrameBuffer * _pBuffer, const BufferRecord & _record);
	bool _drawEye(u32 _eye, bool _stereo, const ScreenPart * _parts, u32 _count,
		s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight);
	bool _acquireEye(u32 _eye, graphics::ObjectHandle & _fbo);
	void _drawPicker(const graphics::ObjectHandle & _fbo);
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
	std::chrono::steady_clock::time_point m_nextSettingsRead;
	bool m_enabled = false;
	bool m_session = false;
	f32 m_aspect = 4.0f / 3.0f;   // of the last picture on the screen
	f32 m_ipd = 0.063f;           // metres, from the eye positions
	u32 m_presented = 0;
	u32 m_presentedImmersive = 0;

	// Game frames: the pose is locked from the first display list after a new
	// picture was shown, so every list and both eyes of a frame share it.
	m64p_vr_frame m_frame{};
	ImmersiveSetup m_setup;
	bool m_haveFrame = false;
	bool m_needLock = true;
	u32 m_presentsSinceLock = 0;
	u32 m_lastPresented = 0;
	StereoMode m_mode = StereoMode::Off;

	// Immersive while the game draws 3D; back to the screen after 3 frames
	// without, to immersive after 20 with.
	bool m_immersive = true;
	u32 m_framesWithPerspective = 0;
	u32 m_framesWithoutPerspective = 0;

	std::map<u32, BufferRecord> m_records;
	// Clearing: once per game frame, when the left eye walk first selects a
	// picture. Games may select the same picture many times in a list, so the
	// right eye walk clears at the same selections (counted per walk) as the
	// left one, not each time.
	std::set<u32> m_clearedThisFrame;
	std::set<u32> m_clearSelections;
	Eye m_selectionEye = Eye::Mono;
	u32 m_selections = 0;

	u32 m_traceFrom = 0;
	bool m_trace = false;
	void _updateTrace();
};

} // namespace vr
