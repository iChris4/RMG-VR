#include "VRPresenter.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

#include "Combiner.h"
#include "Config.h"
#include "DisplayWindow.h"
#include "FrameBuffer.h"
#include "Log.h"
#include "PostProcessor.h"
#include "RSP.h"
#include "TextDrawer.h"
#include "Textures.h"
#include "VI.h"
#include "Graphics/Context.h"
#include "Graphics/Parameters.h"
#include "VR/StereoFrames.h"
#include "VR/VRAgent.h"
#include "VR/VRBackground.h"
#include "VR/VRElements.h"
#include "VR/VRGraphics.h"

using namespace graphics;

namespace vr {

CoreApi & coreApi()
{
	static CoreApi api;
	return api;
}

Presenter & Presenter::get()
{
	static Presenter presenter;
	return presenter;
}

// ------------------------------------------------------------- lifecycle

void Presenter::applyConfigOverrides()
{
	const CoreApi & api = coreApi();
	m_enabled = api.isComplete() && api.IsEnabled() != 0;
	if (!m_enabled)
		return;

	// The OpenXR session is bound to the context on the emulation thread.
	config.video.threadedVideo = 0;
	// The headset paces frames; a desktop vsync would throttle it.
	config.video.verticalSync = 0;
	// The eye images are made from the emulated frame buffers.
	config.frameBufferEmulation.enable = 1;
	config.frameBufferEmulation.enableOverscan = 0;
	// The desktop window is only a mirror: render at a resolution fit for the
	// headset instead of following the window size.
	if (config.frameBufferEmulation.nativeResFactor == 0)
		config.frameBufferEmulation.nativeResFactor = 4;

	LOG(LOG_MINIMAL, "VR: enabled; threaded video and vsync off, %ux native resolution, MSAA %ux",
		config.frameBufferEmulation.nativeResFactor, config.video.multisampling);
}

void Presenter::start()
{
	m_session = false;
	m_presented = 0;
	m_presentedImmersive = 0;
	if (!m_enabled)
		return;

	_readSettings(false);

	m_info = m64p_vr_swapchain_info{};
	m_info.size = sizeof(m_info);
	const m64p_error result = coreApi().Init(M64VR_GFX_OPENGL, nullptr, &m_info);
	if (result != M64ERR_SUCCESS) {
		LOG(LOG_WARNING, "VR: no headset session (error %d); rendering to the desktop only", static_cast<int>(result));
		return;
	}

	m_session = true;
	Elements::get().startGame(RSP.romname);
	Graphics::get().gameStarted();
	m_haveFrame = false;
	m_needLock = true;
	m_presentsSinceLock = 0;
	m_lastPresented = 0;
	m_mode = StereoMode::Off;
	const int flatMode = Elements::get().flatMode(m_settings.flatMode);
	m_immersive = flatMode != 1;
	m_framesWithPerspective = 0;
	m_framesWithoutPerspective = 0;
	m_records.clear();
	m_clearedThisFrame.clear();
	m_clearSelections.clear();
	m_selectionEye = Eye::Mono;
	m_selections = 0;
	const char * traceFrom = std::getenv("M64P_VR_TRACE");
	m_traceFrom = traceFrom != nullptr ? static_cast<u32>(std::strtoul(traceFrom, nullptr, 10)) : 0;
	_updateTrace();
	LOG(LOG_MINIMAL, "VR: session started, eye images %ux%u; %s; screen %s, depth %.2f, convergence %s",
		m_info.width, m_info.height,
		flatMode == 1 ? "always on the screen" : (flatMode == 2 ? "always immersive" : "immersive in 3D scenes"),
		m_settings.screenStereo ? "3D" : "flat", m_settings.screenDepth,
		m_settings.screenConvergence > 0.0f ? "fixed" : "automatic");
}

void Presenter::resetRenderer()
{
	if (m_session && StereoFrames::get().hasCopies())
		LOG(LOG_MINIMAL, "VR: renderer reset (window resized or settings applied), eye copies dropped");
	StereoFrames::get().destroy();
	Background::get().destroy();
}

void Presenter::stop()
{
	if (!m_session)
		return;

	Stereo::get().beginDisplayList(StereoMode::Off, 0.0f, 0.0f, nullptr, false);
	StereoFrames::get().destroy();
	Background::get().destroy();
	_deleteFramebuffers();
	coreApi().Shutdown();
	m_session = false;
	m_records.clear();
	LOG(LOG_MINIMAL, "VR: session stopped after %u pictures (%u immersive; %u game frames drawn before the last was shown)",
		m_presented, m_presentedImmersive, Stereo::get().takeFramesAhead());
}

// The [VR] keys of the plugin. They are read again while the game runs, so
// the frontend's changes apply at once.
void Presenter::_readSettings(bool _logChange)
{
	Settings settings;
	if (coreApi().ReadSettings != nullptr)
		coreApi().ReadSettings(settings);
	settings.screenDepth = std::max(0.0f, std::min(settings.screenDepth, 0.95f));
	const bool changed = settings.screenStereo != m_settings.screenStereo
		|| settings.screenDepth != m_settings.screenDepth
		|| settings.screenConvergence != m_settings.screenConvergence
		|| settings.flatMode != m_settings.flatMode;
	m_settings = settings;
	m_nextSettingsRead = std::chrono::steady_clock::now() + std::chrono::seconds(1);
	if (_logChange && changed)
		LOG(LOG_MINIMAL, "VR: settings changed: screen %s, depth %.2f, convergence %s, flat mode %d",
			m_settings.screenStereo ? "3D" : "flat", m_settings.screenDepth,
			m_settings.screenConvergence > 0.0f ? "fixed" : "automatic", m_settings.flatMode);
}

// The trace covers the two pictures before the requested one and that one.
void Presenter::_updateTrace()
{
	m_trace = m_traceFrom != 0 && m_presented + 3 >= m_traceFrom && m_presented < m_traceFrom;
}

void Presenter::trace(const char * _format, ...)
{
	if (!m_trace)
		return;
	char text[512];
	va_list args;
	va_start(args, _format);
	std::vsnprintf(text, sizeof(text), _format, args);
	va_end(args);
	LOG(LOG_MINIMAL, "VR trace %u: %s", m_presented + 1, text);
}

bool Presenter::isPresenting() const
{
	if (!m_session)
		return false;
	const m64p_vr_state state = coreApi().GetState();
	return state == M64VR_STATE_RUNNING || state == M64VR_STATE_VISIBLE || state == M64VR_STATE_FOCUSED;
}

// ----------------------------------------------------------- game frames

// An eye relative to the game camera: rig pose (relative to home) plus the
// camera offset, rotation as a matrix (eye to rig, column vectors).
static
void _setupEye(const m64p_vr_view & _rig, const float _offset[3], EyeView & _eye)
{
	f32 x = _rig.pose.qx, y = _rig.pose.qy, z = _rig.pose.qz, w = _rig.pose.qw;
	const f32 n = std::sqrt(x * x + y * y + z * z + w * w);
	if (n > 1e-6f) {
		x /= n; y /= n; z /= n; w /= n;
	} else {
		x = y = z = 0.0f; w = 1.0f;
	}
	f32 (&r)[3][3] = _eye.rotation;
	r[0][0] = 1.0f - 2.0f * (y * y + z * z); r[0][1] = 2.0f * (x * y - z * w);        r[0][2] = 2.0f * (x * z + y * w);
	r[1][0] = 2.0f * (x * y + z * w);        r[1][1] = 1.0f - 2.0f * (x * x + z * z); r[1][2] = 2.0f * (y * z - x * w);
	r[2][0] = 2.0f * (x * z - y * w);        r[2][1] = 2.0f * (y * z + x * w);        r[2][2] = 1.0f - 2.0f * (x * x + y * y);

	_eye.position[0] = _rig.pose.px + _offset[0];
	_eye.position[1] = _rig.pose.py + _offset[1];
	_eye.position[2] = _rig.pose.pz + _offset[2];
	_eye.roomPosition[0] = _rig.pose.px;
	_eye.roomPosition[1] = _rig.pose.py;
	_eye.roomPosition[2] = _rig.pose.pz;
	_eye.tanLeft = std::tan(_rig.fov.left);
	_eye.tanRight = std::tan(_rig.fov.right);
	_eye.tanUp = std::tan(_rig.fov.up);
	_eye.tanDown = std::tan(_rig.fov.down);
}

void Presenter::_lockFrame()
{
	// Immersive while the game draws 3D: the frame that just ended decides.
	// Whatever the game camera's lens: a zoomed camera (Mario Tennis) stays
	// where the game put it, far behind, rather than switching to the screen.
	const FrameStats stats = Stereo::get().takeFrameStats();
	Elements::get().endFrame();
	const bool immersiveFrame = stats.perspective;
	trace("frame: %s, game camera %.1f deg", stats.perspective ? "3D" : "no 3D", stats.cameraFovY);
	if (std::chrono::steady_clock::now() >= m_nextSettingsRead)
		_readSettings(true);
	// the game's settings may change while it runs
	const int flatMode = Elements::get().flatMode(m_settings.flatMode);
	if (flatMode == 1) {
		m_immersive = false;
	} else if (flatMode == 2) {
		m_immersive = true;
	} else if (m_haveFrame) {
		if (immersiveFrame) {
			m_framesWithoutPerspective = 0;
			if (!m_immersive && ++m_framesWithPerspective >= 20) {
				m_immersive = true;
				LOG(LOG_MINIMAL, "VR: 3D scene, game camera %.0f deg: immersive", stats.cameraFovY);
			}
		} else {
			m_framesWithPerspective = 0;
			if (m_immersive && ++m_framesWithoutPerspective >= 3) {
				m_immersive = false;
				LOG(LOG_MINIMAL, "VR: no 3D, back to the screen");
			}
		}
	}

	m64p_vr_frame frame{};
	frame.size = sizeof(frame);
	if (coreApi().GetFrame(&frame) == M64ERR_SUCCESS) {
		m_frame = frame;
		m_haveFrame = true;
		f32 cameraOffset[3];
		Elements::get().cameraOffset(frame.camera_offset, cameraOffset);
		for (u32 eye = 0; eye < 2; ++eye)
			_setupEye(frame.rig[eye], cameraOffset, m_setup.eyes[eye]);
		m_setup.unitsPerMeter = Elements::get().unitsPerMeter(frame.units_per_meter > 0.0f ? frame.units_per_meter : 100.0f);
		trace("eyes at %.3f,%.3f,%.3f and %.3f,%.3f,%.3f m (camera offset %.2f,%.2f,%.2f m), %.1f units/m",
			m_setup.eyes[0].position[0], m_setup.eyes[0].position[1], m_setup.eyes[0].position[2],
			m_setup.eyes[1].position[0], m_setup.eyes[1].position[1], m_setup.eyes[1].position[2],
			cameraOffset[0], cameraOffset[1], cameraOffset[2], m_setup.unitsPerMeter);
		// The virtual screen of the overlays is the cinema screen
		m_setup.screenDistance = frame.screen_distance > 0.0f ? frame.screen_distance : 2.0f;
		m_setup.screenHeight = frame.screen_height > 0.0f ? frame.screen_height : 1.5f;
		m_setup.screenAspect = m_aspect;
		if ((frame.flags & M64VR_FRAME_POSITION_VALID) != 0) {
			const f32 dx = frame.rig[1].pose.px - frame.rig[0].pose.px;
			const f32 dy = frame.rig[1].pose.py - frame.rig[0].pose.py;
			const f32 dz = frame.rig[1].pose.pz - frame.rig[0].pose.pz;
			const f32 ipd = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (ipd > 0.045f && ipd < 0.085f)
				m_ipd = ipd;
		}
	}
	m_needLock = false;
	m_presentsSinceLock = 0;
	m_clearedThisFrame.clear();
}

void Presenter::beginDisplayList()
{
	m_clearSelections.clear();
	m_selectionEye = Eye::Mono;
	m_selections = 0;
	if (!isPresenting()) {
		m_mode = StereoMode::Off;
		Stereo::get().beginDisplayList(StereoMode::Off, 0.0f, 0.0f, nullptr, false);
		return;
	}

	if (m_needLock || !m_haveFrame)
		_lockFrame();

	const u32 tracked = M64VR_FRAME_ORIENTATION_VALID | M64VR_FRAME_HOME_VALID;
	StereoMode mode = StereoMode::Off;
	f32 separation = 0.0f;
	if (m_immersive && m_haveFrame && (m_frame.flags & tracked) == tracked) {
		mode = StereoMode::Immersive;
	} else if (m_settings.screenStereo && m_settings.screenDepth > 0.0f) {
		mode = StereoMode::Screen;
		// Per eye, in normalized device units: the two eyes' images of a point
		// at infinity lie screenDepth * IPD apart on a screen that is
		// screenHeight * aspect metres wide, so infinity appears at
		// distance / (1 - screenDepth) and the eyes never diverge.
		const f32 screenHeight = m_haveFrame ? m_frame.screen_height : 1.5f;
		const f32 screenWidth = std::max(0.1f, screenHeight * m_aspect);
		separation = m_settings.screenDepth * m_ipd / screenWidth;
	}
	m_mode = mode;
	Stereo::get().beginDisplayList(mode, separation, m_settings.screenConvergence,
		mode == StereoMode::Immersive ? &m_setup : nullptr, true);
	trace("display list, %s", mode == StereoMode::Immersive ? "immersive" : (mode == StereoMode::Screen ? "screen 3D" : "flat"));
}

bool Presenter::noteColorImage(u32 _address, u32 _width, bool _mainPicture)
{
	if (m_trace) {
		u32 perspective, flat, untouched;
		Stereo::get().takeVertexCounts(perspective, flat, untouched);
		trace("  (before: %u perspective, %u flat, %u untouched vertices)", perspective, flat, untouched);
		trace("  color image %08x width %u%s, eye %d", _address, _width, _mainPicture ? " main" : "",
			static_cast<int>(Stereo::get().eye()));
	}
	if (!m_session || !_mainPicture)
		return false;

	const Stereo & stereo = Stereo::get();
	const bool immersive = stereo.isImmersiveWalk();
	BufferRecord & record = m_records[_address];
	record.immersive = immersive;
	record.stereo = stereo.isShifting();
	record.frameId = m_frame.frame_id;
	record.cpuPicture = false;
	if (immersive) {
		record.views[0] = m_frame.view[0];
		record.views[1] = m_frame.view[1];
		record.width = _width;
		record.height = VI.height > 0 ? VI.height : _width * 3 / 4;
	}
	if (!immersive)
		return false;

	// Both walks replay the same list, so they select pictures in the same order
	if (stereo.eye() != m_selectionEye) {
		m_selectionEye = stereo.eye();
		m_selections = 0;
	}
	const u32 selection = m_selections++;

	// Cleared once per game frame; the right eye walk starts from the same
	// cleared picture the left one did.
	if (stereo.eye() == Eye::Right) {
		const bool clear = m_clearSelections.count(selection) != 0;
		if (clear) {
			trace("  -> right eye, cleared");
			Stereo::get().beginPicture();
		}
		return clear;
	}
	if (m_clearedThisFrame.insert(_address).second) {
		m_clearSelections.insert(selection);
		trace("  -> left eye, cleared");
		Stereo::get().beginPicture();
		return true;
	}
	return false;
}

void Presenter::noteCpuPicture(u32 _address)
{
	if (!m_session)
		return;
	const auto record = m_records.find(_address);
	if (record == m_records.end())
		return;
	if (!record->second.cpuPicture)
		trace("  cpu picture %08x (%s)", _address, record->second.immersive ? "immersive" : "screen");
	record->second.cpuPicture = true;
}

// ---------------------------------------------------------------- images

ObjectHandle Presenter::_eyeFramebuffer(u32 _eye, u32 _texture)
{
	for (const EyeTarget & target : m_targets[_eye]) {
		if (target.texture == _texture && target.fbo.isNotNull())
			return target.fbo;
	}

	for (EyeTarget & target : m_targets[_eye]) {
		if (target.texture != 0)
			continue;
		target.texture = _texture;
		target.fbo = gfxContext.createFramebuffer();

		Context::FrameBufferRenderTarget params;
		params.bufferHandle = target.fbo;
		params.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
		params.attachment = bufferAttachment::COLOR_ATTACHMENT0;
		params.textureTarget = textureTarget::TEXTURE_2D;
		params.textureHandle = ObjectHandle(_texture);
		gfxContext.addFrameBufferRenderTarget(params);
		return target.fbo;
	}

	return ObjectHandle::null;
}

void Presenter::_deleteFramebuffers()
{
	for (auto & eye : m_targets) {
		for (EyeTarget & target : eye) {
			if (target.fbo.isNotNull())
				gfxContext.deleteFramebuffer(target.fbo);
			target = EyeTarget();
		}
	}
}

// The texture to show for a buffer: post-processed (gamma, FXAA...) like the
// window's, and resolved if multisampled. Post-processors share one result
// buffer, so it must be drawn before the next buffer is processed.
static
CachedTexture * _processedTexture(FrameBuffer * _pBuffer)
{
	PostProcessor & postProcessor = PostProcessor::get();
	FrameBuffer * pFiltered = _pBuffer;
	for (const auto & f : postProcessor.getPostprocessingList())
		pFiltered = f(postProcessor, pFiltered);
	if (pFiltered->m_pTexture->frameBufferTexture == CachedTexture::fbMultiSample) {
		pFiltered->resolveMultisampledTexture(true);
		return pFiltered->m_pResolveTexture;
	}
	return pFiltered->m_pTexture;
}

// Acquires an eye image, binds it and clears it to black.
bool Presenter::_acquireEye(u32 _eye, ObjectHandle & _fbo)
{
	uint64_t image = 0;
	if (coreApi().AcquireImage(static_cast<int>(_eye), &image) != M64ERR_SUCCESS)
		return false;
	_fbo = _eyeFramebuffer(_eye, static_cast<u32>(image));
	if (_fbo.isNotNull()) {
		gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, _fbo);
		gfxContext.enable(enable::SCISSOR_TEST, false);
		gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 1.0f);
	}
	return true;
}

