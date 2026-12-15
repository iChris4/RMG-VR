#include "VRAgent.h"

#include <algorithm>
#include <cstring>

#include "m64p_types.h"

namespace vr {

namespace {

bool _matches(const vragent_matcher & _matcher, const Signature & _signature)
{
	const vragent_signature & s = _matcher.signature;
	if ((_matcher.fields & VRAGENT_FIELD_KIND) != 0 && s.kind != static_cast<int32_t>(_signature.kind))
		return false;
	if ((_matcher.fields & VRAGENT_FIELD_AFTER_3D) != 0 && (s.after_3d != 0) != _signature.after3D)
		return false;
	if ((_matcher.fields & VRAGENT_FIELD_TEXTURE) != 0 && s.texture != _signature.texture)
		return false;
	if ((_matcher.fields & VRAGENT_FIELD_COMBINER) != 0 && s.combiner != _signature.combiner)
		return false;
	return true;
}

bool _toSignature(const vragent_signature & _in, Signature & _out)
{
	if (_in.kind <= VRAGENT_KIND_NONE || _in.kind > VRAGENT_KIND_FILLRECT)
		return false;
	_out.kind = static_cast<ElementKind>(_in.kind);
	_out.after3D = _in.after_3d != 0;
	_out.texture = _in.texture;
	_out.combiner = _in.combiner;
	return true;
}

void _copy(char * _to, size_t _size, const std::string & _from)
{
	const size_t length = std::min(_from.size(), _size - 1);
	std::memcpy(_to, _from.data(), length);
	_to[length] = 0;
}

} // namespace

Agent & Agent::get()
{
	static Agent agent;
	return agent;
}

void Agent::reset()
{
	m_state = State::None;
	m_draws.clear();
	m_draws.shrink_to_fit();
	m_frames = m_frame = m_index = m_immersiveFrames = m_dropped = 0;
	setPreview(0, nullptr, 0);
}

// ----------------------------------------------------------------- capture

int Agent::capture(u32 _frames)
{
	m_draws.clear();
	m_frame = m_index = m_immersiveFrames = m_dropped = 0;
	if (_frames == 0) {
		m_state = State::None;
		m_frames = 0;
		return static_cast<int>(m_id);
	}
	m_frames = std::min(_frames, MaxFrames);
	m_state = State::Waiting;
	return static_cast<int>(++m_id);
}

void Agent::frameStarted()
{
	switch (m_state) {
	case State::Waiting:
		m_state = State::Recording;
		m_frame = m_index = 0;
		break;
	case State::Recording:
		if (m_index > 0)
			++m_immersiveFrames;
		m_index = 0;
		if (++m_frame >= m_frames)
			m_state = State::Done;
		break;
	default:
		break;
	}
}

void Agent::record(vragent_draw & _draw)
{
	_draw.frame = m_frame;
	_draw.index = m_index++;
	if (m_draws.size() < MaxDraws)
		m_draws.push_back(_draw);
	else
		++m_dropped;
}

int Agent::draws(u32 _first, vragent_draw * _out, u32 _count) const
{
	if (_first >= m_draws.size() || _out == nullptr)
		return 0;
	const u32 count = std::min(_count, static_cast<u32>(m_draws.size()) - _first);
	std::copy(m_draws.begin() + _first, m_draws.begin() + _first + count, _out);
	return static_cast<int>(count);
}

// ----------------------------------------------------------------- preview

bool Agent::previewHides(const Signature & _signature) const
{
	if (m_previewMode.load(std::memory_order_relaxed) == 0)
		return false;
	std::lock_guard<std::mutex> lock(m_previewMutex);
	if (m_previewMode.load(std::memory_order_relaxed) == 0)
		return false;
	bool selected = false;
	for (const vragent_matcher & matcher : m_preview) {
		if (_matches(matcher, _signature)) {
			selected = true;
			break;
		}
	}
	return m_previewMode == 1 ? selected : !selected;
}

int Agent::setPreview(int _mode, const vragent_matcher * _matchers, u32 _count)
{
	if (_mode < 0 || _mode > 2)
		return VRAGENT_ERROR_INPUT;
	if (_mode == 0) {
		std::lock_guard<std::mutex> lock(m_previewMutex);
		m_previewMode = 0;
		m_preview.clear();
		return 0;
	}
	if (_matchers == nullptr || _count == 0)
		return VRAGENT_ERROR_INPUT;
	for (u32 i = 0; i < _count; ++i) {
		if ((_matchers[i].fields & (VRAGENT_FIELD_KIND | VRAGENT_FIELD_AFTER_3D | VRAGENT_FIELD_TEXTURE |
			VRAGENT_FIELD_COMBINER)) == 0)
			return VRAGENT_ERROR_INPUT;   // would select every draw
	}
	std::lock_guard<std::mutex> lock(m_previewMutex);
	m_preview.assign(_matchers, _matchers + _count);
	m_previewMode = _mode;
	return 0;
}

void Agent::info(vragent_info & _info) const
{
	const Elements & elements = Elements::get();
	_copy(_info.rom_name, sizeof(_info.rom_name), elements.romName());
	_copy(_info.rules_path, sizeof(_info.rules_path), elements.gameStarted() ? elements.rulesPath() : std::string());
	_info.rules = elements.ruleCount();
	_info.file_rules = elements.fileRuleCount();
	_info.session_edits = elements.editCount();
	_info.session_dropped = elements.editsDropped();
	_info.game_frames = elements.frames();
	_info.capture_state = static_cast<int32_t>(m_state);
	_info.capture_id = m_id;
	_info.capture_frames = m_frames;
	_info.captured_frames = m_state == State::Done ? m_frames : (m_state == State::Recording ? m_frame : 0);
	_info.immersive_frames = m_immersiveFrames;
	_info.draws = static_cast<u32>(m_draws.size());
	_info.dropped = m_dropped;
	std::lock_guard<std::mutex> lock(m_previewMutex);
	_info.preview_mode = m_previewMode;
	_info.preview_matchers = static_cast<u32>(m_preview.size());
}

} // namespace vr

