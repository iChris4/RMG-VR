#pragma once

// The agent server's side of the element system (VRAgentApi.h): captures of
// the draws vr::Elements places, the draw map of a captured picture, and
// previews that hide some draws. The rules session is in vr::Elements.
// Everything runs on the thread of the display lists, where the frontend's
// agent calls the exports between them, except the preview, which may be set
// from any thread (to clear it when the agent server stops).
//
// The draw map (VRAGENT_CAPTURE_DRAW_MAP) tells which draw is on top in each
// cell of each eye's picture, for an issue report's pins. After each draw of
// the picture, the eye walk's frame buffer is scaled down (nearest) into a
// small target the size of the map and read back; the cells that changed
// belong to that draw. The left walk's draws are the recorded ones; the right
// walk draws the same ones in the same order.
//
// The point pick (VRAgent_Pick, for a frontend's picker) tells every draw that
// changed the colour at one point of an eye's picture, top first, cheaply:
// after each draw into the picture in that eye's walk, the frame buffer's pixel
// at the point is blitted into the next pixel of a small history texture, on
// the GPU; the history is read back once, when the picture is shown.

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <vector>

#include "Types.h"
#include "Graphics/ObjectHandle.h"
#include "VR/VRAgentApi.h"
#include "VR/VRElements.h"

struct CachedTexture;
namespace graphics { class PixelReadBuffer; struct VRBackgroundParameters; }

namespace vr {

enum class Eye : u32;

class Agent
{
public:
	static Agent & get();

	// ROM start: no capture, no preview
	void reset();
	// vr::Elements::endFrame: a game frame starts
	void frameStarted();

	bool recording() const { return m_state == State::Recording; }
	// A draw placed in the left eye's walk; frame and index are filled in.
	// With a draw map, only draws into the map's picture are recorded.
	void record(vragent_draw & _draw);

	bool previewHides(const Signature & _signature) const;

	// The draw map. Before each walk (Stereo::setEye):
	void walkStarted(Eye _eye);
	// Elements::draw, after record() for the left eye: a draw into an immersive
	// picture of this walk; _drawn: it is not hidden.
	void noteDraw(bool _leftEye, bool _drawn);
	// GraphicsDrawer, after the GL draw of a batch.
	void afterDraw();
	// Stereo::_warpBackground drew this walk's background back over its
	// picture (_width x _height N64 pixels), seen at infinity from the eye: each
	// cell takes the draw that was on top where the warp takes its colour from
	// (around the window: its edge or row, none in the Black mode), and the
	// warped picture is what the next draw is compared with.
	void backgroundWarped(bool _leftEye, f32 _width, f32 _height, const graphics::VRBackgroundParameters & _params);
	// Presenter::present: a picture is shown.
	void presented(u32 _address, u64 _frameId);

	// A line for the picker's overlay (VRAgent_Notice): Elements shows it.
	void notice(const char * _text, u32 _milliseconds);

	// The point pick. In the pick's picture, draws are not highlighted.
	bool picking() const { return m_pickState == PickState::Recording; }
	// Elements::draw: a draw into an immersive picture in the current walk; _placement as drawn
	// (Hidden: not drawn)
	void pickDraw(bool _leftEye, const Signature & _signature, Placement _automatic, Placement _placement,
		bool _depthCompare, const f32 _bounds[4]);

	// The exports
	int capture(u32 _frames, u32 _flags);
	int draws(u32 _first, vragent_draw * _out, u32 _count) const;
	int drawMap(int _eye, vragent_draw_map * _map, u16 * _cells, u32 _count) const;
	int setPreview(int _mode, const vragent_matcher * _matchers, u32 _count);
	void info(vragent_info & _info) const;
	int pick(int _eye, f32 _u, f32 _v);
	int pickResult(vragent_pick & _pick, vragent_pick_draw * _draws, u32 _max) const;
	int texture(u64 _key, u32 _maxSize, vragent_texture & _info, u8 * _rgba, u32 _bytes);

private:
	Agent() = default;

	enum class State { None = 0, Waiting, Recording, Done };
	enum class PickState { None = 0, Waiting, Recording, Done, NoPicture };