static
void _copyToEye(GraphicsDrawer::CopyRectParams & _params, CachedTexture * _pTexture, u32 _width, u32 _height)
{
	_params.dstWidth = _width;
	_params.dstHeight = _height;
	_params.invertY = true;    // GL swapchain images have their origin at the bottom left, like the window
	_params.tex[0] = _pTexture;
	_params.tex[1] = nullptr;  // colour only: the eye image has no depth
	_params.srcWidth = _pTexture->width;
	_params.srcHeight = _pTexture->height;
	const bool downscale = std::abs(_params.srcX1 - _params.srcX0) >= std::abs(_params.dstX1 - _params.dstX0)
		|| std::abs(_params.srcY1 - _params.srcY0) >= std::abs(_params.dstY1 - _params.dstY0);
	_params.filter = textureParameters::FILTER_LINEAR;
	_params.combiner = downscale ? CombinerInfo::get().getTexrectDownscaleCopyProgram()
		: CombinerInfo::get().getTexrectUpscaleCopyProgram();
	dwnd().getDrawer().copyTexturedRect(_params);
}

bool Presenter::_drawEye(u32 _eye, bool _stereo, const ScreenPart * _parts, u32 _count,
	s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight)
{
	ObjectHandle fbo;
	if (!_acquireEye(_eye, fbo))
		return false;

	if (fbo.isNotNull()) {
		const f32 scaleX = static_cast<f32>(m_info.width) / static_cast<f32>(_areaWidth);
		const f32 scaleY = static_cast<f32>(m_info.height) / static_cast<f32>(_areaHeight);
		for (u32 i = 0; i < _count; ++i) {
			FrameBuffer * pSource = _parts[i].source;
			if (pSource == nullptr)
				continue;
			// The left eye was put aside by the first walk; the buffer holds the right one
			if (_stereo && _eye == 0) {
				FrameBuffer * pLeftEye = StereoFrames::get().leftEye(pSource);
				if (pLeftEye != nullptr)
					pSource = pLeftEye;
			}
			CachedTexture * pTexture = _processedTexture(pSource);
			gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, fbo);

			GraphicsDrawer::CopyRectParams params = _parts[i].params;
			params.dstX0 = static_cast<s32>((params.dstX0 - _areaX) * scaleX);
			params.dstX1 = static_cast<s32>((params.dstX1 - _areaX) * scaleX);
			params.dstY0 = static_cast<s32>((params.dstY0 - _areaY) * scaleY);
			params.dstY1 = static_cast<s32>((params.dstY1 - _areaY) * scaleY);
			_copyToEye(params, pTexture, m_info.width, m_info.height);
		}
		_drawPicker(fbo);
	}

	coreApi().ReleaseImage(static_cast<int>(_eye));
	return fbo.isNotNull();
}

