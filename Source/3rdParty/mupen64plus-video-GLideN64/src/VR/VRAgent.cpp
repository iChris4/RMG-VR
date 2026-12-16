#include "VRAgent.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

#include "m64p_types.h"
#include "FrameBuffer.h"
#include "gDP.h"
#include "Textures.h"
#include "VI.h"
#include "Graphics/Context.h"
#include "Graphics/Parameters.h"
#include "Graphics/PixelBuffer.h"
#include "Graphics/ShaderProgram.h"
#include "VR/VRStereo.h"

using namespace graphics;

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
	// At ROM start the context may be new: a target left by a capture the ROM
	// closed on is forgotten, not deleted
	m_target = nullptr;
	m_targetFBO.reset();
	(void)m_readBuffer.release();
	m_map = false;
	m_mapState = VRAGENT_MAP_NONE;
	m_mapAddress = 0;
	for (EyeMap & eye : m_eyes)
		eye = EyeMap();
	m_pendingDraw = m_lastRecorded = -1;
	setPreview(0, nullptr, 0);
}

// ----------------------------------------------------------------- capture

int Agent::capture(u32 _frames, u32 _flags)
{
	m_draws.clear();
	m_frame = m_index = m_immersiveFrames = m_dropped = 0;
	if (m_map)
		_finishMap(VRAGENT_MAP_NONE);
	m_map = false;
	m_mapState = VRAGENT_MAP_NONE;
	if (_frames == 0) {
		m_state = State::None;
		m_frames = 0;
		return static_cast<int>(m_id);
	}
	if ((_flags & VRAGENT_CAPTURE_DRAW_MAP) != 0) {
		if (!_startMap()) {
			m_state = State::None;
			return VRAGENT_ERROR_STATE;
		}
		_frames = 1;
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
		if (m_map) {
			// One picture: it ends when shown (presented), whatever the frames.
			// Without a draw into an immersive picture, or a picture never
			// shown, it gives up.
			++m_emptyFrames;
			if ((m_mapAddress == 0 && m_emptyFrames >= 3) || m_emptyFrames >= 10) {
				_finishMap(VRAGENT_MAP_NO_PICTURE);
				m_state = State::Done;
			}
			break;
		}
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
	m_lastRecorded = -1;
	if (m_map) {
		if (m_mapState != VRAGENT_MAP_RECORDING)
			return;
		if (m_mapAddress == 0) {
			// the first draw into an immersive picture: the map's picture
			m_mapAddress = _draw.color_image;
			m_pictureWidth = std::max(1u, _draw.color_width);
			m_pictureHeight = VI.height > 0 ? VI.height : m_pictureWidth * 3 / 4;
			m_mapWidth = std::min(MaxMapSize, m_pictureWidth * 2);
			m_mapHeight = std::max(1u, std::min(MaxMapSize,
				(m_mapWidth * m_pictureHeight + m_pictureWidth / 2) / m_pictureWidth));
			for (EyeMap & eye : m_eyes) {
				eye = EyeMap();
				eye.cells.assign(static_cast<size_t>(m_mapWidth) * m_mapHeight, 0);
			}
		} else if (_draw.color_image != m_mapAddress) {
			return;
		}
	}
	_draw.frame = m_frame;
	_draw.index = m_index++;
	if (m_draws.size() < MaxDraws) {
		m_draws.push_back(_draw);
		m_lastRecorded = static_cast<s32>(_draw.index);
	} else {
		++m_dropped;
	}
}

int Agent::draws(u32 _first, vragent_draw * _out, u32 _count) const
{
	if (_first >= m_draws.size() || _out == nullptr)
		return 0;
	const u32 count = std::min(_count, static_cast<u32>(m_draws.size()) - _first);
	std::copy(m_draws.begin() + _first, m_draws.begin() + _first + count, _out);
	return static_cast<int>(count);
}

// ----------------------------------------------------------------- draw map

bool Agent::_startMap()
{
	const FramebufferTextureFormats & formats = gfxContext.getFramebufferTextureFormats();
	m_bytesPerPixel = std::max(1u, formats.colorFormatBytes);
	if (m_target == nullptr) {
		m_target = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
		m_target->format = G_IM_FMT_RGBA;
		m_target->size = 2;
		m_target->clampS = 1;
		m_target->clampT = 1;
		m_target->frameBufferTexture = CachedTexture::fbOneSample;
		m_target->maskS = 0;
		m_target->maskT = 0;
		m_target->mirrorS = 0;
		m_target->mirrorT = 0;
		m_target->width = MaxMapSize;
		m_target->height = MaxMapSize;
		m_target->textureBytes = MaxMapSize * MaxMapSize * m_bytesPerPixel;

		Context::InitTextureParams initParams;
		initParams.handle = m_target->name;
		initParams.textureUnitIndex = textureIndices::Tex[0];
		initParams.width = MaxMapSize;
		initParams.height = MaxMapSize;
		initParams.internalFormat = formats.colorInternalFormat;
		initParams.format = formats.colorFormat;
		initParams.dataType = formats.colorType;
		gfxContext.init2DTexture(initParams);

		Context::TexParameters setParams;
		setParams.handle = m_target->name;
		setParams.target = textureTarget::TEXTURE_2D;
		setParams.textureUnitIndex = textureIndices::Tex[0];
		setParams.minFilter = textureParameters::FILTER_NEAREST;
		setParams.magFilter = textureParameters::FILTER_NEAREST;
		gfxContext.setTextureParameters(setParams);

		m_targetFBO = gfxContext.createFramebuffer();
		Context::FrameBufferRenderTarget bufTarget;
		bufTarget.bufferHandle = m_targetFBO;
		bufTarget.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
		bufTarget.attachment = bufferAttachment::COLOR_ATTACHMENT0;
		bufTarget.textureTarget = textureTarget::TEXTURE_2D;
		bufTarget.textureHandle = m_target->name;
		gfxContext.addFrameBufferRenderTarget(bufTarget);
		frameBufferList().setCurrentDrawBuffer();

		m_readBuffer.reset(gfxContext.createPixelReadBuffer(MaxMapSize * MaxMapSize * m_bytesPerPixel));
	}
	if (!m_readBuffer) {
		_releaseTarget();
		return false;
	}
	m_map = true;
	m_mapState = VRAGENT_MAP_RECORDING;
	m_mapAddress = 0;
	m_pictureWidth = m_pictureHeight = m_mapWidth = m_mapHeight = 0;
	m_mapFrameId = 0;
	m_emptyFrames = 0;
	for (EyeMap & eye : m_eyes)
		eye = EyeMap();
	m_lastRecorded = m_pendingDraw = -1;
	m_walkStart = m_rightIndex = 0;
	m_rightWalk = false;
	return true;
}

void Agent::_finishMap(int _state)
{
	m_mapState = _state;
	m_pendingDraw = -1;
	for (EyeMap & eye : m_eyes) {
		eye.previous.clear();
		eye.previous.shrink_to_fit();
	}
	_releaseTarget();
}

void Agent::_releaseTarget()
{
	m_readBuffer.reset();
	if (m_targetFBO.isNotNull())
		gfxContext.deleteFramebuffer(m_targetFBO);
	m_targetFBO.reset();
	if (m_target != nullptr)
		textureCache().removeFrameBufferTexture(m_target);
	m_target = nullptr;
}

bool Agent::_sample(EyeMap & _map, s32 _draw)
{
	FrameBuffer * pBuffer = frameBufferList().getCurrent();
	if (pBuffer == nullptr || pBuffer->m_startAddress != m_mapAddress || pBuffer->m_pTexture == nullptr ||
		!m_readBuffer || m_target == nullptr || m_mapWidth == 0 || m_mapHeight == 0)
		return false;

	ObjectHandle source = pBuffer->m_FBO;
	const CachedTexture * pTexture = pBuffer->m_pTexture;
	if (pTexture->frameBufferTexture == CachedTexture::fbMultiSample) {
		pBuffer->resolveMultisampledTexture(true);
		if (pBuffer->m_pResolveTexture == nullptr)
			return false;
		source = pBuffer->m_resolveFBO;
		pTexture = pBuffer->m_pResolveTexture;
	}

	// The part of the buffer the presenter stretches over the eye image
	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = source;
	blitParams.drawBuffer = m_targetFBO;
	blitParams.srcX0 = 0;
	blitParams.srcY0 = 0;
	blitParams.srcX1 = std::min(static_cast<s32>(m_pictureWidth * pBuffer->m_scale), static_cast<s32>(pTexture->width));
	blitParams.srcY1 = std::min(static_cast<s32>(m_pictureHeight * pBuffer->m_scale), static_cast<s32>(pTexture->height));
	blitParams.dstX0 = 0;
	blitParams.dstY0 = 0;
	blitParams.dstX1 = static_cast<s32>(m_mapWidth);
	blitParams.dstY1 = static_cast<s32>(m_mapHeight);
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = textureParameters::FILTER_NEAREST;

	bool read = false;
	if (gfxContext.blitFramebuffers(blitParams)) {
		gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, m_targetFBO);
		PixelBufferBinder<PixelReadBuffer> binder(m_readBuffer.get());
		const FramebufferTextureFormats & formats = gfxContext.getFramebufferTextureFormats();
		m_readBuffer->readPixels(0, 0, m_mapWidth, m_mapHeight, formats.colorFormat, formats.colorType);
		const size_t cells = static_cast<size_t>(m_mapWidth) * m_mapHeight;
		const u32 bytes = static_cast<u32>(cells) * m_bytesPerPixel;
		const u8 * data = static_cast<const u8 *>(m_readBuffer->getDataRange(0, bytes));
		if (data != nullptr) {
			if (_draw < 0 || !_map.havePrevious || _map.previous.size() != bytes || _map.cells.size() != cells) {
				_map.previous.assign(data, data + bytes);
			} else {
				const u16 value = static_cast<u16>(_draw + 1);
				u16 * out = _map.cells.data();
				u8 * before = _map.previous.data();
				if (m_bytesPerPixel == 4) {
					// one 32-bit compare per cell (memcpy: the buffers have no alignment promise)
					for (size_t i = 0; i < cells; ++i) {
						u32 now, was;
						std::memcpy(&now, data + i * 4, 4);
						std::memcpy(&was, before + i * 4, 4);
						if (now != was) {
							out[i] = value;
							std::memcpy(before + i * 4, &now, 4);
						}
					}
				} else {
					const u32 size = m_bytesPerPixel;
					for (size_t i = 0; i < cells; ++i) {
						if (std::memcmp(before + i * size, data + i * size, size) != 0) {
							out[i] = value;
							std::memcpy(before + i * size, data + i * size, size);
						}
					}
				}
			}
			_map.havePrevious = true;
			read = true;
		}
		m_readBuffer->closeReadBuffer();
	}
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
	gDP.changed |= CHANGED_SCISSOR;   // the blit turned the scissor test on
	return read;
}

