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
#include "VR/VRGraphics.h"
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
	// the pick's and thumbnails' targets likewise
	m_pickState = PickState::None;
	m_pickDraws.clear();
	m_pickSlots.clear();
	m_pickFound.clear();
	m_pickPending = -1;
	m_pickTexture = nullptr;
	m_pickFBO.reset();
	(void)m_pickRead.release();
	m_thumbTexture = nullptr;
	m_thumbFBO.reset();
	m_thumbSourceFBO.reset();
	(void)m_thumbRead.release();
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
	switch (m_pickState) {
	case PickState::Waiting:
		m_pickState = PickState::Recording;
		m_pickFrames = 0;
		break;
	case PickState::Recording:
		// One picture, ending when shown; without a draw into an immersive
		// picture, or a picture never shown, it gives up
		++m_pickFrames;
		if ((m_pickAddress == 0 && m_pickFrames >= 3) || m_pickFrames >= 10)
			_finishPick(PickState::NoPicture);
		break;
	default:
		break;
	}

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
		// More draws follow: a later resolve (the copy to RDRAM) must not reuse this one
		pBuffer->m_resolved = false;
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
	if (m_pickPending >= 0) {
		const s32 draw = m_pickPending;
		m_pickPending = -1;
		if (m_pickState == PickState::Recording && gDP.colorImage.address == m_pickAddress)
			_pickSample(draw, false);
	}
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

namespace {
// Where the background shader takes the colour of the picture's point (_x, _y) from
// (VRBackgroundFragment), all in N64 pixels of the picture: one period of a tile all around; else
// the window, and around it its nearest direction (the edge drawn out, the rows continued). False:
// nothing there (Black, around the window).
bool _warpSource(const graphics::VRBackgroundParameters & _params, f32 _x, f32 _y, f32 & _sx, f32 & _sy)
{
	const f32 * e[3] = { _params.eye[0], _params.eye[1], _params.eye[2] };
	const f32 * p = _params.project;
	const f32 * t = _params.tangents;
	const f32 * w = _params.window;
	const f32 * tile = _params.tile;
	// GLSL's mod
	auto wrap = [](f32 _value, f32 _period) { return _value - _period * std::floor(_value / _period); };
	const f32 d[3] = { e[0][0] * _x + e[0][1] * _y + e[0][2], e[1][0] * _x + e[1][1] * _y + e[1][2],
		e[2][0] * _x + e[2][1] * _y + e[2][2] };
	const f32 front = -d[2];
	if (_params.mode == 4) {
		const f32 yaw = std::atan2(d[0], front);
		const f32 pitch = std::atan2(d[1], std::hypot(d[0], d[2]));
		_sx = yaw * tile[2] + p[1];
		_sy = pitch * tile[3] + p[3];
		f32 base = 0.5f * (w[0] + w[2]) - 0.5f * tile[0];
		_sx = base + wrap(_sx - base, tile[0]);
		if (tile[1] > 0.0f) {
			base = 0.5f * (w[1] + w[3]) - 0.5f * tile[1];
			_sy = base + wrap(_sy - base, tile[1]);
		} else {
			_sy = std::min(std::max(_sy, w[1] + 0.5f), w[3] - 0.5f);
		}
	} else if (front > 1e-6f && d[0] / front >= t[0] && d[0] / front <= t[1] && d[1] / front >= t[2] &&
		d[1] / front <= t[3]) {
		_sx = d[0] / front * p[0] + p[1];
		_sy = d[1] / front * p[2] + p[3];
	} else if (_params.mode == 0) {
		return false;
	} else {
		const f32 yaw = std::atan2(d[0], front);
		const f32 pitch = std::atan2(d[1], std::hypot(d[0], d[2]));
		const f32 yawc = std::min(std::max(yaw, std::atan(t[0])), std::atan(t[1]));
		const f32 ty = std::min(std::max(std::tan(pitch) / std::cos(yawc), t[2]), t[3]);
		_sx = std::tan(yawc) * p[0] + p[1];
		_sy = ty * p[2] + p[3];
	}
	return true;
}
} // namespace