// ----------------------------------------------------------------- exports

extern "C" {

EXPORT int CALL VRAgent_GetVersion(void)
{
	return VRAGENT_VERSION;
}

EXPORT int CALL VRAgent_GetInfo(vragent_info * _info)
{
	if (_info == nullptr || _info->size < sizeof(vragent_info))
		return VRAGENT_ERROR_INPUT;
	const uint32_t size = _info->size;
	std::memset(_info, 0, sizeof(vragent_info));
	_info->size = size;
	vr::Agent::get().info(*_info);
	return 0;
}

EXPORT int CALL VRAgent_Capture(uint32_t _frames)
{
	if (!vr::Elements::get().gameStarted())
		return VRAGENT_ERROR_STATE;
	return vr::Agent::get().capture(_frames);
}

EXPORT int CALL VRAgent_GetDraws(uint32_t _first, vragent_draw * _draws, uint32_t _count)
{
	return vr::Agent::get().draws(_first, _draws, _count);
}

EXPORT int CALL VRAgent_SetPreview(int _mode, const vragent_matcher * _matchers, uint32_t _count)
{
	return vr::Agent::get().setPreview(_mode, _matchers, _count);
}

EXPORT int CALL VRAgent_GetRules(vragent_rule * _rules, uint32_t _max)
{
	std::vector<vragent_rule> rules;
	vr::Elements::get().agentRules(rules);
	if (_rules != nullptr)
		std::copy(rules.begin(), rules.begin() + std::min(static_cast<size_t>(_max), rules.size()), _rules);
	return static_cast<int>(rules.size());
}

EXPORT int CALL VRAgent_SetRule(const vragent_signature * _signature, int _match, int _placement)
{
	vr::Elements & elements = vr::Elements::get();
	if (!elements.gameStarted())
		return VRAGENT_ERROR_STATE;
	vr::Signature signature;
	if (_signature == nullptr || !vr::_toSignature(*_signature, signature) ||
		_match < VRAGENT_MATCH_TEXTURE_COMBINER || _match > VRAGENT_MATCH_COMBINER ||
		_placement == VRAGENT_PLACE_SCENE || _placement < VRAGENT_PLACE_AUTO || _placement > VRAGENT_PLACE_HIDDEN)
		return VRAGENT_ERROR_INPUT;
	elements.agentSetRule(signature, static_cast<vr::Match>(_match), static_cast<vr::Placement>(_placement));
	return 0;
}

EXPORT int CALL VRAgent_SaveRules(void)
{
	vr::Elements & elements = vr::Elements::get();
	if (!elements.gameStarted())
		return VRAGENT_ERROR_STATE;
	return elements.agentSave();
}

EXPORT int CALL VRAgent_DiscardRules(void)
{
	vr::Elements & elements = vr::Elements::get();
	if (!elements.gameStarted())
		return VRAGENT_ERROR_STATE;
	elements.agentDiscard();
	return 0;
}

} // extern "C"