void Agent::walkStarted(Eye _eye)
{
	m_pendingDraw = -1;
	if (_eye == Eye::Left) {
		m_walkStart = m_index;
		m_rightWalk = false;
	} else if (_eye == Eye::Right) {
		m_rightIndex = m_walkStart;
		m_rightWalk = true;
	} else {
		m_rightWalk = false;
	}
}

void Agent::noteDraw(bool _leftEye, bool _drawn)
{
	const s32 recorded = m_lastRecorded;
	m_lastRecorded = -1;
	m_pendingDraw = -1;
	if (!m_map || m_mapState != VRAGENT_MAP_RECORDING || m_mapAddress == 0 ||
		gDP.colorImage.address != m_mapAddress)
		return;

	// The right walk draws what the left one recorded, in the same order
	s32 index = -1;
	if (_leftEye)
		index = recorded;
	else if (m_rightWalk && m_rightIndex < m_index)
		index = static_cast<s32>(m_rightIndex++);
	if (index < 0 || !_drawn || static_cast<size_t>(index) >= m_draws.size())
		return;

	const u32 eye = _leftEye ? 0 : 1;
	EyeMap & map = m_eyes[eye];
	if (!map.havePrevious) {
		// the picture before its first draw in this eye
		const auto start = std::chrono::steady_clock::now();
		_sample(map, -1);
		map.time += std::chrono::steady_clock::now() - start;
		++map.samples;
	}
	m_pendingDraw = index;
	m_pendingEye = eye;
}