void Agent::backgroundWarped(bool _leftEye, f32 _width, f32 _height, const graphics::VRBackgroundParameters & _params)
{
	// A pick: the point's colour now comes from where the warp takes it; what the point showed
	// before was the picture as drawn, not as seen
	if (m_pickState == PickState::Recording && _leftEye == (m_pickEye == 0) && m_pickAddress != 0 &&
		gDP.colorImage.address == m_pickAddress && !m_pickSlots.empty() && _width > 0.0f && _height > 0.0f) {
		f32 sx = 0.0f, sy = 0.0f;
		s32 source = -1;
		if (_warpSource(_params, m_pickU * _width, m_pickV * _height, sx, sy)) {
			// the last draw there: the background's
			for (size_t i = m_pickDraws.size(); i-- > 0;) {
				const vragent_pick_draw & draw = m_pickDraws[i];
				if (draw.placement != VRAGENT_PLACE_HIDDEN && sx >= draw.bounds[0] && sx <= draw.bounds[2] &&
					sy >= draw.bounds[1] && sy <= draw.bounds[3]) {
					source = static_cast<s32>(i);
					break;
				}
			}
		}
		m_pickBase = m_pickSlots.size();
		_pickSample(source, true);
	}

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
		const f32 toCellX = static_cast<f32>(m_mapWidth) / _width;
		const f32 toCellY = static_cast<f32>(m_mapHeight) / _height;
		for (u32 cy = 0; cy < m_mapHeight; ++cy) {
			const f32 y = (static_cast<f32>(cy) + 0.5f) / toCellY;
			for (u32 cx = 0; cx < m_mapWidth; ++cx) {
				const f32 x = (static_cast<f32>(cx) + 0.5f) / toCellX;
				f32 sx, sy;
				if (!_warpSource(_params, x, y, sx, sy)) {
					map.cells[static_cast<size_t>(cy) * m_mapWidth + cx] = 0;
					continue;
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
	if (m_pickState == PickState::Recording && m_pickAddress != 0 && _address == m_pickAddress && !m_pickSlots.empty()) {
		_readPick();
		_finishPick(PickState::Done);
	}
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

// ----------------------------------------------------------------- point pick

int Agent::pick(int _eye, f32 _u, f32 _v)
{
	if (_eye < 0 || _eye > 1 || !(_u >= 0.0f && _u <= 1.0f) || !(_v >= 0.0f && _v <= 1.0f))
		return VRAGENT_ERROR_INPUT;
	m_pickState = PickState::Waiting;
	m_pickEye = _eye;
	m_pickU = std::min(_u, 0.9999f);
	m_pickV = std::min(_v, 0.9999f);
	m_pickAddress = m_pickWidth = m_pickHeight = 0;
	m_pickFrames = 0;
	m_pickDraws.clear();
	m_pickSlots.clear();
	m_pickFound.clear();
	m_pickBase = 0;
	m_pickPending = -1;
	m_pickTime = std::chrono::steady_clock::duration::zero();
	return static_cast<int>(++m_pickId);
}

void Agent::pickDraw(bool _leftEye, const Signature & _signature, Placement _automatic, Placement _placement,
	bool _depthCompare, const f32 _bounds[4])
{
	m_pickPending = -1;
	if (m_pickState != PickState::Recording || _leftEye != (m_pickEye == 0))
		return;
	if (m_pickAddress == 0) {
		// the first draw into an immersive picture: the pick's picture
		m_pickAddress = gDP.colorImage.address;
		m_pickWidth = std::max(1u, gDP.colorImage.width);
		m_pickHeight = VI.height > 0 ? VI.height : m_pickWidth * 3 / 4;
	} else if (gDP.colorImage.address != m_pickAddress) {
		return;
	}
	vragent_pick_draw draw{};
	draw.signature.kind = static_cast<int32_t>(_signature.kind);
	draw.signature.after_3d = _signature.after3D ? 1 : 0;
	draw.signature.texture = _signature.texture;
	draw.signature.combiner = _signature.combiner;
	draw.index = static_cast<uint32_t>(m_pickDraws.size());
	draw.automatic = static_cast<int32_t>(_automatic);
	draw.placement = static_cast<int32_t>(_placement);
	draw.depth_compare = _depthCompare ? 1 : 0;
	for (u32 i = 0; i < 4; ++i)
		draw.bounds[i] = _bounds[i];
	if (m_pickDraws.size() >= MaxDraws)
		return;
	m_pickDraws.push_back(draw);
	if (_placement == Placement::Hidden)
		return;
	if (m_pickSlots.empty())
		_pickSample(-1, false);   // the point before the picture's first draw
	m_pickPending = static_cast<s32>(draw.index);
}

bool Agent::_pickTarget()
{
	if (m_pickTexture != nullptr)
		return m_pickRead != nullptr;
	const FramebufferTextureFormats & formats = gfxContext.getFramebufferTextureFormats();
	m_pickBytesPerPixel = std::max(1u, formats.colorFormatBytes);
	m_pickTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	m_pickTexture->format = G_IM_FMT_RGBA;
	m_pickTexture->size = 2;
	m_pickTexture->clampS = 1;
	m_pickTexture->clampT = 1;
	m_pickTexture->frameBufferTexture = CachedTexture::fbOneSample;
	m_pickTexture->maskS = 0;
	m_pickTexture->maskT = 0;
	m_pickTexture->mirrorS = 0;
	m_pickTexture->mirrorT = 0;
	m_pickTexture->width = PickColumns;
	m_pickTexture->height = PickRows;
	m_pickTexture->textureBytes = PickColumns * PickRows * m_pickBytesPerPixel;

	// the frame buffers' format: a blit from a multisampled one must not convert
	Context::InitTextureParams initParams;
	initParams.handle = m_pickTexture->name;
	initParams.textureUnitIndex = textureIndices::Tex[0];
	initParams.width = PickColumns;
	initParams.height = PickRows;
	initParams.internalFormat = formats.colorInternalFormat;
	initParams.format = formats.colorFormat;
	initParams.dataType = formats.colorType;
	gfxContext.init2DTexture(initParams);

	Context::TexParameters setParams;
	setParams.handle = m_pickTexture->name;
	setParams.target = textureTarget::TEXTURE_2D;
	setParams.textureUnitIndex = textureIndices::Tex[0];
	setParams.minFilter = textureParameters::FILTER_NEAREST;
	setParams.magFilter = textureParameters::FILTER_NEAREST;
	gfxContext.setTextureParameters(setParams);

	m_pickFBO = gfxContext.createFramebuffer();
	Context::FrameBufferRenderTarget bufTarget;
	bufTarget.bufferHandle = m_pickFBO;
	bufTarget.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
	bufTarget.attachment = bufferAttachment::COLOR_ATTACHMENT0;
	bufTarget.textureTarget = textureTarget::TEXTURE_2D;
	bufTarget.textureHandle = m_pickTexture->name;
	gfxContext.addFrameBufferRenderTarget(bufTarget);
	frameBufferList().setCurrentDrawBuffer();

	m_pickRead.reset(gfxContext.createPixelReadBuffer(PickColumns * PickRows * m_pickBytesPerPixel));
	return m_pickRead != nullptr;
}

void Agent::_pickSample(s32 _draw, bool _warped)
{
	if (m_pickSlots.size() >= static_cast<size_t>(PickColumns) * PickRows || !_pickTarget())
		return;
	FrameBuffer * pBuffer = frameBufferList().getCurrent();
	if (pBuffer == nullptr || pBuffer->m_startAddress != m_pickAddress || pBuffer->m_pTexture == nullptr)
		return;
	const auto start = std::chrono::steady_clock::now();
	const CachedTexture * pTexture = pBuffer->m_pTexture;
	// The point of the part of the buffer the presenter stretches over the eye image
	const s32 x = std::min(static_cast<s32>(m_pickU * m_pickWidth * pBuffer->m_scale), static_cast<s32>(pTexture->width) - 1);
	const s32 y = std::min(static_cast<s32>(m_pickV * m_pickHeight * pBuffer->m_scale), static_cast<s32>(pTexture->height) - 1);
	const u32 slot = static_cast<u32>(m_pickSlots.size());
	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = pBuffer->m_FBO;   // one pixel: a multisampled buffer resolves it
	blitParams.drawBuffer = m_pickFBO;
	blitParams.srcX0 = std::max(0, x);
	blitParams.srcY0 = std::max(0, y);
	blitParams.srcX1 = blitParams.srcX0 + 1;
	blitParams.srcY1 = blitParams.srcY0 + 1;
	blitParams.dstX0 = static_cast<s32>(slot % PickColumns);
	blitParams.dstY0 = static_cast<s32>(slot / PickColumns);
	blitParams.dstX1 = blitParams.dstX0 + 1;
	blitParams.dstY1 = blitParams.dstY0 + 1;
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = textureParameters::FILTER_NEAREST;
	if (gfxContext.blitFramebuffers(blitParams))
		m_pickSlots.push_back(PickSlot{ _draw, _warped });
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
	gDP.changed |= CHANGED_SCISSOR;   // the blit turned the scissor test on
	m_pickTime += std::chrono::steady_clock::now() - start;
}

void Agent::_readPick()
{
	m_pickFound.clear();
	if (m_pickSlots.empty() || !_pickTarget())
		return;
	const auto start = std::chrono::steady_clock::now();
	const u32 slots = static_cast<u32>(m_pickSlots.size());
	const u32 rows = (slots + PickColumns - 1) / PickColumns;
	const u32 size = m_pickBytesPerPixel;
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, m_pickFBO);
	{
		PixelBufferBinder<PixelReadBuffer> binder(m_pickRead.get());
		const FramebufferTextureFormats & formats = gfxContext.getFramebufferTextureFormats();
		m_pickRead->readPixels(0, 0, PickColumns, rows, formats.colorFormat, formats.colorType);
		const u8 * data = static_cast<const u8 *>(m_pickRead->getDataRange(0, PickColumns * rows * size));
		if (data != nullptr) {
			// The draws that changed the point, from the first that counts; a background's
			// warp credits the draw it took the colour from
			for (size_t s = m_pickBase; s < slots; ++s) {
				const PickSlot & slot = m_pickSlots[s];
				if (slot.draw < 0 || static_cast<size_t>(slot.draw) >= m_pickDraws.size())
					continue;
				const bool changed = s > 0 && std::memcmp(data + s * size, data + (s - 1) * size, size) != 0;
				if (!(slot.warped && s == m_pickBase) && !changed)
					continue;
				vragent_pick_draw found = m_pickDraws[static_cast<size_t>(slot.draw)];
				found.warped = slot.warped ? 1 : 0;
				m_pickFound.push_back(found);
			}
			std::reverse(m_pickFound.begin(), m_pickFound.end());
		}
		m_pickRead->closeReadBuffer();
	}
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
	m_pickTime += std::chrono::steady_clock::now() - start;
}

void Agent::_finishPick(PickState _state)
{
	m_pickState = _state;
	m_pickPending = -1;
	m_pickSlots.shrink_to_fit();
}

int Agent::pickResult(vragent_pick & _pick, vragent_pick_draw * _draws, u32 _max) const
{
	switch (m_pickState) {
	case PickState::Waiting:
	case PickState::Recording: _pick.state = VRAGENT_PICK_WAITING; break;
	case PickState::Done: _pick.state = VRAGENT_PICK_DONE; break;
	case PickState::NoPicture: _pick.state = VRAGENT_PICK_NO_PICTURE; break;
	default: _pick.state = VRAGENT_PICK_NONE; break;
	}
	_pick.id = m_pickId;
	_pick.eye = m_pickEye;
	_pick.u = m_pickU;
	_pick.v = m_pickV;
	_pick.x = m_pickU * static_cast<f32>(m_pickWidth);
	_pick.y = m_pickV * static_cast<f32>(m_pickHeight);
	_pick.draws = static_cast<uint32_t>(m_pickDraws.size());
	_pick.found = m_pickState == PickState::Done ? static_cast<uint32_t>(m_pickFound.size()) : 0;
	_pick.microseconds = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(m_pickTime).count());
	if (_draws == nullptr || m_pickState != PickState::Done)
		return 0;
	const u32 count = std::min(_max, static_cast<u32>(m_pickFound.size()));
	std::copy(m_pickFound.begin(), m_pickFound.begin() + count, _draws);
	return static_cast<int>(count);
}

// ----------------------------------------------------------------- thumbnails

bool Agent::_thumbTarget()
{
	if (m_thumbTexture != nullptr)
		return m_thumbRead != nullptr;
	m_thumbTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	m_thumbTexture->format = G_IM_FMT_RGBA;
	m_thumbTexture->size = 3;
	m_thumbTexture->clampS = 1;
	m_thumbTexture->clampT = 1;
	m_thumbTexture->frameBufferTexture = CachedTexture::fbOneSample;
	m_thumbTexture->maskS = 0;
	m_thumbTexture->maskT = 0;
	m_thumbTexture->mirrorS = 0;
	m_thumbTexture->mirrorT = 0;
	m_thumbTexture->width = MaxThumbSize;
	m_thumbTexture->height = MaxThumbSize;
	m_thumbTexture->textureBytes = MaxThumbSize * MaxThumbSize * 4;

	// RGBA bytes whatever the frame buffers' format
	Context::InitTextureParams initParams;
	initParams.handle = m_thumbTexture->name;
	initParams.textureUnitIndex = textureIndices::Tex[0];
	initParams.width = MaxThumbSize;
	initParams.height = MaxThumbSize;
	initParams.internalFormat = internalcolorFormat::RGBA8;
	initParams.format = colorFormat::RGBA;
	initParams.dataType = datatype::UNSIGNED_BYTE;
	gfxContext.init2DTexture(initParams);

	Context::TexParameters setParams;
	setParams.handle = m_thumbTexture->name;
	setParams.target = textureTarget::TEXTURE_2D;
	setParams.textureUnitIndex = textureIndices::Tex[0];
	setParams.minFilter = textureParameters::FILTER_NEAREST;
	setParams.magFilter = textureParameters::FILTER_NEAREST;
	gfxContext.setTextureParameters(setParams);

	m_thumbFBO = gfxContext.createFramebuffer();
	Context::FrameBufferRenderTarget bufTarget;
	bufTarget.bufferHandle = m_thumbFBO;
	bufTarget.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
	bufTarget.attachment = bufferAttachment::COLOR_ATTACHMENT0;
	bufTarget.textureTarget = textureTarget::TEXTURE_2D;
	bufTarget.textureHandle = m_thumbTexture->name;
	gfxContext.addFrameBufferRenderTarget(bufTarget);
	m_thumbSourceFBO = gfxContext.createFramebuffer();
	frameBufferList().setCurrentDrawBuffer();

	m_thumbRead.reset(gfxContext.createPixelReadBuffer(MaxThumbSize * MaxThumbSize * 4));
	return m_thumbRead != nullptr;
}

int Agent::texture(u64 _key, u32 _maxSize, vragent_texture & _info, u8 * _rgba, u32 _bytes)
{
	const CachedTexture * pTexture = textureCache().findTexture(_key);
	// a mipmapped texture's levels are packed: no picture to scale
	if (pTexture == nullptr || pTexture->frameBufferTexture != CachedTexture::fbNone || pTexture->max_level > 0 ||
		pTexture->width == 0 || pTexture->height == 0)
		return VRAGENT_ERROR_STATE;
	const u32 width = pTexture->width, height = pTexture->height;
	// the texture as uploaded: a high resolution one is larger
	const u32 sourceWidth = pTexture->bHDTexture ? std::max(1u, static_cast<u32>(width * pTexture->hdRatioS + 0.5f)) : width;
	const u32 sourceHeight = pTexture->bHDTexture ? std::max(1u, static_cast<u32>(height * pTexture->hdRatioT + 0.5f)) : height;
	const u32 maxSize = std::max(1u, std::min(_maxSize, MaxThumbSize));
	const f32 scale = std::min(1.0f, static_cast<f32>(maxSize) / static_cast<f32>(std::max(width, height)));
	_info.width = std::max(1u, static_cast<u32>(width * scale + 0.5f));
	_info.height = std::max(1u, static_cast<u32>(height * scale + 0.5f));
	_info.texture_width = width;
	_info.texture_height = height;
	if (_rgba == nullptr || _bytes < _info.width * _info.height * 4)
		return VRAGENT_ERROR_INPUT;
	if (!_thumbTarget())
		return VRAGENT_ERROR_STATE;

	Context::FrameBufferRenderTarget source;
	source.bufferHandle = m_thumbSourceFBO;
	source.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
	source.attachment = bufferAttachment::COLOR_ATTACHMENT0;
	source.textureTarget = textureTarget::TEXTURE_2D;
	source.textureHandle = pTexture->name;
	gfxContext.addFrameBufferRenderTarget(source);

	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = m_thumbSourceFBO;
	blitParams.drawBuffer = m_thumbFBO;
	blitParams.srcX0 = 0;
	blitParams.srcY0 = 0;
	blitParams.srcX1 = static_cast<s32>(sourceWidth);
	blitParams.srcY1 = static_cast<s32>(sourceHeight);
	blitParams.dstX0 = 0;
	blitParams.dstY0 = 0;
	blitParams.dstX1 = static_cast<s32>(_info.width);
	blitParams.dstY1 = static_cast<s32>(_info.height);
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = scale < 1.0f || pTexture->bHDTexture ? textureParameters::FILTER_LINEAR : textureParameters::FILTER_NEAREST;
	int result = VRAGENT_ERROR_STATE;
	if (gfxContext.blitFramebuffers(blitParams)) {
		gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, m_thumbFBO);
		PixelBufferBinder<PixelReadBuffer> binder(m_thumbRead.get());
		m_thumbRead->readPixels(0, 0, _info.width, _info.height, colorFormat::RGBA, datatype::UNSIGNED_BYTE);
		const u32 bytes = _info.width * _info.height * 4;
		// rows as uploaded: the texture's first row first
		const u8 * data = static_cast<const u8 *>(m_thumbRead->getDataRange(0, bytes));
		if (data != nullptr) {
			std::memcpy(_rgba, data, bytes);
			result = 0;
		}
		m_thumbRead->closeReadBuffer();
	}
	// the cached texture is not left attached
	source.textureHandle = ObjectHandle::null;
	gfxContext.addFrameBufferRenderTarget(source);
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
	gDP.changed |= CHANGED_SCISSOR;
	return result;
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

// Version 4: the frontend's picker

EXPORT int CALL VRAgent_GetElements(vragent_element * _elements, uint32_t _max)
{
	std::vector<vragent_element> elements;
	vr::Elements::get().agentElements(elements);
	if (_elements != nullptr)
		std::copy(elements.begin(), elements.begin() + std::min(static_cast<size_t>(_max), elements.size()), _elements);
	return static_cast<int>(elements.size());
}

EXPORT int CALL VRAgent_GetPicker(vragent_picker * _picker)
{
	if (_picker == nullptr || _picker->size < sizeof(vragent_picker))
		return VRAGENT_ERROR_INPUT;
	const uint32_t size = _picker->size;
	std::memset(_picker, 0, sizeof(vragent_picker));
	_picker->size = size;
	vr::Elements::get().agentPicker(*_picker);
	return 0;
}

EXPORT int CALL VRAgent_SetPicker(const vragent_picker * _picker, uint32_t _fields)
{
	if (_picker == nullptr || _picker->size < sizeof(vragent_picker))
		return VRAGENT_ERROR_INPUT;
	vr::Signature selected;
	if ((_fields & VRAGENT_SET_SELECTION) != 0 && (_picker->flags & VRAGENT_PICKER_SELECTION) != 0 &&
		!vr::_toSignature(_picker->selected, selected))
		return VRAGENT_ERROR_INPUT;
	if ((_fields & VRAGENT_SET_MATCH) != 0 &&
		(_picker->match < VRAGENT_MATCH_TEXTURE_COMBINER || _picker->match > VRAGENT_MATCH_COMBINER))
		return VRAGENT_ERROR_INPUT;
	if ((_fields & VRAGENT_SET_HIGHLIGHT) != 0 &&
		(_picker->highlight < VRAGENT_HIGHLIGHT_BLINK || _picker->highlight > VRAGENT_HIGHLIGHT_NONE))
		return VRAGENT_ERROR_INPUT;
	vr::Elements::get().agentSetPicker(*_picker, _fields, selected);
	return 0;
}

EXPORT int CALL VRAgent_SetUserRule(const vragent_signature * _signature, int _match, int _placement, int _depth)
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
	return elements.userSetRule(signature, static_cast<vr::Match>(_match), static_cast<vr::Placement>(_placement),
		static_cast<vr::DepthFilter>(_depth));
}

EXPORT int CALL VRAgent_GetGameSettings(vragent_game_settings * _settings)
{
	if (_settings == nullptr || _settings->size < sizeof(vragent_game_settings))
		return VRAGENT_ERROR_INPUT;
	vr::Elements & elements = vr::Elements::get();
	if (!elements.gameStarted())
		return VRAGENT_ERROR_STATE;
	const uint32_t size = _settings->size;
	std::memset(_settings, 0, sizeof(vragent_game_settings));
	_settings->size = size;
	elements.gameSettings(*_settings);
	return 0;
}

EXPORT int CALL VRAgent_SetGameSettings(const vragent_game_settings * _settings)
{
	if (_settings == nullptr || _settings->size < sizeof(vragent_game_settings) ||
		_settings->background_mode < VRAGENT_BACKGROUND_BLACK || _settings->background_mode > VRAGENT_BACKGROUND_TILE ||
		!(_settings->background_scale >= 1.0f && _settings->background_scale <= 8.0f) ||
		!(_settings->units_per_meter >= 0.0f && _settings->units_per_meter <= 100000.0f))
		return VRAGENT_ERROR_INPUT;
	vr::Elements & elements = vr::Elements::get();
	if (!elements.gameStarted())
		return VRAGENT_ERROR_STATE;
	elements.setGameSettings(*_settings);
	return 0;
}

EXPORT int CALL VRAgent_GetTexture(uint64_t _texture, uint32_t _maxSize, vragent_texture * _info, uint8_t * _rgba,
	uint32_t _bytes)
{
	if (_info == nullptr || _info->size < sizeof(vragent_texture))
		return VRAGENT_ERROR_INPUT;
	if (!vr::Elements::get().gameStarted())
		return VRAGENT_ERROR_STATE;
	const uint32_t size = _info->size;
	std::memset(_info, 0, sizeof(vragent_texture));
	_info->size = size;
	return vr::Agent::get().texture(_texture, _maxSize, *_info, _rgba, _bytes);
}

EXPORT int CALL VRAgent_Pick(int _eye, float _u, float _v)
{
	if (!vr::Elements::get().gameStarted())
		return VRAGENT_ERROR_STATE;
	return vr::Agent::get().pick(_eye, _u, _v);
}

EXPORT int CALL VRAgent_GetPick(vragent_pick * _pick, vragent_pick_draw * _draws, uint32_t _max)
{
	if (_pick == nullptr || _pick->size < sizeof(vragent_pick))
		return VRAGENT_ERROR_INPUT;
	const uint32_t size = _pick->size;
	std::memset(_pick, 0, sizeof(vragent_pick));
	_pick->size = size;
	return vr::Agent::get().pickResult(*_pick, _draws, _max);
}

EXPORT int CALL VRAgent_GetGraphics(vragent_graphics_info * _info, vragent_graphics_setting * _settings,
	uint32_t _max)
{
	if (_info == nullptr || _info->size < sizeof(vragent_graphics_info) || (_settings == nullptr && _max != 0))
		return VRAGENT_ERROR_INPUT;
	const uint32_t size = _info->size;
	std::memset(_info, 0, sizeof(vragent_graphics_info));
	_info->size = size;
	return vr::Graphics::get().list(*_info, _settings, _max);
}

EXPORT int CALL VRAgent_SetGraphics(const char * _key, float _value, int _target)
{
	if (_key == nullptr)
		return VRAGENT_ERROR_INPUT;
	return vr::Graphics::get().set(_key, _value, _target);
}

} // extern "C"
