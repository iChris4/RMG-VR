#pragma once

// Per game element rules, and the picker that edits them in the headset.
//
// An element is what a draw shows, known by its signature: the kind of draw,
// the texture and combiner it uses, and whether the frame's 3D came before it.
// A rule overrides the automatic placement of 2D (VRStereo) for the draws that
// match it: on the virtual screen, at infinity as a background, over the whole
// view as the game drew it, or hidden. A rule may also ask the draw's depth
// compare (the render mode's Z_CMP) to be on or off: Rayman 2's dialogue
// letters share their combiner with its water, which compares depth. Rules
// are kept per game in <user config>/GLideN64-VR/<ROM name>.ini.
//
// The game's settings (background mode and size, world scale) are kept with
// the frontend's settings for the game, in its section of the core config
// (RMG's game settings, keys VR_*), where the frontend can edit them too:
// they are read again every second.
//
// Keys, on the numeric keypad (Num Lock on) while the emulator window has the
// focus. The game's settings, at any time (a notice shows the new value):
//   7 / 9   background mode: previous / next
//   1 / 3   background size: smaller / larger
//   - / +   world scale (units per metre): smaller / larger
// The picker, which works on the elements of the last frame:
//   *       picker on / off
//   4 / 6   previous / next element (the picked one blinks)
//   8 / 2   its placement: next / previous
//   5       what the rule matches: texture and combiner, texture, combiner
//   0       back to the automatic placement
//   .       list the 2D elements only, or the 3D ones too
// Every change is saved at once.
//
// Tests: M64P_VR_RULES_DIR=<dir> keeps the rules and the game's settings in
// <dir>/<ROM name>.ini instead, the settings in its [Game] section.
//
// The frontend's agent (VRAgentApi.h) edits rules in a session: its edits
// apply at once over the file's rules and are written only when it saves. A
// change made with the picker drops them (the user's change wins).
//
// A frontend's window or VR menu works on the picker's state through the same
// API (version 4): the list of the last frame's elements, the selection and how
// it is highlighted, the user's rule changes (saved at once, as with the keys)
// and the game's settings. When the frontend shows the picker itself
// (VRAGENT_PICKER_FRONTEND), no text is drawn in the eyes: the picker key asks
// the frontend to open its menu, and notices are handed to it.

#include <string>
#include <vector>

#include "Types.h"
#include "VR/VRAgentApi.h"

namespace vr {

// What a draw is (SPVertex::vrKind for vertices).
enum class ElementKind : u8
{
	None = 0,   // not moved by vr::Stereo
	Scene,      // 3D in the game camera's view
	Inset,      // 3D in a small viewport (OoT's A button)
	Flat,       // orthographic triangles
	TexRect,    // texture rectangle
	FillRect,   // fill rectangle
};

enum class Placement : u8
{
	Auto = 0,     // no rule: the automatic placement
	Scene,        // 3D in the world (automatic only)
	Screen,       // on the virtual screen
	Background,   // at infinity
	WholeView,    // over the eye's whole view, as the game drew it
	Hidden,
	Backdrop,     // at infinity, only what the game drew: the background mode
	              // does not fill the view around it (a title screen's picture)
};

enum class Match : u8 { TextureCombiner = 0, Texture, Combiner, Count };

// A rule's condition on the draw's depth compare (VRAGENT_DEPTH_*)
enum class DepthFilter : u8 { Any = 0, On, Off, Count };

// How a background fills the view outside the game camera's window.
enum class BackgroundMode : u8
{
	Black = 0,  // nothing
	Fill,       // the background's mean colour
	Scale,      // the picture larger (background size)
	Stretch,    // the picture's edges drawn out
	Sphere,     // a dome continuing the picture's rows
	Tile,       // a picture that repeats (a tiled sky) continued all around; else Sphere
	Count
};

struct Signature
{
	ElementKind kind = ElementKind::None;
	bool after3D = false;
	u64 texture = 0;    // the texture's cache key; 0 without texture
	u64 combiner = 0;   // the combiner mux; fill rects: the fill colour