void Agent::afterDraw()
{
	if (m_pendingDraw < 0)
		return;
	const s32 draw = m_pendingDraw;
	m_pendingDraw = -1;
	if (!m_map || m_mapState != VRAGENT_MAP_RECORDING || gDP.colorImage.address != m_mapAddress)
		return;
	EyeMap & map = m_eyes[m_pendingEye];
	const auto start = std::chrono::steady_clock::now();
	_sample(map, draw);
	map.time += std::chrono::steady_clock::now() - start;
	++map.samples;
}

void Agent::backgroundWarped(bool _leftEye, f32 _width, f32 _height, const graphics::VRBackgroundParameters & _params)
{
	if (!m_map || m_mapState != VRAGENT_MAP_RECORDING || m_mapAddress == 0 ||
		gDP.colorImage.address != m_mapAddress || m_mapWidth == 0 || m_mapHeight == 0)
		return;
	EyeMap & map = m_eyes[_leftEye ? 0 : 1];
	const size_t count = static_cast<size_t>(m_mapWidth) * m_mapHeight;
	if (!map.havePrevious || map.cells.size() != count)
		return;   // nothing of the background was mapped

	const auto start = std::chrono::steady_clock::now();
	if (_width > 0.0f && _height > 0.0f) {
		// The cells as the background drew them, in its picture; the warp's
		// pixel q is in N64 pixels of the picture, as the map's cells are
		const std::vector<u16> drawn = map.cells;
		const f32 * e[3] = { _params.eye[0], _params.eye[1], _params.eye[2] };
		const f32 * p = _params.project;
		const f32 * t = _params.tangents;
		const f32 * w = _params.window;
		const f32 * tile = _params.tile;
		const f32 toCellX = static_cast<f32>(m_mapWidth) / _width;
		const f32 toCellY = static_cast<f32>(m_mapHeight) / _height;
		// GLSL's mod
		auto wrap = [](f32 _x, f32 _period) { return _x - _period * std::floor(_x / _period); };
		for (u32 cy = 0; cy < m_mapHeight; ++cy) {
			const f32 y = (static_cast<f32>(cy) + 0.5f) / toCellY;
			for (u32 cx = 0; cx < m_mapWidth; ++cx) {
				const f32 x = (static_cast<f32>(cx) + 0.5f) / toCellX;
				const f32 d[3] = { e[0][0] * x + e[0][1] * y + e[0][2], e[1][0] * x + e[1][1] * y + e[1][2],
					e[2][0] * x + e[2][1] * y + e[2][2] };
				// Where the background shader takes this pixel from in the
				// picture (VRBackgroundFragment): one period of a tile all
				// around; else the window, and around it its nearest
				// direction (the edge drawn out, the rows continued); Black has
				// nothing there
				const f32 front = -d[2];
				f32 sx, sy;
				if (_params.mode == 4) {
					const f32 yaw = std::atan2(d[0], front);
					const f32 pitch = std::atan2(d[1], std::hypot(d[0], d[2]));
					sx = yaw * tile[2] + p[1];
					sy = pitch * tile[3] + p[3];
					f32 base = 0.5f * (w[0] + w[2]) - 0.5f * tile[0];
					sx = base + wrap(sx - base, tile[0]);
					if (tile[1] > 0.0f) {
						base = 0.5f * (w[1] + w[3]) - 0.5f * tile[1];
						sy = base + wrap(sy - base, tile[1]);
					} else {
						sy = std::min(std::max(sy, w[1] + 0.5f), w[3] - 0.5f);
					}
				} else if (front > 1e-6f && d[0] / front >= t[0] && d[0] / front <= t[1] && d[1] / front >= t[2] &&
					d[1] / front <= t[3]) {
					sx = d[0] / front * p[0] + p[1];
					sy = d[1] / front * p[2] + p[3];
				} else if (_params.mode == 0) {
					map.cells[static_cast<size_t>(cy) * m_mapWidth + cx] = 0;
					continue;
				} else {
					const f32 yaw = std::atan2(d[0], front);
					const f32 pitch = std::atan2(d[1], std::hypot(d[0], d[2]));
					const f32 yawc = std::min(std::max(yaw, std::atan(t[0])), std::atan(t[1]));
					const f32 ty = std::min(std::max(std::tan(pitch) / std::cos(yawc), t[2]), t[3]);
					sx = std::tan(yawc) * p[0] + p[1];
					sy = ty * p[2] + p[3];
				}
				sx *= toCellX;
				sy *= toCellY;
				const u32 ix = static_cast<u32>(std::min(std::max(sx, 0.0f), static_cast<f32>(m_mapWidth - 1)));
				const u32 iy = static_cast<u32>(std::min(std::max(sy, 0.0f), static_cast<f32>(m_mapHeight - 1)));
				map.cells[static_cast<size_t>(cy) * m_mapWidth + cx] = drawn[static_cast<size_t>(iy) * m_mapWidth + ix];
			}
		}
	}
	_sample(map, -1);
	map.time += std::chrono::steady_clock::now() - start;
	++map.samples;
}