// The element picker's text, over the middle of the eye's view, below the
// centre: fixed in the view, about 2.5 degrees per line.
void Presenter::_drawPicker(const ObjectHandle & _fbo)
{
	Elements & elements = Elements::get();
	if (!elements.overlayOn())
		return;
	std::vector<std::string> lines;
	elements.status(lines);
	f32 glyphWidth = 0.0f, glyphHeight = 0.0f;
	g_textDrawer.getTextSize("0", glyphWidth, glyphHeight, 1.0f, 1.0f);
	if (lines.empty() || glyphHeight <= 0.0f || m_info.width == 0 || m_info.height == 0)
		return;

	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, _fbo);
	const f32 lineHeight = 0.034f;   // normalized device units of the eye's height
	const f32 sy = lineHeight / glyphHeight;
	const f32 sx = sy * static_cast<f32>(m_info.height) / static_cast<f32>(m_info.width);
	const s32 width = static_cast<s32>(m_info.width), height = static_cast<s32>(m_info.height);
	f32 shadow[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	f32 color[4] = { 1.0f, 0.9f, 0.3f, 1.0f };
	f32 y = -0.06f;
	for (const std::string & line : lines) {
		g_textDrawer.setTextColor(shadow);
		g_textDrawer.drawText(line.c_str(), -0.45f + 0.003f, y - 0.004f, sx, sy, 0, 0, width, height);
		g_textDrawer.setTextColor(color);
		g_textDrawer.drawText(line.c_str(), -0.45f, y, sx, sy, 0, 0, width, height);
		y -= lineHeight * 1.5f;
	}
	g_textDrawer.setTextColor(config.font.colorf);
	dwnd().getDrawer().dropRenderState();
}