	// A pixel of the pick's history: the point's colour after draw `draw` (-1: before the first)
	struct PickSlot
	{
		s32 draw;
		bool warped;   // the background's warp, crediting the draw it took the colour from
	};
	bool _pickTarget();
	// Blits the point of the current frame buffer into the next slot
	void _pickSample(s32 _draw, bool _warped);
	void _finishPick(PickState _state);
	void _readPick();
	bool _thumbTarget();

	struct EyeMap
	{
		std::vector<u16> cells;
		std::vector<u8> previous;    // the last readback
		bool havePrevious = false;
		u32 mapped = 0;
		u32 samples = 0;
		std::chrono::steady_clock::duration time{};
	};

	bool _startMap();
	void _finishMap(int _state);
	void _releaseTarget();
	// Reads the picture of the current walk back. Without a previous readback (or _draw < 0) it becomes
	// the previous one; otherwise the cells that changed get _draw + 1 and the previous readback is
	// updated, in one pass over the mapped buffer.
	bool _sample(EyeMap & _map, s32 _draw);

	static constexpr u32 MaxFrames = 60;
	static constexpr size_t MaxDraws = 32768;
	static constexpr u32 MaxMapSize = 640;

	State m_state = State::None;
	u32 m_id = 0;
	u32 m_frames = 0;           // asked for
	u32 m_frame = 0;            // being recorded
	u32 m_index = 0;            // next draw in it
	u32 m_immersiveFrames = 0;  // frames with draws
	u32 m_dropped = 0;
	std::vector<vragent_draw> m_draws;

	// The draw map
	bool m_map = false;
	int m_mapState = VRAGENT_MAP_NONE;
	u32 m_mapAddress = 0;       // the picture; 0 until its first draw
	u32 m_pictureWidth = 0, m_pictureHeight = 0;
	u32 m_mapWidth = 0, m_mapHeight = 0;
	u64 m_mapFrameId = 0;
	u32 m_emptyFrames = 0;      // game frames started since the map began recording
	EyeMap m_eyes[2];
	s32 m_lastRecorded = -1;    // the index record() gave the last draw, -1 none
	u32 m_walkStart = 0;        // m_index when the left walk of the display list started
	u32 m_rightIndex = 0;       // the right walk's next draw
	bool m_rightWalk = false;
	s32 m_pendingDraw = -1;     // drawn next, waiting for afterDraw
	u32 m_pendingEye = 0;
	CachedTexture * m_target = nullptr;
	graphics::ObjectHandle m_targetFBO;
	std::unique_ptr<graphics::PixelReadBuffer> m_readBuffer;
	u32 m_bytesPerPixel = 4;

	std::atomic<int> m_previewMode{0};
	mutable std::mutex m_previewMutex;
	std::vector<vragent_matcher> m_preview;

	// The point pick
	static constexpr u32 PickColumns = 256;
	static constexpr u32 PickRows = 64;
	PickState m_pickState = PickState::None;
	u32 m_pickId = 0;
	int m_pickEye = 0;
	f32 m_pickU = 0.0f, m_pickV = 0.0f;
	u32 m_pickAddress = 0;      // the picture; 0 until its first draw
	u32 m_pickWidth = 0, m_pickHeight = 0;
	u32 m_pickFrames = 0;       // game frames started while recording
	std::vector<vragent_pick_draw> m_pickDraws;   // the picture's draws in the eye's walk
	std::vector<PickSlot> m_pickSlots;
	size_t m_pickBase = 0;      // the first slot that counts: after a background warp, the warp's
	s32 m_pickPending = -1;     // the draw drawn next, sampled by afterDraw
	std::vector<vragent_pick_draw> m_pickFound;   // the result, top first
	std::chrono::steady_clock::duration m_pickTime{};
	CachedTexture * m_pickTexture = nullptr;
	graphics::ObjectHandle m_pickFBO;
	std::unique_ptr<graphics::PixelReadBuffer> m_pickRead;
	u32 m_pickBytesPerPixel = 4;

	// Texture thumbnails
	static constexpr u32 MaxThumbSize = 256;
	CachedTexture * m_thumbTexture = nullptr;
	graphics::ObjectHandle m_thumbFBO;
	graphics::ObjectHandle m_thumbSourceFBO;
	std::unique_ptr<graphics::PixelReadBuffer> m_thumbRead;
};

} // namespace vr
