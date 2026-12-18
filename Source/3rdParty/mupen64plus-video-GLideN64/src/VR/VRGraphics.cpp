#include "VRGraphics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "Config.h"
#include "DisplayWindow.h"
#include "Log.h"
#include "PluginAPI.h"
#include "RSP.h"
#include "VR/VRPresenter.h"

// GLideNUI is built with the mupen64plus API's GLideNUI option, and always for the Zilmar API
#if defined(M64P_GLIDENUI) || !defined(MUPENPLUSAPI)
#define VR_GRAPHICS_FILES 1
#include "GLideNUI/VRSettings.h"
#endif

namespace vr {

namespace {

// The keys a frontend's menu may change: those of GLideN64's settings window that apply while a
// game runs and mean something in the headset. Left out: what VR forces (threaded video, vsync, frame
// buffer emulation, overscan), window sizes, aspect ratio, the OSD, hotkeys, paths and caches.
struct Key
{
	const char * name;   // as in GLideN64.ini
	u32 * whole;
	f32 * real;
	f32 min, max;
};

const Key KEYS[] = {
	{"frameBufferEmulation/nativeResFactor", &config.frameBufferEmulation.nativeResFactor, nullptr, 0, 16},
	{"video/multisampling", &config.video.multisampling, nullptr, 0, 16},
	{"video/fxaa", &config.video.fxaa, nullptr, 0, 1},
	{"texture/anisotropy", &config.texture.anisotropy, nullptr, 0, 16},
	{"texture/bilinearMode", &config.texture.bilinearMode, nullptr, 0, 1},
	{"texture/enableHalosRemoval", &config.texture.enableHalosRemoval, nullptr, 0, 1},
	{"textureFilter/txFilterMode", &config.textureFilter.txFilterMode, nullptr, 0, 6},
	{"textureFilter/txEnhancementMode", &config.textureFilter.txEnhancementMode, nullptr, 0, 13},
	{"textureFilter/txDeposterize", &config.textureFilter.txDeposterize, nullptr, 0, 1},
	{"textureFilter/txFilterIgnoreBG", &config.textureFilter.txFilterIgnoreBG, nullptr, 0, 1},
	{"textureFilter/txHiresEnable", &config.textureFilter.txHiresEnable, nullptr, 0, 1},
	{"textureFilter/txHiresFullAlphaChannel", &config.textureFilter.txHiresFullAlphaChannel, nullptr, 0, 1},
	{"generalEmulation/enableLOD", &config.generalEmulation.enableLOD, nullptr, 0, 1},
	{"generalEmulation/enableHWLighting", &config.generalEmulation.enableHWLighting, nullptr, 0, 1},
	{"generalEmulation/enableCoverage", &config.generalEmulation.enableCoverage, nullptr, 0, 1},
	{"generalEmulation/enableInaccurateTextureCoordinates", &config.generalEmulation.enableInaccurateTextureCoordinates,
		nullptr, 0, 1},
	{"video/asyncShaderCompilation", &config.video.asyncShaderCompilation, nullptr, 0, 1},
	{"generalEmulation/enableDitheringQuantization", &config.generalEmulation.enableDitheringQuantization, nullptr, 0, 1},
	{"generalEmulation/enableHiresNoiseDithering", &config.generalEmulation.enableHiresNoiseDithering, nullptr, 0, 1},
	{"generalEmulation/enableDitheringPattern", &config.generalEmulation.enableDitheringPattern, nullptr, 0, 1},
	{"generalEmulation/rdramImageDitheringMode", &config.generalEmulation.rdramImageDitheringMode, nullptr, 0, 3},
	{"gammaCorrection/force", &config.gammaCorrection.force, nullptr, 0, 1},
	{"gammaCorrection/level", nullptr, &config.gammaCorrection.level, 1, 4},
	{"graphics2D/enableNativeResTexrects", &config.graphics2D.enableNativeResTexrects, nullptr, 0, 2},
	{"graphics2D/correctTexrectCoords", &config.graphics2D.correctTexrectCoords, nullptr, 0, 2},
	{"graphics2D/enableTexCoordBounds", &config.graphics2D.enableTexCoordBounds, nullptr, 0, 1},
	{"graphics2D/bgMode", &config.graphics2D.bgMode, nullptr, 0, 1},
	{"frameBufferEmulation/copyToRDRAM", &config.frameBufferEmulation.copyToRDRAM, nullptr, 0, 2},
	{"frameBufferEmulation/copyDepthToRDRAM", &config.frameBufferEmulation.copyDepthToRDRAM, nullptr, 0, 2},
	{"frameBufferEmulation/copyAuxToRDRAM", &config.frameBufferEmulation.copyAuxToRDRAM, nullptr, 0, 1},
	{"frameBufferEmulation/bufferSwapMode", &config.frameBufferEmulation.bufferSwapMode, nullptr, 0, 2},
	{"frameBufferEmulation/fbInfoDisabled", &config.frameBufferEmulation.fbInfoDisabled, nullptr, 0, 1},
	{"frameBufferEmulation/copyFromRDRAM", &config.frameBufferEmulation.copyFromRDRAM, nullptr, 0, 1},
	{"frameBufferEmulation/copyDepthToMainDepthBuffer", &config.frameBufferEmulation.copyDepthToMainDepthBuffer,
		nullptr, 0, 1},
	{"frameBufferEmulation/N64DepthCompare", &config.frameBufferEmulation.N64DepthCompare, nullptr, 0, 2},
	{"frameBufferEmulation/forceDepthBufferClear", &config.frameBufferEmulation.forceDepthBufferClear, nullptr, 0, 1},
};
constexpr size_t KEY_COUNT = sizeof(KEYS) / sizeof(KEYS[0]);
constexpr const char * PER_GAME_KEY = "generalEmulation/enableCustomSettings";
constexpr auto SETTLE_TIME = std::chrono::milliseconds(300);

f32 current(const Key & _key)
{
	return _key.whole != nullptr ? static_cast<f32>(*_key.whole) : *_key.real;
}

void store(const Key & _key, f32 _value)
{
	if (_key.whole != nullptr)
		*_key.whole = static_cast<u32>(std::lround(_value));
	else
		*_key.real = _value;
}

// GLideN64's default for a key the file does not set: the same field of a config reset to defaults
f32 defaultValue(const Key & _key)
{
	static const Config defaults = [] {
		Config fresh;
		fresh.resetToDefaults();
		return fresh;
	}();
	const void * field = _key.whole != nullptr ? static_cast<const void *>(_key.whole) : _key.real;
	const std::ptrdiff_t offset = static_cast<const u8 *>(field) - reinterpret_cast<const u8 *>(&config);
	const u8 * same = reinterpret_cast<const u8 *>(&defaults) + offset;
	return _key.whole != nullptr ? static_cast<f32>(*reinterpret_cast<const u32 *>(same))
		: *reinterpret_cast<const f32 *>(same);
}

const char * targetName(int _target)
{
	switch (_target) {
	case VRAGENT_GRAPHICS_ALL_GAMES:
		return "all games";
	case VRAGENT_GRAPHICS_THIS_GAME:
		return "this game";
	default:
		return "not saved";
	}
}

#ifdef VR_GRAPHICS_FILES
void folders(wchar_t * _ini, wchar_t * _shared)
{
#ifdef M64P_GLIDENUI
	api().GetUserConfigPath(_ini);
	api().GetSharedDataPath(_shared);
#else
	api().FindPluginPath(_ini);
	api().FindPluginPath(_shared);
#endif
}
#endif

} // namespace

Graphics & Graphics::get()
{
	static Graphics graphics;
	return graphics;
}

void Graphics::gameStarted()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_read = false;
	m_pending.clear();
	m_restarts = 0;
	m_lastRestartMs = 0;
}