// ---------------------------------------------------------------- present

void Presenter::present(FrameBuffer * _pBuffer, const ScreenPart * _parts, u32 _count,
	s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight)
{
	if (_pBuffer == nullptr || !isPresenting())
		return;

	// A new picture on screen ends the game frame: the next display list
	// takes a fresh pose. Single-buffered games never change picture.
	if (_pBuffer->m_startAddress != m_lastPresented || ++m_presentsSinceLock >= 3)
		m_needLock = true;
	m_lastPresented = _pBuffer->m_startAddress;

	const auto record = m_records.find(_pBuffer->m_startAddress);
	const BufferRecord * pRecord = record != m_records.end() ? &record->second : nullptr;
	if (m_trace) {
		u32 perspective, flat, untouched;
		Stereo::get().takeVertexCounts(perspective, flat, untouched);
		trace("  (before: %u perspective, %u flat, %u untouched vertices)", perspective, flat, untouched);
		trace("present %08x: %s, left eye copy %s", _pBuffer->m_startAddress,
			pRecord == nullptr ? "no record" : (pRecord->immersive ? "immersive" : (pRecord->stereo ? "screen 3D" : "flat")),
			StereoFrames::get().leftEye(_pBuffer) != nullptr ? "yes" : "no");
	}
	if (pRecord != nullptr && pRecord->immersive)
		_presentImmersive(_pBuffer, *pRecord);
	else
		_presentScreen(pRecord, _parts, _count, _areaX, _areaY, _areaWidth, _areaHeight);
	_updateTrace();
	// an agent's draw map ends when its picture is shown
	if (pRecord != nullptr && pRecord->immersive)
		Agent::get().presented(_pBuffer->m_startAddress, pRecord->frameId);
}