void Agent::presented(u32 _address, u64 _frameId)
{
	if (!m_map || m_mapState != VRAGENT_MAP_RECORDING || m_mapAddress == 0 || _address != m_mapAddress ||
		m_draws.empty())
		return;
	m_mapFrameId = _frameId;
	m_immersiveFrames = 1;
	_finishMap(VRAGENT_MAP_DONE);
	m_state = State::Done;
}

int Agent::drawMap(int _eye, vragent_draw_map * _map, u16 * _cells, u32 _count) const
{
	if (_eye < 0 || _eye > 1 || _map == nullptr || _map->size < sizeof(vragent_draw_map))
		return VRAGENT_ERROR_INPUT;
	const EyeMap & eye = m_eyes[_eye];
	const uint32_t size = _map->size;
	std::memset(_map, 0, sizeof(vragent_draw_map));
	_map->size = size;
	_map->state = m_map || m_mapState != VRAGENT_MAP_NONE ? m_mapState : VRAGENT_MAP_NONE;
	_map->width = m_mapWidth;
	_map->height = m_mapHeight;
	_map->picture_width = m_pictureWidth;
	_map->picture_height = m_pictureHeight;
	_map->color_image = m_mapAddress;
	_map->frame_id = m_mapFrameId;
	_map->draws = m_map ? static_cast<u32>(m_draws.size()) : 0;
	std::set<u16> onTop;
	for (u16 cell : eye.cells) {
		if (cell != 0)
			onTop.insert(cell);
	}
	_map->mapped = static_cast<u32>(onTop.size());
	_map->samples = eye.samples;
	_map->milliseconds = static_cast<u32>(std::chrono::duration_cast<std::chrono::milliseconds>(eye.time).count());
	if (_cells == nullptr || _count == 0)
		return 0;
	const u32 count = std::min(_count, static_cast<u32>(eye.cells.size()));
	std::copy(eye.cells.begin(), eye.cells.begin() + count, _cells);
	return static_cast<int>(count);
}