void Graphics::filesChanged()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_read = false;
}

void Graphics::_read()
{
	m_global.assign(KEY_COUNT, 0.0f);
	m_game.assign(KEY_COUNT, 0.0f);
	m_hasGame.assign(KEY_COUNT, false);
	m_gameSection = VRAGENT_GRAPHICS_SECTION_NONE;
	m_gameGroup.clear();
	for (size_t i = 0; i < KEY_COUNT; ++i)
		m_global[i] = defaultValue(KEYS[i]);
#ifdef VR_GRAPHICS_FILES
	wchar_t ini[PLUGIN_PATH_SIZE] = {};
	wchar_t shared[PLUGIN_PATH_SIZE] = {};
	folders(ini, shared);
	vr_settings_file::Values values;
	vr_settings_file::read(ini, shared, RSP.romname, values);
	m_gameSection = values.gameSection;
	m_gameGroup = values.gameGroup;
	for (size_t i = 0; i < KEY_COUNT; ++i) {
		const auto global = values.global.find(KEYS[i].name);
		if (global != values.global.end())
			m_global[i] = static_cast<f32>(global->second);
		const auto game = values.game.find(KEYS[i].name);
		if (game != values.game.end()) {
			m_hasGame[i] = true;
			m_game[i] = static_cast<f32>(game->second);
		}
	}
#endif
	m_read = true;
}