void Presenter::_presentScreen(const BufferRecord * _record, const ScreenPart * _parts, u32 _count,
	s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight)
{
	if (_count == 0 || _areaWidth <= 0 || _areaHeight <= 0)
		return;

	m_aspect = static_cast<f32>(_areaWidth) / static_cast<f32>(_areaHeight);
	// a picture the CPU wrote is the same for both eyes
	const bool stereo = _record != nullptr && _record->stereo && !_record->cpuPicture;
	bool drawn = _drawEye(0, stereo, _parts, _count, _areaX, _areaY, _areaWidth, _areaHeight);
	if (stereo)
		drawn = _drawEye(1, stereo, _parts, _count, _areaX, _areaY, _areaWidth, _areaHeight) && drawn;
	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	if (!drawn)
		return;

	m64p_vr_submit submit{};
	submit.size = sizeof(submit);
	submit.layer = stereo ? M64VR_LAYER_QUAD_STEREO : M64VR_LAYER_QUAD_MONO;
	// the frame the picture was drawn in (its position is the layer's, not the views')
	submit.frame_id = _record != nullptr ? _record->frameId : m_frame.frame_id;
	for (u32 eye = 0; eye < 2; ++eye) {
		submit.rect[eye].width = static_cast<int32_t>(m_info.width);
		submit.rect[eye].height = static_cast<int32_t>(m_info.height);
	}
	submit.quad_aspect = m_aspect;
	coreApi().Submit(&submit);
	++m_presented;
}