void Agent::notice(const char * _text, u32 _milliseconds)
{
	Elements::get().notice(_text != nullptr ? std::string(_text) : std::string(), _milliseconds);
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
	return vr::Agent::get().capture(_frames, 0);
}

EXPORT int CALL VRAgent_CaptureEx(uint32_t _frames, uint32_t _flags)
{
	if (!vr::Elements::get().gameStarted())
		return VRAGENT_ERROR_STATE;
	if ((_flags & ~VRAGENT_CAPTURE_DRAW_MAP) != 0)
		return VRAGENT_ERROR_INPUT;
	return vr::Agent::get().capture(_frames, _flags);
}

EXPORT int CALL VRAgent_GetDrawMap(int _eye, vragent_draw_map * _map, uint16_t * _cells, uint32_t _count)
{
	return vr::Agent::get().drawMap(_eye, _map, _cells, _count);
}

EXPORT int CALL VRAgent_Notice(const char * _text, uint32_t _milliseconds)
{
	if (_text == nullptr)
		return VRAGENT_ERROR_INPUT;
	vr::Agent::get().notice(_text, _milliseconds);
	return 0;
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

EXPORT int CALL VRAgent_SetRuleEx(const vragent_signature * _signature, int _match, int _placement, int _depth)
{
	vr::Elements & elements = vr::Elements::get();
	if (!elements.gameStarted())
		return VRAGENT_ERROR_STATE;
	vr::Signature signature;
	if (_signature == nullptr || !vr::_toSignature(*_signature, signature) ||
		_match < VRAGENT_MATCH_TEXTURE_COMBINER || _match > VRAGENT_MATCH_COMBINER ||
		_placement == VRAGENT_PLACE_SCENE || _placement < VRAGENT_PLACE_AUTO || _placement > VRAGENT_PLACE_BACKDROP ||
		_depth < VRAGENT_DEPTH_ANY || _depth > VRAGENT_DEPTH_OFF)
		return VRAGENT_ERROR_INPUT;
	elements.agentSetRule(signature, static_cast<vr::Match>(_match), static_cast<vr::Placement>(_placement),
		static_cast<vr::DepthFilter>(_depth));
	return 0;
}

EXPORT int CALL VRAgent_SetRule(const vragent_signature * _signature, int _match, int _placement)
{
	return VRAgent_SetRuleEx(_signature, _match, _placement, VRAGENT_DEPTH_ANY);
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
