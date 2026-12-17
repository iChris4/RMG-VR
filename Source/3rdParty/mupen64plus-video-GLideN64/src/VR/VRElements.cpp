#include "VRElements.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "Combiner.h"
#include "gDP.h"
#include "gSP.h"
#include "Log.h"
#include "Textures.h"
#include "Graphics/CombinerProgram.h"
#include "VR/VRAgent.h"
#include "VR/VRCoreApi.h"
#include "VR/VRKeys.h"

namespace vr {

namespace {

// Fill mode rects and copy mode draws do not use the combiner
constexpr u64 FillColorMark = 0x8000000000000000ull;
constexpr u64 CopyModeMark = 0x4000000000000000ull;
constexpr u64 FrameBufferMark = 0xFB00000000000000ull;

u64 _milliseconds()
{
	using namespace std::chrono;
	return static_cast<u64>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

const char * _kindName(ElementKind _kind)
{
	switch (_kind) {
	case ElementKind::Scene: return "Scene";
	case ElementKind::Inset: return "Inset";
	case ElementKind::Flat: return "Flat";
	case ElementKind::TexRect: return "TexRect";
	case ElementKind::FillRect: return "FillRect";
	default: return "None";
	}
}

const char * _kindText(ElementKind _kind)
{
	switch (_kind) {
	case ElementKind::Scene: return "3D";
	case ElementKind::Inset: return "3D inset";
	case ElementKind::Flat: return "flat tris";
	case ElementKind::TexRect: return "tex rect";
	case ElementKind::FillRect: return "fill rect";
	default: return "?";
	}
}

const char * _placementName(Placement _placement)
{
	switch (_placement) {
	case Placement::Scene: return "Scene";
	case Placement::Screen: return "Screen";
	case Placement::Background: return "Background";
	case Placement::WholeView: return "WholeView";
	case Placement::Hidden: return "Hidden";
	case Placement::Backdrop: return "Backdrop";
	default: return "Auto";
	}
}

const char * _placementText(Placement _placement)
{
	switch (_placement) {
	case Placement::Scene: return "world";
	case Placement::Screen: return "screen";
	case Placement::Background: return "background";
	case Placement::WholeView: return "whole view";
	case Placement::Hidden: return "hidden";
	case Placement::Backdrop: return "backdrop";
	default: return "auto";
	}
}

const char * _matchName(Match _match)
{
	switch (_match) {
	case Match::Texture: return "Texture";
	case Match::Combiner: return "Combiner";
	default: return "TextureCombiner";
	}
}

const char * _matchText(Match _match)
{
	switch (_match) {
	case Match::Texture: return "tex";
	case Match::Combiner: return "cmb";
	default: return "tex+cmb";
	}
}

// A rule's depth filter in the rules file: a seventh field, absent for Any
const char * _depthName(DepthFilter _depth)
{
	switch (_depth) {
	case DepthFilter::On: return "DepthCompareOn";
	case DepthFilter::Off: return "DepthCompareOff";
	default: return "";
	}
}

const char * _depthText(DepthFilter _depth)
{
	switch (_depth) {
	case DepthFilter::On: return ", z on";
	case DepthFilter::Off: return ", z off";
	default: return "";
	}
}

// A 64-bit key in 8 hex digits, for the picker's text
u32 _short(u64 _value)
{
	return static_cast<u32>(_value ^ (_value >> 32));
}

const char * _backgroundName(BackgroundMode _mode)
{
	switch (_mode) {
	case BackgroundMode::Fill: return "Fill";
	case BackgroundMode::Scale: return "Scale";
	case BackgroundMode::Stretch: return "Stretch";
	case BackgroundMode::Sphere: return "Sphere";
	case BackgroundMode::Tile: return "Tile";
	default: return "Black";
	}
}

// The FlatMode values: immersive in 3D scenes, always the screen, always immersive
const char * const ModeNames[] = { "Auto", "Screen", "Immersive" };

int _modeFromName(const std::string & _name)
{
	for (int i = 0; i < 3; ++i) {
		if (_name == ModeNames[i])
			return i;
	}
	return -1;
}

// The game's settings that only the frontend sets, for the log
std::string _gameViewText(int _mode, bool _haveHeight, f32 _height, bool _haveForward, f32 _forward)
{
	char height[24] = "default", forward[24] = "default";
	if (_haveHeight)
		std::snprintf(height, sizeof(height), "%.2f m", _height);
	if (_haveForward)
		std::snprintf(forward, sizeof(forward), "%.2f m", _forward);
	char text[96];
	std::snprintf(text, sizeof(text), "mode %s, camera height %s, forward %s",
		_mode >= 0 ? ModeNames[_mode] : "default", height, forward);
	return text;
}

template <typename T>
bool _parse(const std::string & _name, T _count, const char * (*_nameOf)(T), T & _value)
{
	for (u32 i = 0; i < static_cast<u32>(_count); ++i) {
		const T value = static_cast<T>(i);
		if (_name == _nameOf(value)) {
			_value = value;
			return true;
		}
	}
	return false;
}

ElementKind _kindCount() { return static_cast<ElementKind>(static_cast<u32>(ElementKind::FillRect) + 1); }
Placement _placementCount() { return static_cast<Placement>(static_cast<u32>(Placement::Backdrop) + 1); }

// Placements a rule can ask for, in the order the picker steps through them
const Placement s_rulePlacements[] = {
	Placement::Auto, Placement::Screen, Placement::Background, Placement::Backdrop, Placement::WholeView,
	Placement::Hidden
};
constexpr int RulePlacementCount = static_cast<int>(sizeof(s_rulePlacements) / sizeof(s_rulePlacements[0]));

// Scripted keys for tests (M64P_VR_KEYS="frame:keys,..."): the keypad keys
// as typed (*, 0-9, '.', '-', '+'), pressed on that game frame.
Key _keyOf(char _c, bool & _valid)
{
	_valid = true;
	switch (_c) {
	case '*': return Key::Picker;
	case '4': return Key::Previous;
	case '6': return Key::Next;
	case '8': return Key::PlaceNext;
	case '2': return Key::PlacePrevious;
	case '5': return Key::Match;
	case '0': return Key::Clear;
	case '.': return Key::Scope;
	case '7': return Key::BackgroundPrevious;
	case '9': return Key::BackgroundNext;
	case '1': return Key::Smaller;
	case '3': return Key::Larger;
	case '-': return Key::WorldSmaller;
	case '+': return Key::WorldLarger;
	default: _valid = false; return Key::Spare;
	}
}

} // namespace

static_assert(static_cast<u32>(Key::Count) == 15, "Elements::KeyCount");

bool Signature::matches(const Signature & _draw, Match _match) const
{
	if (kind != _draw.kind || after3D != _draw.after3D)
		return false;
	switch (_match) {
	case Match::Texture: return texture == _draw.texture;
	case Match::Combiner: return combiner == _draw.combiner;
	default: return texture == _draw.texture && combiner == _draw.combiner;
	}
}

bool Elements::Rule::matches(const Signature & _draw, bool _depthCompare) const
{
	if (depth != DepthFilter::Any && (depth == DepthFilter::On) != _depthCompare)
		return false;
	return signature.matches(_draw, match);
}

Elements & Elements::get()
{
	static Elements elements;
	return elements;
}

// ------------------------------------------------------------- game file

void Elements::startGame(const char * _romName)
{
	std::string name = _romName != nullptr ? _romName : "";
	for (char & c : name) {
		const bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_';
		if (!keep)
			c = '_';
	}
	while (!name.empty() && name.back() == ' ')
		name.pop_back();
	while (!name.empty() && name.front() == ' ')
		name.erase(name.begin());
	if (name.empty())
		name = "UNKNOWN";

	m_romName = name;
	m_rules.clear();
	m_fileRules.clear();
	m_edits.clear();
	m_editsDropped = 0;
	Agent::get().reset();
	m_backgroundMode = BackgroundMode::Black;
	m_backgroundScale = 1.0f;
	m_unitsPerMeter = 0.0f;
	m_flatMode = -1;
	m_haveCameraHeight = m_haveCameraForward = false;
	m_cameraHeight = m_cameraForward = 0.0f;
	m_frame.clear();
	m_last.clear();
	m_picker = false;
	m_haveSelection = false;
	m_frames = 0;
	m_script.clear();
	m_testFile = std::getenv("M64P_VR_RULES_DIR") != nullptr;
	m_gameSection = !m_testFile && coreApi().GameSection != nullptr ? coreApi().GameSection() : std::string();
	m_gameSavePending = false;
	m_nextGameSync = 0;
	m_notice.clear();
	m_noticeUntil = 0;
	m_listFrame = 0;
	_load();
	_loadGame();
	LOG(LOG_MINIMAL, "VR: %u element rules for %s; background %s x%.2f, %s units/m, %s (game settings in %s)",
		static_cast<u32>(m_rules.size()), m_romName.c_str(), _backgroundName(m_backgroundMode), m_backgroundScale,
		m_unitsPerMeter > 0.0f ? std::to_string(m_unitsPerMeter).c_str() : "default",
		_gameViewText(m_flatMode, m_haveCameraHeight, m_cameraHeight, m_haveCameraForward, m_cameraForward).c_str(),
		m_testFile ? "the test file" : (m_gameSection.empty() ? "nowhere" : m_gameSection.c_str()));

	// Tests: picker keys on given frames
	if (const char * script = std::getenv("M64P_VR_KEYS")) {
		std::stringstream list(script);
		std::string item;
		while (std::getline(list, item, ',')) {
			const size_t colon = item.find(':');
			if (colon == std::string::npos)
				continue;
			ScriptedKeys keys;
			keys.frame = static_cast<u32>(std::strtoul(item.substr(0, colon).c_str(), nullptr, 10));
			keys.keys = item.substr(colon + 1);
			m_script.push_back(keys);
		}
	}
}

std::string Elements::_path() const
{
	std::string dir;
	if (const char * testDir = std::getenv("M64P_VR_RULES_DIR")) {
		dir = testDir;
	} else {
		const char * config = coreApi().UserConfigPath != nullptr ? coreApi().UserConfigPath() : nullptr;
		if (config == nullptr || config[0] == 0)
			return std::string();
		dir = config;
		if (dir.back() != '/' && dir.back() != '\\')
			dir += '/';
		dir += "GLideN64-VR";
	}
	if (dir.back() != '/' && dir.back() != '\\')
		dir += '/';
	return dir + m_romName + ".ini";
}

void Elements::_load()
{
	const std::string path = _path();
	std::ifstream file(path);
	if (!file.is_open())
		return;

	std::string line, section;
	while (std::getline(file, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.empty() || line[0] == '#' || line[0] == ';')
			continue;
		if (line[0] == '[') {
			section = line;
			continue;
		}
		if (section == "[Game]" && m_testFile) {
			const size_t equal = line.find('=');
			if (equal == std::string::npos)
				continue;
			const std::string key = line.substr(0, equal);
			const std::string value = line.substr(equal + 1);
			if (key == "BackgroundMode")
				_parse(value, BackgroundMode::Count, _backgroundName, m_backgroundMode);
			else if (key == "BackgroundScale")
				m_backgroundScale = std::max(1.0f, std::min(static_cast<f32>(std::atof(value.c_str())), 8.0f));
			else if (key == "UnitsPerMeter")
				m_unitsPerMeter = std::max(0.0f, static_cast<f32>(std::atof(value.c_str())));
			else if (key == "Mode")
				m_flatMode = _modeFromName(value);
			else if (key == "CameraHeight") {
				m_cameraHeight = std::max(-10.0f, std::min(static_cast<f32>(std::atof(value.c_str())), 10.0f));
				m_haveCameraHeight = true;
			} else if (key == "CameraForward") {
				m_cameraForward = std::max(-10.0f, std::min(static_cast<f32>(std::atof(value.c_str())), 10.0f));
				m_haveCameraForward = true;
			}
		} else if (section == "[Elements]") {
			// kind after3D texture combiner match placement [depth filter]
			std::stringstream fields(line);
			std::string kind, texture, combiner, match, placement, depth;
			int after3D = 0;
			if (!(fields >> kind >> after3D >> texture >> combiner >> match >> placement))
				continue;
			Rule rule;
			if (!_parse(kind, _kindCount(), _kindName, rule.signature.kind) ||
				!_parse(match, Match::Count, _matchName, rule.match) ||
				!_parse(placement, _placementCount(), _placementName, rule.placement) ||
				rule.placement == Placement::Auto)
				continue;
			if (fields >> depth && !_parse(depth, DepthFilter::Count, _depthName, rule.depth))
				continue;   // a filter this build doesn't know: not the rule it was
			rule.signature.after3D = after3D != 0;
			rule.signature.texture = std::strtoull(texture.c_str(), nullptr, 16);
			rule.signature.combiner = std::strtoull(combiner.c_str(), nullptr, 16);
			m_rules.push_back(rule);
		}
	}
	_sortRules();
	m_fileRules = m_rules;
}

bool Elements::_save(const std::vector<Rule> & _rules) const
{
	const std::string path = _path();
	if (path.empty())
		return false;
	std::error_code error;
	std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
	std::ofstream file(path, std::ios::trunc);
	if (!file.is_open()) {
		LOG(LOG_WARNING, "VR: cannot write %s", path.c_str());
		return false;
	}
	char text[256];
	file << "# GLideN64 VR element rules for " << m_romName << ", written by the element picker\n";
	if (m_testFile) {
		file << "[Game]\n";
		file << "BackgroundMode=" << _backgroundName(m_backgroundMode) << "\n";
		std::snprintf(text, sizeof(text), "BackgroundScale=%.2f\nUnitsPerMeter=%.3g\n", m_backgroundScale, m_unitsPerMeter);
		file << text;
		if (m_flatMode >= 0)
			file << "Mode=" << ModeNames[m_flatMode] << "\n";
		if (m_haveCameraHeight) {
			std::snprintf(text, sizeof(text), "CameraHeight=%.3g\n", m_cameraHeight);
			file << text;
		}
		if (m_haveCameraForward) {
			std::snprintf(text, sizeof(text), "CameraForward=%.3g\n", m_cameraForward);
			file << text;
		}
	}
	file << "[Elements]\n";
	file << "# kind after3D texture combiner match placement [DepthCompareOn|DepthCompareOff]\n";
	for (const Rule & rule : _rules) {
		std::snprintf(text, sizeof(text), "%s %d %016" PRIX64 " %016" PRIX64 " %s %s%s%s\n", _kindName(rule.signature.kind),
			rule.signature.after3D ? 1 : 0, rule.signature.texture, rule.signature.combiner,
			_matchName(rule.match), _placementName(rule.placement), rule.depth != DepthFilter::Any ? " " : "",
			_depthName(rule.depth));
		file << text;
	}
	file.close();
	return !file.fail();
}

// ------------------------------------------------------- game settings

namespace {
const char * const KeyBackgroundMode = "VR_BackgroundMode";
const char * const KeyBackgroundScale = "VR_BackgroundScale";
const char * const KeyUnitsPerMeter = "VR_UnitsPerMeter";
const char * const KeyMode = "VR_Mode";
const char * const KeyCameraHeight = "VR_CameraHeight";
const char * const KeyCameraForward = "VR_CameraForward";
}

// Missing keys are the defaults: the frontend writes only what differs
void Elements::_loadGame()
{
	const CoreApi & api = coreApi();
	if (m_testFile || m_gameSection.empty() || api.GetGameString == nullptr || api.GetGameFloat == nullptr)
		return;   // test file: read with the rules; no section: the keys' changes stay for the session
	BackgroundMode mode = BackgroundMode::Black;
	f32 scale = 1.0f, unitsPerMeter = 0.0f;
	std::string name;
	if (api.GetGameString(m_gameSection, KeyBackgroundMode, name))
		_parse(name, BackgroundMode::Count, _backgroundName, mode);
	float value = 0.0f;
	if (api.GetGameFloat(m_gameSection, KeyBackgroundScale, value) && value > 0.0f)
		scale = std::max(1.0f, std::min(value, 8.0f));
	if (api.GetGameFloat(m_gameSection, KeyUnitsPerMeter, value))
		unitsPerMeter = std::max(0.0f, value);
	m_backgroundMode = mode;
	m_backgroundScale = scale;
	m_unitsPerMeter = unitsPerMeter;

	// Set in the frontend's game settings, never by the picker
	m_flatMode = api.GetGameString(m_gameSection, KeyMode, name) ? _modeFromName(name) : -1;
	m_haveCameraHeight = api.GetGameFloat(m_gameSection, KeyCameraHeight, value);
	m_cameraHeight = m_haveCameraHeight ? std::max(-10.0f, std::min(value, 10.0f)) : 0.0f;
	m_haveCameraForward = api.GetGameFloat(m_gameSection, KeyCameraForward, value);
	m_cameraForward = m_haveCameraForward ? std::max(-10.0f, std::min(value, 10.0f)) : 0.0f;
}

// Into the config at once, to the file at the next sync
void Elements::_saveGame()
{
	if (m_testFile) {
		_save(m_fileRules);   // not the agent's unsaved edits
		return;
	}
	const CoreApi & api = coreApi();
	if (m_gameSection.empty() || api.SetGameString == nullptr || api.SetGameFloat == nullptr)
		return;
	api.SetGameString(m_gameSection, KeyBackgroundMode, _backgroundName(m_backgroundMode));
	api.SetGameFloat(m_gameSection, KeyBackgroundScale, m_backgroundScale);
	api.SetGameFloat(m_gameSection, KeyUnitsPerMeter, m_unitsPerMeter);
	m_gameSavePending = true;
}

// Every second: changes written to the file, and those the frontend made read
void Elements::_syncGame()
{
	const u64 now = _milliseconds();
	if (now < m_nextGameSync)
		return;
	m_nextGameSync = now + 1000;
	if (m_gameSavePending && coreApi().SaveGameSection != nullptr)
		coreApi().SaveGameSection(m_gameSection);
	m_gameSavePending = false;
	const std::string before = _gameViewText(m_flatMode, m_haveCameraHeight, m_cameraHeight, m_haveCameraForward, m_cameraForward);
	_loadGame();
	const std::string after = _gameViewText(m_flatMode, m_haveCameraHeight, m_cameraHeight, m_haveCameraForward, m_cameraForward);
	if (after != before)
		LOG(LOG_MINIMAL, "VR: game settings changed: %s", after.c_str());
}

void Elements::_notice(const char * _format, ...)
{
	char text[160];
	va_list args;
	va_start(args, _format);
	std::vsnprintf(text, sizeof(text), _format, args);
	va_end(args);
	m_notice = text;
	m_noticeUntil = _milliseconds() + 3000;
	m_noticeDuration = 3000;
	++m_noticeSerial;
	LOG(LOG_MINIMAL, "%s", text);   // the notices start with "VR"
}

void Elements::notice(const std::string & _text, u32 _duration)
{
	m_notice = _text.substr(0, 159);
	m_noticeUntil = _milliseconds() + _duration;
	m_noticeDuration = _duration;
	++m_noticeSerial;
}

bool Elements::overlayOn() const
{
	if (m_frontend)
		return false;   // the frontend shows them
	return m_picker || (!m_notice.empty() && _milliseconds() < m_noticeUntil);
}

// ---------------------------------------------------------------- rules

// Rules matching more of the signature come first; with the same match, those
// with a depth filter
void Elements::_sortRules()
{
	auto key = [](const Rule & _rule) {
		return static_cast<u32>(_rule.match) * 2 + (_rule.depth == DepthFilter::Any ? 1 : 0);
	};
	std::stable_sort(m_rules.begin(), m_rules.end(), [&key](const Rule & _a, const Rule & _b) {
		return key(_a) < key(_b);
	});
}

const Elements::Rule * Elements::_rule(const Signature & _draw, bool _depthCompare) const
{
	for (const Rule & rule : m_rules) {
		if (rule.matches(_draw, _depthCompare))
			return &rule;
	}
	return nullptr;
}

Elements::Rule * Elements::_exactRule(const Signature & _signature)
{
	for (Rule & rule : m_rules) {
		if (rule.signature == _signature)
			return &rule;
	}
	return nullptr;
}

f32 Elements::unitsPerMeter(f32 _configured)
{
	m_configuredUnitsPerMeter = _configured;
	return m_unitsPerMeter > 0.0f ? m_unitsPerMeter : _configured;
}

void Elements::cameraOffset(const f32 _configured[3], f32 _offset[3]) const
{
	_offset[0] = _configured[0];
	_offset[1] = m_haveCameraHeight ? m_cameraHeight : _configured[1];
	_offset[2] = m_haveCameraForward ? -m_cameraForward : _configured[2];
}

// ---------------------------------------------------------------- draws

Signature Elements::_signature(ElementKind _kind, bool _after3D, int * _tile) const
{
	Signature signature;
	signature.kind = _kind;
	signature.after3D = _after3D;
	if (_tile != nullptr)
		*_tile = -1;
	if (gDP.otherMode.cycleType == G_CYC_FILL) {
		signature.combiner = FillColorMark | gDP.fillColor.color;
		return signature;
	}
	signature.combiner = gDP.otherMode.cycleType == G_CYC_COPY ? CopyModeMark : gDP.combine.mux;

	const graphics::CombinerProgram * combiner = currentCombiner();
	const TextureCache & cache = textureCache();
	for (u32 t = 0; t < 2; ++t) {
		if (combiner == nullptr || !combiner->usesTile(t) || cache.current[t] == nullptr)
			continue;
		const CachedTexture * texture = cache.current[t];
		// A frame buffer used as a texture has no fixed contents: its size
		signature.texture = texture->frameBufferTexture != CachedTexture::fbNone
			? FrameBufferMark | (static_cast<u64>(texture->width) << 16) | texture->height
			: texture->crc;
		if (_tile != nullptr)
			*_tile = static_cast<int>(t);
		break;
	}
	return signature;
}

Placement Elements::draw(ElementKind _kind, bool _after3D, bool _leftEye, Placement _automatic, const f32 _bounds[4],
	u32 _vertices)
{
	int tile = -1;
	const Signature signature = _signature(_kind, _after3D, &tile);
	const bool depthCompare = gDP.otherMode.depthCompare != 0;

	if (_leftEye) {
		Entry * entry = nullptr;
		for (Entry & e : m_frame) {
			if (e.signature == signature) {
				entry = &e;
				break;
			}
		}
		if (entry == nullptr && m_frame.size() < MaxEntries) {
			m_frame.emplace_back();
			entry = &m_frame.back();
			entry->signature = signature;
			entry->automatic = _automatic;
			entry->depthCompare = depthCompare;
			entry->bounds[0] = entry->bounds[1] = 1e9f;
			entry->bounds[2] = entry->bounds[3] = -1e9f;
			const CachedTexture * texture = tile >= 0 ? textureCache().current[tile] : nullptr;
			if (texture != nullptr) {
				entry->texWidth = texture->width;
				entry->texHeight = texture->height;
				entry->texFormat = texture->format;
				entry->texBits = texture->size;
				entry->texAddress = texture->address;
				entry->texFrameBuffer = texture->frameBufferTexture != CachedTexture::fbNone;
			}
		}
		if (entry != nullptr) {
			++entry->draws;
			if (_bounds[0] <= _bounds[2] && _bounds[1] <= _bounds[3]) {
				entry->bounds[0] = std::min(entry->bounds[0], _bounds[0]);
				entry->bounds[1] = std::min(entry->bounds[1], _bounds[1]);
				entry->bounds[2] = std::max(entry->bounds[2], _bounds[2]);
				entry->bounds[3] = std::max(entry->bounds[3], _bounds[3]);
			}
		}
	}

	const Rule * rule = _rule(signature, depthCompare);
	Placement result = rule != nullptr ? rule->placement : Placement::Auto;
	Agent & agent = Agent::get();
	const bool previewed = agent.previewHides(signature);
	if (previewed)
		result = Placement::Hidden;
	if (_leftEye && agent.recording())
		_record(signature, tile, _automatic, rule, previewed, result, _bounds, _vertices);

	// The picked element as highlighted, with all the draws its rule would
	// match; not in a pick's picture, which must see the draws as they are
	if (!agent.picking() && _highlightHides(signature, depthCompare))
		result = Placement::Hidden;
	if (agent.recording())
		agent.noteDraw(_leftEye, result != Placement::Hidden);
	if (agent.picking())
		agent.pickDraw(_leftEye, signature, _automatic, result == Placement::Auto ? _automatic : result, depthCompare,
			_bounds);
	return result;
}

bool Elements::_highlightHides(const Signature & _draw, bool _depthCompare) const
{
	if (!m_picker || !m_haveSelection || m_highlight == VRAGENT_HIGHLIGHT_NONE)
		return false;
	const Rule * picked = nullptr;
	for (const Rule & r : m_rules) {
		if (r.signature == m_selected) {
			picked = &r;
			break;
		}
	}
	const bool selected = picked != nullptr ? picked->matches(_draw, _depthCompare) : m_selected.matches(_draw, m_match);
	switch (m_highlight) {
	case VRAGENT_HIGHLIGHT_HIDE: return selected;
	case VRAGENT_HIGHLIGHT_ONLY: return !selected;
	default: return selected && m_blinkOff;
	}
}

void Elements::_record(const Signature & _signature, int _tile, Placement _automatic, const Rule * _rule, bool _previewed,
	Placement _result, const f32 _bounds[4], u32 _vertices) const
{
	vragent_draw draw{};
	draw.signature.kind = static_cast<int32_t>(_signature.kind);
	draw.signature.after_3d = _signature.after3D ? 1 : 0;
	draw.signature.texture = _signature.texture;
	draw.signature.combiner = _signature.combiner;
	draw.automatic = static_cast<int32_t>(_automatic);
	draw.rule = _rule != nullptr ? static_cast<int32_t>(_rule->placement) : VRAGENT_PLACE_AUTO;
	draw.rule_match = _rule != nullptr ? static_cast<int32_t>(_rule->match) : -1;
	draw.rule_session = _rule != nullptr && _rule->edited ? 1 : 0;
	draw.previewed = _previewed ? 1 : 0;
	draw.placement = static_cast<int32_t>(_result == Placement::Auto ? _automatic : _result);
	for (u32 i = 0; i < 4; ++i)
		draw.bounds[i] = _bounds[i];
	draw.viewport[0] = gSP.viewport.x;
	draw.viewport[1] = gSP.viewport.y;
	draw.viewport[2] = gSP.viewport.width;
	draw.viewport[3] = gSP.viewport.height;
	draw.vertices = _vertices;
	draw.color_image = gDP.colorImage.address;
	draw.color_width = gDP.colorImage.width;
	draw.cycle_type = gDP.otherMode.cycleType;
	draw.mux = gDP.combine.mux;
	draw.other_mode_h = gDP.otherMode.h;
	draw.other_mode_l = gDP.otherMode.l;
	draw.fill_color = gDP.fillColor.color;
	draw.tex_tile = _tile;
	const CachedTexture * texture = _tile >= 0 ? textureCache().current[_tile] : nullptr;
	if (texture != nullptr) {
		draw.tex_address = texture->address;
		draw.tex_width = texture->width;
		draw.tex_height = texture->height;
		draw.tex_format = texture->format;
		draw.tex_bits = texture->size;
		draw.tex_palette = texture->palette;
		draw.tex_frame_buffer = texture->frameBufferTexture != CachedTexture::fbNone ? 1 : 0;
	}
	Agent::get().record(draw);
}

void Elements::endFrame()
{
	++m_frames;
	Agent::get().frameStarted();
	if (!m_frame.empty()) {
		m_last.swap(m_frame);
		m_frame.clear();
		m_listFrame = m_frames;
	}
	// Both eyes of a frame blink together: 0.4 s shown, 0.2 s hidden
	m_blinkOff = _milliseconds() % 600 >= 400;
}

// ---------------------------------------------------------------- picker

bool Elements::_listed(const Entry & _entry) const
{
	return m_all || _entry.signature.kind != ElementKind::Scene;
}

const Elements::Entry * Elements::_selectedEntry() const
{
	if (!m_haveSelection)
		return nullptr;
	for (const Entry & entry : m_last) {
		if (entry.signature == m_selected)
			return &entry;
	}
	return nullptr;
}

void Elements::_select(int _step)
{
	std::vector<const Entry *> listed;
	for (const Entry & entry : m_last) {
		if (_listed(entry))
			listed.push_back(&entry);
	}
	if (listed.empty())
		return;
	int index = -1;
	for (size_t i = 0; i < listed.size(); ++i) {
		if (m_haveSelection && listed[i]->signature == m_selected)
			index = static_cast<int>(i);
	}
	const int count = static_cast<int>(listed.size());
	if (index < 0)
		index = _step >= 0 ? 0 : count - 1;
	else
		index = ((index + _step) % count + count) % count;
	m_selected = listed[index]->signature;
	m_haveSelection = true;
	if (const Rule * rule = _exactRule(m_selected))
		m_match = rule->match;
}

void Elements::_setPlacement(int _step)
{
	if (!m_haveSelection)
		return;
	_dropEdits();
	Rule * rule = _exactRule(m_selected);
	int index = 0;
	if (rule != nullptr) {
		for (int i = 0; i < RulePlacementCount; ++i) {
			if (s_rulePlacements[i] == rule->placement)
				index = i;
		}
	}
	index = ((index + _step) % RulePlacementCount + RulePlacementCount) % RulePlacementCount;
	const Placement placement = s_rulePlacements[index];
	if (placement == Placement::Auto) {
		_clearRule();
		return;
	}
	if (rule == nullptr) {
		Rule added;
		added.signature = m_selected;
		added.match = m_match;
		m_rules.push_back(added);
		rule = &m_rules.back();
	}
	rule->placement = placement;
	_sortRules();
	_save(m_rules);
	_savedByPicker();
}

void Elements::_setMatch()
{
	m_match = static_cast<Match>((static_cast<u32>(m_match) + 1) % static_cast<u32>(Match::Count));
	if (!m_haveSelection || _exactRule(m_selected) == nullptr)
		return;
	_dropEdits();
	if (Rule * rule = _exactRule(m_selected)) {
		rule->match = m_match;
		_sortRules();
		_save(m_rules);
		_savedByPicker();
	}
}

void Elements::_clearRule()
{
	if (!m_haveSelection)
		return;
	_dropEdits();
	const size_t before = m_rules.size();
	m_rules.erase(std::remove_if(m_rules.begin(), m_rules.end(),
		[this](const Rule & _rule) { return _rule.signature == m_selected; }), m_rules.end());
	if (m_rules.size() != before) {
		_save(m_rules);
		_savedByPicker();
	}
}

// ------------------------------------------------------- agent session

void Elements::_applyEdits()
{
	m_rules = m_fileRules;
	for (const Rule & edit : m_edits) {
		auto rule = std::find_if(m_rules.begin(), m_rules.end(),
			[&edit](const Rule & _rule) { return _rule.signature == edit.signature; });
		if (edit.placement == Placement::Auto) {
			if (rule != m_rules.end())
				m_rules.erase(rule);
			continue;
		}
		if (rule == m_rules.end()) {
			m_rules.push_back(edit);
			rule = m_rules.end() - 1;
		}
		rule->match = edit.match;
		rule->placement = edit.placement;
		rule->depth = edit.depth;
		rule->edited = true;
	}
	_sortRules();
}

void Elements::_dropEdits()
{
	if (m_edits.empty())
		return;
	m_edits.clear();
	m_rules = m_fileRules;
	++m_editsDropped;
	LOG(LOG_MINIMAL, "VR: element picker change: the agent's unsaved rule edits are dropped");
}

void Elements::_savedByPicker()
{
	m_fileRules = m_rules;
}

void Elements::agentRules(std::vector<vragent_rule> & _rules) const
{
	_rules.clear();
	auto add = [&_rules](const Rule & _rule, Placement _placement, int _origin) {
		vragent_rule rule{};
		rule.signature.kind = static_cast<int32_t>(_rule.signature.kind);
		rule.signature.after_3d = _rule.signature.after3D ? 1 : 0;
		rule.signature.texture = _rule.signature.texture;
		rule.signature.combiner = _rule.signature.combiner;
		rule.match = static_cast<int32_t>(_rule.match);
		rule.placement = static_cast<int32_t>(_placement);
		rule.origin = _origin;
		rule.depth = static_cast<int32_t>(_rule.depth);
		_rules.push_back(rule);
	};
	for (const Rule & rule : m_rules)
		add(rule, rule.placement, rule.edited ? 1 : 0);
	for (const Rule & edit : m_edits) {
		if (edit.placement != Placement::Auto)
			continue;
		for (const Rule & file : m_fileRules) {
			if (file.signature == edit.signature)
				add(file, Placement::Auto, 2);
		}
	}
}

void Elements::agentSetRule(const Signature & _signature, Match _match, Placement _placement, DepthFilter _depth)
{
	const Rule * file = nullptr;
	for (const Rule & rule : m_fileRules) {
		if (rule.signature == _signature)
			file = &rule;
	}
	// An edit that gives the file's rule back is none
	const bool asFile = _placement == Placement::Auto ? file == nullptr
		: file != nullptr && file->match == _match && file->placement == _placement && file->depth == _depth;
	auto edit = std::find_if(m_edits.begin(), m_edits.end(),
		[&_signature](const Rule & _rule) { return _rule.signature == _signature; });
	if (asFile) {
		if (edit != m_edits.end())
			m_edits.erase(edit);
	} else if (edit != m_edits.end()) {
		edit->match = _match;
		edit->placement = _placement;
		edit->depth = _depth;
	} else {
		Rule added;
		added.signature = _signature;
		added.match = _match;
		added.placement = _placement;
		added.depth = _depth;
		added.edited = true;
		m_edits.push_back(added);
	}
	_applyEdits();
}

int Elements::agentSave()
{
	if (_path().empty())
		return VRAGENT_ERROR_STATE;
	std::vector<Rule> rules = m_rules;
	for (Rule & rule : m_rules)
		rule.edited = false;
	if (!_save(m_rules)) {
		m_rules.swap(rules);
		return VRAGENT_ERROR_IO;
	}
	m_fileRules = m_rules;
	m_edits.clear();
	LOG(LOG_MINIMAL, "VR: the agent saved %u element rules for %s", static_cast<u32>(m_rules.size()), m_romName.c_str());
	return 0;
}

void Elements::agentDiscard()
{
	m_edits.clear();
	m_rules = m_fileRules;
}

// ------------------------------------------------------ frontend's picker

namespace {
vragent_signature _toAgent(const Signature & _signature)
{
	vragent_signature signature{};
	signature.kind = static_cast<int32_t>(_signature.kind);
	signature.after_3d = _signature.after3D ? 1 : 0;
	signature.texture = _signature.texture;
	signature.combiner = _signature.combiner;
	return signature;
}
}

void Elements::agentElements(std::vector<vragent_element> & _elements) const
{
	_elements.clear();
	_elements.reserve(m_last.size());
	for (const Entry & entry : m_last) {
		vragent_element element{};
		element.signature = _toAgent(entry.signature);
		element.draws = entry.draws;
		element.automatic = static_cast<int32_t>(entry.automatic);
		for (u32 i = 0; i < 4; ++i)
			element.bounds[i] = entry.bounds[i];
		element.depth_compare = entry.depthCompare ? 1 : 0;
		const Rule * rule = _rule(entry.signature, entry.depthCompare);
		element.rule = rule != nullptr ? static_cast<int32_t>(rule->placement) : VRAGENT_PLACE_AUTO;
		element.rule_match = rule != nullptr ? static_cast<int32_t>(rule->match) : -1;
		element.rule_depth = rule != nullptr ? static_cast<int32_t>(rule->depth) : VRAGENT_DEPTH_ANY;
		element.rule_exact = rule != nullptr && rule->signature == entry.signature ? 1 : 0;
		element.rule_session = rule != nullptr && rule->edited ? 1 : 0;
		element.tex_width = entry.texWidth;
		element.tex_height = entry.texHeight;
		element.tex_format = entry.texFormat;
		element.tex_bits = entry.texBits;
		element.tex_frame_buffer = entry.texFrameBuffer ? 1 : 0;
		element.tex_address = entry.texAddress;
		_elements.push_back(element);
	}
}

void Elements::agentPicker(vragent_picker & _picker) const
{
	_picker.flags = (m_picker ? VRAGENT_PICKER_ON : 0u) | (m_haveSelection ? VRAGENT_PICKER_SELECTION : 0u) |
		(m_all ? VRAGENT_PICKER_ALL : 0u) | (m_frontend ? VRAGENT_PICKER_FRONTEND : 0u);
	if (m_haveSelection)
		_picker.selected = _toAgent(m_selected);
	_picker.match = static_cast<int32_t>(m_match);
	_picker.highlight = m_highlight;
	_picker.list_frame = m_listFrame;
	_picker.open_requests = m_openRequests;
	_picker.notice_serial = m_noticeSerial;
	_picker.notice_ms = m_noticeDuration;
	const size_t length = std::min(m_notice.size(), sizeof(_picker.notice) - 1);
	std::memcpy(_picker.notice, m_notice.data(), length);
	_picker.notice[length] = 0;
}

void Elements::agentSetPicker(const vragent_picker & _picker, u32 _fields, const Signature & _selected)
{
	if ((_fields & VRAGENT_SET_FRONTEND) != 0) {
		const bool frontend = (_picker.flags & VRAGENT_PICKER_FRONTEND) != 0;
		if (frontend != m_frontend)
			LOG(LOG_MINIMAL, "VR: the frontend %s the element picker and the notices", frontend ? "shows" : "no longer shows");
		m_frontend = frontend;
	}
	if ((_fields & VRAGENT_SET_ALL) != 0)
		m_all = (_picker.flags & VRAGENT_PICKER_ALL) != 0;
	if ((_fields & VRAGENT_SET_HIGHLIGHT) != 0)
		m_highlight = _picker.highlight;
	if ((_fields & VRAGENT_SET_SELECTION) != 0) {
		m_haveSelection = (_picker.flags & VRAGENT_PICKER_SELECTION) != 0;
		if (m_haveSelection) {
			m_selected = _selected;
			if (const Rule * rule = _exactRule(m_selected))
				m_match = rule->match;
		}
	}
	if ((_fields & VRAGENT_SET_MATCH) != 0)
		m_match = static_cast<Match>(_picker.match);
	if ((_fields & VRAGENT_SET_ON) != 0) {
		const bool on = (_picker.flags & VRAGENT_PICKER_ON) != 0;
		if (on != m_picker)
			LOG(LOG_MINIMAL, "VR: element picker %s (frontend)", on ? "on" : "off");
		m_picker = on;
	}
}

int Elements::userSetRule(const Signature & _signature, Match _match, Placement _placement, DepthFilter _depth)
{
	if (_path().empty())
		return VRAGENT_ERROR_STATE;
	_dropEdits();
	if (_placement == Placement::Auto) {
		m_rules.erase(std::remove_if(m_rules.begin(), m_rules.end(),
			[&_signature](const Rule & _rule) { return _rule.signature == _signature; }), m_rules.end());
	} else {
		Rule * rule = _exactRule(_signature);
		if (rule == nullptr) {
			Rule added;
			added.signature = _signature;
			m_rules.push_back(added);
			rule = &m_rules.back();
		}
		rule->match = _match;
		rule->placement = _placement;
		rule->depth = _depth;
		rule->edited = false;
	}
	_sortRules();
	if (!_save(m_rules)) {
		m_rules = m_fileRules;
		return VRAGENT_ERROR_IO;
	}
	_savedByPicker();
	if (m_haveSelection && m_selected == _signature)
		m_match = _match;
	LOG(LOG_MINIMAL, "VR: element rule %s %s %016" PRIX64 " %016" PRIX64 ": %s on %s%s (the user's, saved)",
		_kindName(_signature.kind), _signature.after3D ? "after3D" : "before3D", _signature.texture, _signature.combiner,
		_placementName(_placement), _matchName(_match), _depthText(_depth));
	return 0;
}

void Elements::gameSettings(vragent_game_settings & _settings) const
{
	_settings.background_mode = static_cast<int32_t>(m_backgroundMode);
	_settings.background_scale = m_backgroundScale;
	_settings.units_per_meter = m_unitsPerMeter;
	_settings.configured_units_per_meter = m_configuredUnitsPerMeter;
	_settings.flat_mode = m_flatMode;
	_settings.have_camera_height = m_haveCameraHeight ? 1 : 0;
	_settings.camera_height = m_cameraHeight;
	_settings.have_camera_forward = m_haveCameraForward ? 1 : 0;
	_settings.camera_forward = m_cameraForward;
	_settings.stored = m_testFile ? VRAGENT_STORED_TEST_FILE
		: (m_gameSection.empty() ? VRAGENT_STORED_NOWHERE : VRAGENT_STORED_CONFIG);
}

void Elements::setGameSettings(const vragent_game_settings & _settings)
{
	const BackgroundMode mode = static_cast<BackgroundMode>(_settings.background_mode);
	const f32 scale = std::max(1.0f, std::min(_settings.background_scale, 8.0f));
	const f32 unitsPerMeter = _settings.units_per_meter > 0.0f ? std::min(_settings.units_per_meter, 100000.0f) : 0.0f;
	if (mode == m_backgroundMode && scale == m_backgroundScale && unitsPerMeter == m_unitsPerMeter)
		return;
	m_backgroundMode = mode;
	m_backgroundScale = scale;
	m_unitsPerMeter = unitsPerMeter;
	_saveGame();
	LOG(LOG_MINIMAL, "VR: game settings from the frontend: background %s x%.2f, %s units/m", _backgroundName(m_backgroundMode),
		m_backgroundScale, m_unitsPerMeter > 0.0f ? std::to_string(m_unitsPerMeter).c_str() : "default");
}

void Elements::pollKeys()
{
	bool down[static_cast<int>(Key::Count)] = {};
	const bool read = readKeys(down);

	// Scripted presses for tests, once on their frame
	std::string scripted;
	for (const ScriptedKeys & keys : m_script) {
		if (keys.frame == m_frames && m_scriptDone != m_frames)
			scripted += keys.keys;
	}
	if (!scripted.empty())
		m_scriptDone = m_frames;

	const u64 now = _milliseconds();
	std::vector<Key> pressed;
	for (char c : scripted) {
		bool valid = false;
		const Key key = _keyOf(c, valid);
		if (valid)
			pressed.push_back(key);
	}
	if (read) {
		for (int i = 0; i < static_cast<int>(Key::Count); ++i) {
			const Key key = static_cast<Key>(i);
			const bool repeats = key == Key::Previous || key == Key::Next || key == Key::Smaller || key == Key::Larger ||
				key == Key::WorldSmaller || key == Key::WorldLarger;
			if (down[i] && !m_down[i]) {
				pressed.push_back(key);
				m_repeatAt[i] = now + 400;
			} else if (down[i] && repeats && now >= m_repeatAt[i]) {
				pressed.push_back(key);
				m_repeatAt[i] = now + 80;
			}
			m_down[i] = down[i];
		}
	}

	for (Key key : pressed) {
		if (key == Key::Picker) {
			m_picker = !m_picker;
			if (m_picker && !m_haveSelection)
				_select(1);
			// the frontend's menu opens (or closes) with it
			if (m_frontend)
				++m_openRequests;
			LOG(LOG_MINIMAL, "VR: element picker %s", m_picker ? "on" : "off");
			if (m_picker)
				_logList();
			continue;
		}
		// The game's settings, at any time
		switch (key) {
		case Key::BackgroundPrevious:
		case Key::BackgroundNext: {
			const u32 count = static_cast<u32>(BackgroundMode::Count);
			const u32 step = key == Key::BackgroundNext ? 1 : count - 1;
			m_backgroundMode = static_cast<BackgroundMode>((static_cast<u32>(m_backgroundMode) + step) % count);
			_saveGame();
			_notice("VR background: %s x%.2f   (7 9 mode, 1 3 size)", _backgroundName(m_backgroundMode), m_backgroundScale);
			continue;
		}
		case Key::Smaller:
		case Key::Larger:
			m_backgroundScale *= key == Key::Larger ? 1.1f : 1.0f / 1.1f;
			m_backgroundScale = std::max(1.0f, std::min(m_backgroundScale, 8.0f));
			_saveGame();
			_notice("VR background: %s x%.2f   (7 9 mode, 1 3 size)", _backgroundName(m_backgroundMode), m_backgroundScale);
			continue;
		case Key::WorldSmaller:
		case Key::WorldLarger: {
			// More game units per metre makes the world smaller
			const f32 current = m_unitsPerMeter > 0.0f ? m_unitsPerMeter : m_configuredUnitsPerMeter;
			m_unitsPerMeter = current * (key == Key::WorldSmaller ? 1.1f : 1.0f / 1.1f);
			m_unitsPerMeter = std::max(0.01f, std::min(m_unitsPerMeter, 100000.0f));
			_saveGame();
			_notice("VR world scale: %.4g units/m   (- + to change)", m_unitsPerMeter);
			continue;
		}
		default:
			break;
		}
		if (!m_picker)
			continue;
		switch (key) {
		case Key::Previous: _select(-1); break;
		case Key::Next: _select(1); break;
		case Key::PlaceNext: _setPlacement(1); break;
		case Key::PlacePrevious: _setPlacement(-1); break;
		case Key::Match: _setMatch(); break;
		case Key::Clear: _clearRule(); break;
		case Key::Scope:
			m_all = !m_all;
			if (const Entry * entry = _selectedEntry()) {
				if (!_listed(*entry))
					_select(1);
			}
			break;
		default:
			break;
		}
	}
	_syncGame();
}

// The last frame's elements, in the log: to find them in the picker or in the game's file
void Elements::_logList() const
{
	u32 index = 0;
	for (const Entry & entry : m_last) {
		const Signature & s = entry.signature;
		const Rule * rule = _rule(s, entry.depthCompare);
		LOG(LOG_MINIMAL, "VR:  element %u: %s %s %016" PRIX64 " %016" PRIX64 ", %u draws, %.0f,%.0f - %.0f,%.0f, auto %s%s%s",
			++index, _kindName(s.kind), s.after3D ? "after3D" : "before3D", s.texture, s.combiner, entry.draws,
			entry.bounds[0], entry.bounds[1], entry.bounds[2], entry.bounds[3], _placementName(entry.automatic),
			rule != nullptr ? ", rule " : "", rule != nullptr ? _placementName(rule->placement) : "");
	}
}

void Elements::status(std::vector<std::string> & _lines) const
{
	_lines.clear();
	if (!m_picker) {
		if (overlayOn())
			_lines.push_back(m_notice);
		return;
	}
	char text[160];

	u32 count = 0, index = 0;
	for (const Entry & entry : m_last) {
		if (!_listed(entry))
			continue;
		++count;
		if (m_haveSelection && entry.signature == m_selected)
			index = count;
	}
	std::snprintf(text, sizeof(text), "VR elements %u/%u (%s)", index, count, m_all ? "2D+3D" : "2D");
	_lines.emplace_back(text);

	const Entry * entry = _selectedEntry();
	if (!m_haveSelection) {
		_lines.emplace_back("nothing picked");
	} else {
		const Signature & s = m_selected;
		if (entry != nullptr) {
			std::snprintf(text, sizeof(text), "%s %s 3D, %u draw%s, %.0fx%.0f at %.0f,%.0f", _kindText(s.kind),
				s.after3D ? "after" : "before", entry->draws, entry->draws == 1 ? "" : "s",
				entry->bounds[2] - entry->bounds[0], entry->bounds[3] - entry->bounds[1], entry->bounds[0], entry->bounds[1]);
		} else {
			std::snprintf(text, sizeof(text), "%s %s 3D, not drawn now", _kindText(s.kind), s.after3D ? "after" : "before");
		}
		_lines.emplace_back(text);
		std::snprintf(text, sizeof(text), "tex %08X  cmb %08X", _short(s.texture), _short(s.combiner));
		_lines.emplace_back(text);

		const Rule * exact = nullptr;
		for (const Rule & r : m_rules) {
			if (r.signature == s)
				exact = &r;
		}
		const Rule * applied = _rule(s, entry != nullptr && entry->depthCompare);
		const Placement automatic = entry != nullptr ? entry->automatic : Placement::Auto;
		if (exact != nullptr) {
			std::snprintf(text, sizeof(text), "place: %s (rule on %s%s, auto %s)", _placementText(exact->placement),
				_matchText(exact->match), _depthText(exact->depth), _placementText(automatic));
		} else if (applied != nullptr) {
			std::snprintf(text, sizeof(text), "place: %s (other rule, auto %s)", _placementText(applied->placement),
				_placementText(automatic));
		} else {
			std::snprintf(text, sizeof(text), "place: auto = %s (new rule on %s)", _placementText(automatic),
				_matchText(m_match));
		}
		_lines.emplace_back(text);
	}

	std::snprintf(text, sizeof(text), "bg %s x%.2f   world %.3g units/m", _backgroundName(m_backgroundMode),
		m_backgroundScale, m_unitsPerMeter > 0.0f ? m_unitsPerMeter : m_configuredUnitsPerMeter);
	_lines.emplace_back(text);
	_lines.emplace_back("4 6 pick  8 2 place  5 match  0 auto  . 3D");
	_lines.emplace_back("7 9 bg  1 3 bg size  - + world  * close");
}

} // namespace vr