void Graphics::_queue(size_t _key, f32 _value)
{
	auto it = std::find_if(m_pending.begin(), m_pending.end(),
		[_key](const std::pair<size_t, f32> & _change) { return _change.first == _key; });
	if (it != m_pending.end())
		it->second = _value;
	else
		m_pending.emplace_back(_key, _value);
	m_lastSet = std::chrono::steady_clock::now();
}

int Graphics::list(vragent_graphics_info & _info, vragent_graphics_setting * _out, u32 _max)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (!api().isRomOpen())
		return VRAGENT_ERROR_STATE;
	if (!m_read)
		_read();
	const bool perGame = config.generalEmulation.enableCustomSettings != 0;
	_info.per_game = perGame ? 1 : 0;
	_info.game_section = m_gameSection;
	std::snprintf(_info.game, sizeof(_info.game), "%s", m_gameGroup.c_str());
	_info.max_msaa = dwnd().maxMSAALevel();
	_info.max_anisotropy = dwnd().maxAnisotropy();
	_info.pending = static_cast<u32>(m_pending.size());
	_info.restarts = m_restarts;
	_info.last_restart_ms = m_lastRestartMs;
	const u32 count = std::min<u32>(_max, static_cast<u32>(KEY_COUNT));
	for (u32 i = 0; i < count; ++i) {
		const Key & key = KEYS[i];
		vragent_graphics_setting & out = _out[i];
		std::memset(&out, 0, sizeof(out));
		std::snprintf(out.key, sizeof(out.key), "%s", key.name);
		out.is_float = key.real != nullptr ? 1 : 0;
		out.value = current(key);
		for (const auto & change : m_pending) {
			if (change.first == i)
				out.value = change.second;
		}
		out.global = m_global[i];
		out.has_game = perGame && m_hasGame[i] ? 1 : 0;
		out.game = m_game[i];
		out.min = key.min;
		out.max = key.max;
	}
	return static_cast<int>(KEY_COUNT);
}

