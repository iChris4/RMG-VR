#ifndef VR_GRAPHICS_H
#define VR_GRAPHICS_H

// GLideN64's settings that apply while a game runs, for a frontend's menu (the Graphics tab of RMG's
// VR menu: VRAgent_GetGraphics, VRAgent_SetGraphics):
// - a change waits in a queue. At the first VI 0.3 s after the last one, it is set in `config`, the
//   settings are validated and VR's forced values applied again (Presenter::applyConfigOverrides),
//   and GLideN64 rebuilds its frame buffers, textures and shaders as after its settings window
//   (DisplayWindow::restart). While emulation is paused there is no VI: the queue waits.
// - It is saved one key at a time, for all games (GLideN64.ini) or for this game (its section of
//   GLideN64.custom.ini), so that the values VR forces never reach the files (GLideNUI/VRSettings.h).
//   For all games, a key this game's section sets is only saved: its value stays in use in this game.
// On the emulation thread, outside display lists.

#include <chrono>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Types.h"
#include "VR/VRAgentApi.h"

namespace vr {

class Graphics
{
public:
	static Graphics & get();

	// A game starts: the files are read again when next listed, and the queue is dropped
	void gameStarted();
	// GLideN64's settings window wrote the files: they are read again when next listed. Any thread.
	void filesChanged();

	int list(vragent_graphics_info & _info, vragent_graphics_setting * _out, u32 _max);
	int set(const char * _key, f32 _value, int _target);

	// At the start of a VI update. true when GLideN64 restarted for queued changes: that VI is done.
	bool applyPending();

private:
	Graphics() = default;
	void _read();
	void _queue(size_t _key, f32 _value);

	std::mutex m_mutex;
	bool m_read = false;
	int m_gameSection = VRAGENT_GRAPHICS_SECTION_NONE;
	std::string m_gameGroup;
	std::vector<f32> m_global;        // per key: all games' value
	std::vector<f32> m_game;          // this game's section's
	std::vector<bool> m_hasGame;
	std::vector<std::pair<size_t, f32>> m_pending;
	std::chrono::steady_clock::time_point m_lastSet;
	u32 m_restarts = 0;
	u32 m_lastRestartMs = 0;
};

} // namespace vr

#endif // VR_GRAPHICS_H