// Each eye's picture covers that eye's whole field of view: the full color
// image, without the VI's crop, onto the full eye image.
void Presenter::_presentImmersive(FrameBuffer * _pBuffer, const BufferRecord & _record)
{
	bool drawn = true;
	for (u32 eye = 0; eye < 2; ++eye) {
		ObjectHandle fbo;
		if (!_acquireEye(eye, fbo)) {
			drawn = false;
			continue;
		}
		if (fbo.isNotNull()) {
			FrameBuffer * pSource = _pBuffer;
			// the left walk's copy, unless the CPU wrote the picture since: then the
			// buffer holds it for both eyes (drawn from the right eye's view)
			if (eye == 0 && !_record.cpuPicture) {
				FrameBuffer * pLeftEye = StereoFrames::get().leftEye(_pBuffer);
				if (pLeftEye != nullptr)
					pSource = pLeftEye;
			}
			CachedTexture * pTexture = _processedTexture(pSource);
			gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, fbo);

			GraphicsDrawer::CopyRectParams params;
			params.srcX0 = 0;
			params.srcY0 = 0;
			params.srcX1 = std::min(static_cast<s32>(_record.width * _pBuffer->m_scale), static_cast<s32>(pTexture->width));
			params.srcY1 = std::min(static_cast<s32>(_record.height * _pBuffer->m_scale), static_cast<s32>(pTexture->height));
			params.dstX0 = 0;
			params.dstY0 = 0;
			params.dstX1 = static_cast<s32>(m_info.width);
			params.dstY1 = static_cast<s32>(m_info.height);
			_copyToEye(params, pTexture, m_info.width, m_info.height);
			_drawPicker(fbo);
		} else {
			drawn = false;
		}
		coreApi().ReleaseImage(static_cast<int>(eye));
	}
	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	if (!drawn)
		return;

	m64p_vr_submit submit{};
	submit.size = sizeof(submit);
	submit.layer = M64VR_LAYER_PROJECTION;
	submit.frame_id = _record.frameId;
	for (u32 eye = 0; eye < 2; ++eye) {
		submit.view[eye] = _record.views[eye];
		submit.rect[eye].width = static_cast<int32_t>(m_info.width);
		submit.rect[eye].height = static_cast<int32_t>(m_info.height);
	}
	coreApi().Submit(&submit);
	++m_presented;
	++m_presentedImmersive;
}

} // namespace vr