	bool operator==(const Signature & _other) const
	{
		return kind == _other.kind && after3D == _other.after3D && texture == _other.texture && combiner == _other.combiner;
	}
	bool matches(const Signature & _draw, Match _match) const;
};

class Elements
{
public:
	static Elements & get();

	// At ROM start: loads the game's rules.
	void startGame(const char * _romName);

	// Once per VI: the picker's keys.
	void pollKeys();

	// At the start of each game frame: the frame that ended becomes the list.
	void endFrame();

	// A draw into an immersive picture in the current walk: notes its element
	// (left eye walk) and gives the placement its rule asks for, Auto if none.
	// While the picker blinks the element, or the agent's preview hides it,
	// Hidden. _bounds: in N64 pixels of the picture (x0, y0, x1, y1), as the
	// game drew it. _vertices: how many it draws, for the agent's captures.
	Placement draw(ElementKind _kind, bool _after3D, bool _leftEye, Placement _automatic, const f32 _bounds[4],
		u32 _vertices);

	// The game's settings. _configured: the [VR] UnitsPerMeter.
	f32 unitsPerMeter(f32 _configured);
	BackgroundMode backgroundMode() const { return m_backgroundMode; }
	f32 backgroundScale() const { return m_backgroundScale; }
	// _configured: the [VR] FlatMode (0 = immersive in 3D scenes, 1 = always
	// the screen, 2 = always immersive)
	int flatMode(int _configured) const { return m_flatMode >= 0 ? m_flatMode : _configured; }
	// The game camera's offset in metres (x, up, back): _configured holds the
	// [VR] CameraHeight and CameraForward, which the game's own replace
	void cameraOffset(const f32 _configured[3], f32 _offset[3]) const;

	// The picker's text, a line each, or a notice of a setting just changed;
	// empty when there is neither.
	bool pickerOn() const { return m_picker; }
	bool overlayOn() const;
	void status(std::vector<std::string> & _lines) const;
	// A notice of the frontend's (an issue report saved), shown like the
	// picker's for _duration milliseconds
	void notice(const std::string & _text, u32 _duration);

	// The frontend's picker (VRAgentApi.h version 4)
	void agentElements(std::vector<vragent_element> & _elements) const;
	void agentPicker(vragent_picker & _picker) const;
	// _selected: the picker's selected signature, checked (with VRAGENT_SET_SELECTION and a selection)
	void agentSetPicker(const vragent_picker & _picker, u32 _fields, const Signature & _selected);
	// 0, VRAGENT_ERROR_STATE (no rules file) or VRAGENT_ERROR_IO
	int userSetRule(const Signature & _signature, Match _match, Placement _placement, DepthFilter _depth);
	void gameSettings(vragent_game_settings & _settings) const;
	void setGameSettings(const vragent_game_settings & _settings);

	// The agent's side (VRAgentApi.h)
	bool gameStarted() const { return !m_romName.empty(); }
	const std::string & romName() const { return m_romName; }
	std::string rulesPath() const { return _path(); }
	u32 ruleCount() const { return static_cast<u32>(m_rules.size()); }
	u32 fileRuleCount() const { return static_cast<u32>(m_fileRules.size()); }
	u32 editCount() const { return static_cast<u32>(m_edits.size()); }
	u32 editsDropped() const { return m_editsDropped; }
	u32 frames() const { return m_frames; }
	void agentRules(std::vector<vragent_rule> & _rules) const;
	// Placement::Auto removes the signature's rule
	void agentSetRule(const Signature & _signature, Match _match, Placement _placement, DepthFilter _depth);
	// 0, VRAGENT_ERROR_STATE (no rules file) or VRAGENT_ERROR_IO
	int agentSave();
	void agentDiscard();

private:
	Elements() = default;

	struct Rule
	{
		Signature signature;
		Match match = Match::TextureCombiner;
		Placement placement = Placement::Auto;
		DepthFilter depth = DepthFilter::Any;
		bool edited = false;   // an agent edit, not saved

