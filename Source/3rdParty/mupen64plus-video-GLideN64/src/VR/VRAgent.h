#pragma once

// The agent server's side of the element system (VRAgentApi.h): captures of
// the draws vr::Elements places, and previews that hide some of them. The
// rules session is in vr::Elements. Everything runs on the thread of the
// display lists, where the frontend's agent calls the exports between them,
// except the preview, which may be set from any thread (to clear it when the
// agent server stops).

#include <atomic>
#include <mutex>
#include <vector>

#include "Types.h"
#include "VR/VRAgentApi.h"
#include "VR/VRElements.h"

namespace vr {

class Agent
{
public:
	static Agent & get();

	// ROM start and close: no capture, no preview
	void reset();
	// vr::Elements::endFrame: a game frame starts
	void frameStarted();

	bool recording() const { return m_state == State::Recording; }
	// A draw placed in the left eye's walk; frame and index are filled in
	void record(vragent_draw & _draw);

	bool previewHides(const Signature & _signature) const;

	// The exports
	int capture(u32 _frames);
	int draws(u32 _first, vragent_draw * _out, u32 _count) const;
	int setPreview(int _mode, const vragent_matcher * _matchers, u32 _count);
	void info(vragent_info & _info) const;

private:
	Agent() = default;

	enum class State { None = 0, Waiting, Recording, Done };

	static constexpr u32 MaxFrames = 60;
	static constexpr size_t MaxDraws = 32768;

	State m_state = State::None;
	u32 m_id = 0;
	u32 m_frames = 0;           // asked for
	u32 m_frame = 0;            // being recorded
	u32 m_index = 0;            // next draw in it
	u32 m_immersiveFrames = 0;  // frames with draws
	u32 m_dropped = 0;
	std::vector<vragent_draw> m_draws;

	std::atomic<int> m_previewMode{0};
	mutable std::mutex m_previewMutex;
	std::vector<vragent_matcher> m_preview;
};

} // namespace vr