int Graphics::set(const char * _key, f32 _value, int _target)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	size_t index = KEY_COUNT;
	for (size_t i = 0; i < KEY_COUNT; ++i) {
		if (std::strcmp(KEYS[i].name, _key) == 0)
			index = i;
	}
	if (index == KEY_COUNT || !(_value >= KEYS[index].min && _value <= KEYS[index].max) ||
		_target < VRAGENT_GRAPHICS_NOT_SAVED || _target > VRAGENT_GRAPHICS_THIS_GAME)
		return VRAGENT_ERROR_INPUT;
	if (!api().isRomOpen())
		return VRAGENT_ERROR_STATE;
	if (!m_read)
		_read();
	const Key & key = KEYS[index];
	if (key.whole != nullptr)
		_value = std::round(_value);
	const bool perGame = config.generalEmulation.enableCustomSettings != 0;
	// for all games, a key this game's section sets: saved for the other games, this game's value stays
	const bool gameWins = _target == VRAGENT_GRAPHICS_ALL_GAMES && perGame && m_hasGame[index];

	int result = 0;
	if (_target != VRAGENT_GRAPHICS_NOT_SAVED) {
#ifdef VR_GRAPHICS_FILES
		wchar_t ini[PLUGIN_PATH_SIZE] = {};
		wchar_t shared[PLUGIN_PATH_SIZE] = {};
		folders(ini, shared);
		std::string error;
		bool written = true;
		if (_target == VRAGENT_GRAPHICS_ALL_GAMES) {
			written = vr_settings_file::write(ini, shared, nullptr, key.name, _value, key.real != nullptr, false, error);
		} else {
			if (!perGame) {
				// "Use per-game settings" on, and the game's own values applied with it
				written = vr_settings_file::write(ini, shared, nullptr, PER_GAME_KEY, 1.0, false, false, error);
				if (written) {
					config.generalEmulation.enableCustomSettings = 1;
					LOG(LOG_MINIMAL, "VR: \"Use per-game settings\" turned on for a change of this game's");
					for (size_t i = 0; i < KEY_COUNT; ++i) {
						if (m_hasGame[i])
							_queue(i, m_game[i]);
					}
				}
			}
			// the all-games value takes the key out of the game's section (nothing to write when it has none)
			const bool same = _value == m_global[index];
			if (written && !(same && !m_hasGame[index]))
				written = vr_settings_file::write(ini, shared, RSP.romname, key.name, _value, key.real != nullptr, same,
					error);
		}
		_read();
		if (!written) {
			LOG(LOG_WARNING, "VR: graphics setting %s not saved (%s): %s", key.name, targetName(_target), error.c_str());
			result = VRAGENT_ERROR_IO;
		}
#else
		LOG(LOG_WARNING, "VR: graphics setting %s not saved: this build has no settings files", key.name);
		result = VRAGENT_ERROR_IO;
#endif
	}
	if (gameWins) {
		if (result == 0) {
			LOG(LOG_MINIMAL, "VR: graphics setting %s = %g (all games), this game keeps its own %g", key.name, _value,
				m_game[index]);
			result = VRAGENT_GRAPHICS_SAVED_ONLY;
		}
		return result;
	}
	_queue(index, _value);
	LOG(LOG_MINIMAL, "VR: graphics setting %s = %g (%s)", key.name, _value, targetName(_target));
	return result;
}

bool Graphics::applyPending()
{
	std::vector<std::pair<size_t, f32>> changes;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_pending.empty() || std::chrono::steady_clock::now() - m_lastSet < SETTLE_TIME)
			return false;
		changes.swap(m_pending);
	}
	std::string applied;
	for (const auto & change : changes) {
		store(KEYS[change.first], change.second);
		char text[96];
		std::snprintf(text, sizeof(text), " %s %g", KEYS[change.first].name, change.second);
		applied += text;
	}
	// as after GLideN64's settings window
	config.validate();
	Presenter::get().applyConfigOverrides();
	const auto start = std::chrono::steady_clock::now();
	DisplayWindow & wnd = dwnd();
	wnd.restart();
	wnd.resizeWindow();
	const u32 ms = static_cast<u32>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - start).count());
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		++m_restarts;
		m_lastRestartMs = ms;
	}
	LOG(LOG_MINIMAL, "VR: graphics settings applied, GLideN64 restarted in %u ms:%s", ms, applied.c_str());
	return true;
}

} // namespace vr