		bool matches(const Signature & _draw, bool _depthCompare) const;
	};
	struct Entry
	{
		Signature signature;
		u32 draws = 0;
		Placement automatic = Placement::Auto;
		f32 bounds[4] = {};
		bool depthCompare = false;   // its first draw's
		// its first draw's texture
		u32 texWidth = 0, texHeight = 0, texFormat = 0, texBits = 0, texAddress = 0;
		bool texFrameBuffer = false;
	};

	// The picked element as highlighted (VRAGENT_HIGHLIGHT_*): whether this draw is hidden for it
	bool _highlightHides(const Signature & _draw, bool _depthCompare) const;

	// _tile: the tile whose texture is in the signature, -1 none
	Signature _signature(ElementKind _kind, bool _after3D, int * _tile = nullptr) const;
	void _record(const Signature & _signature, int _tile, Placement _automatic, const Rule * _rule, bool _previewed,
		Placement _result, const f32 _bounds[4], u32 _vertices) const;
	// The rules in effect: the file's, with the agent's edits
	void _applyEdits();
	// Before a picker change: the file's rules again
	void _dropEdits();
	// After the picker saved: what the file has
	void _savedByPicker();
	const Rule * _rule(const Signature & _draw, bool _depthCompare) const;
	Rule * _exactRule(const Signature & _signature);
	void _sortRules();
	bool _listed(const Entry & _entry) const;
	void _logList() const;
	const Entry * _selectedEntry() const;
	void _select(int _step);
	void _setPlacement(int _step);
	void _setMatch();
	void _clearRule();
	void _load();
	bool _save(const std::vector<Rule> & _rules) const;
	std::string _path() const;
	// The game's settings (see above)
	void _loadGame();
	void _saveGame();
	void _syncGame();
	void _notice(const char * _format, ...);

	std::string m_romName;
	std::vector<Rule> m_rules;         // in effect, most specific first
	std::vector<Rule> m_fileRules;     // as in the file
	std::vector<Rule> m_edits;         // the agent's; Placement::Auto removes
	u32 m_editsDropped = 0;
	BackgroundMode m_backgroundMode = BackgroundMode::Black;
	f32 m_backgroundScale = 1.0f;
	f32 m_unitsPerMeter = 0.0f;        // 0: the [VR] setting
	int m_flatMode = -1;               // -1: the [VR] setting
	bool m_haveCameraHeight = false;   // else the [VR] setting
	bool m_haveCameraForward = false;
	f32 m_cameraHeight = 0.0f;
	f32 m_cameraForward = 0.0f;
	f32 m_configuredUnitsPerMeter = 100.0f;
	std::string m_gameSection;         // in the core config; empty: none
	bool m_testFile = false;           // M64P_VR_RULES_DIR
	bool m_gameSavePending = false;
	u64 m_nextGameSync = 0;            // milliseconds
	std::string m_notice;
	u64 m_noticeUntil = 0;
	u32 m_noticeSerial = 0;
	u32 m_noticeDuration = 0;
	bool m_frontend = false;           // the frontend shows the picker and the notices
	u32 m_openRequests = 0;            // picker key presses while it does
	int m_highlight = VRAGENT_HIGHLIGHT_BLINK;
	u32 m_listFrame = 0;               // m_frames when m_last was filled

	// Elements of the frame being drawn, and of the last one
	std::vector<Entry> m_frame;
	std::vector<Entry> m_last;

	bool m_picker = false;
	bool m_all = false;                // list 3D elements too
	bool m_haveSelection = false;
	Signature m_selected;
	Match m_match = Match::TextureCombiner;  // for a new rule

	static constexpr size_t MaxEntries = 512;
	u32 m_frames = 0;                  // game frames since the start
	bool m_blinkOff = false;

	// Keys: down state, and when a held key repeats
	static constexpr u32 KeyCount = 15;
	bool m_down[KeyCount] = {};
	u64 m_repeatAt[KeyCount] = {};
	// Tests: keys pressed on given frames (M64P_VR_KEYS="frame:keys,...")
	struct ScriptedKeys { u32 frame; std::string keys; };
	std::vector<ScriptedKeys> m_script;
	u32 m_scriptDone = ~0u;
};

} // namespace vr
