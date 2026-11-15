#include "VRPresenter.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "Combiner.h"
#include "Config.h"
#include "DisplayWindow.h"
#include "FrameBuffer.h"
#include "Log.h"
#include "PostProcessor.h"
#include "Textures.h"
#include "Graphics/Context.h"
#include "Graphics/Parameters.h"
#include "VR/StereoFrames.h"
#include "VR/VRStereo.h"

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

	LOG(LOG_MINIMAL, "VR: enabled; threaded video and vsync off, %ux native resolution",
		config.frameBufferEmulation.nativeResFactor);
}

void Presenter::start()
{
	m_session = false;
	m_stereoFrame = false;
	m_presented = 0;
	if (!m_enabled)
		return;

	m_settings = Settings();
	if (coreApi().ReadSettings != nullptr)
		coreApi().ReadSettings(m_settings);
	m_settings.screenDepth = std::max(0.0f, std::min(m_settings.screenDepth, 0.95f));

	m_info = m64p_vr_swapchain_info{};
	m_info.size = sizeof(m_info);
	const m64p_error result = coreApi().Init(M64VR_GFX_OPENGL, nullptr, &m_info);
	if (result != M64ERR_SUCCESS) {
		LOG(LOG_WARNING, "VR: no headset session (error %d); rendering to the desktop only", static_cast<int>(result));
		return;
	}

	m_session = true;
	LOG(LOG_MINIMAL, "VR: session started, eye images %ux%u; screen %s, depth %.2f, convergence %s",
		m_info.width, m_info.height, m_settings.screenStereo ? "3D" : "flat", m_settings.screenDepth,
		m_settings.screenConvergence > 0.0f ? "fixed" : "automatic");
}

void Presenter::stop()
{
	if (!m_session)
		return;

	Stereo::get().beginDisplayList(false, 0.0f, 0.0f);
	StereoFrames::get().destroy();
	_deleteFramebuffers();
	coreApi().Shutdown();
	m_session = false;
	LOG(LOG_MINIMAL, "VR: session stopped after %u pictures", m_presented);
}

bool Presenter::isPresenting() const
{
	if (!m_session)
		return false;
	const m64p_vr_state state = coreApi().GetState();
	return state == M64VR_STATE_RUNNING || state == M64VR_STATE_VISIBLE || state == M64VR_STATE_FOCUSED;
}

void Presenter::beginDisplayList()
{
	const bool stereo = m_settings.screenStereo && m_settings.screenDepth > 0.0f && isPresenting();
	f32 separation = 0.0f;
	if (stereo) {
		m64p_vr_frame frame{};
		frame.size = sizeof(frame);
		f32 screenHeight = 1.5f;
		if (coreApi().GetFrame(&frame) == M64ERR_SUCCESS) {
			screenHeight = frame.screen_height;
			if ((frame.flags & M64VR_FRAME_POSITION_VALID) != 0) {
				const f32 dx = frame.rig[1].pose.px - frame.rig[0].pose.px;
				const f32 dy = frame.rig[1].pose.py - frame.rig[0].pose.py;
				const f32 dz = frame.rig[1].pose.pz - frame.rig[0].pose.pz;
				const f32 ipd = std::sqrt(dx * dx + dy * dy + dz * dz);
				if (ipd > 0.045f && ipd < 0.085f)
					m_ipd = ipd;
			}
		}
		// Per eye, in normalized device units: the two eyes' images of a point
		// at infinity lie screenDepth * IPD apart on a screen that is
		// screenHeight * aspect metres wide, so infinity appears at
		// distance / (1 - screenDepth) and the eyes never diverge.
		const f32 screenWidth = std::max(0.1f, screenHeight * m_aspect);
		separation = m_settings.screenDepth * m_ipd / screenWidth;
	}
	Stereo::get().beginDisplayList(stereo, separation, m_settings.screenConvergence);
	m_stereoFrame = stereo;
}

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

bool Presenter::_drawEye(u32 _eye, bool _stereo, const ScreenPart * _parts, u32 _count,
	s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight)
{
	CoreApi & api = coreApi();
	uint64_t image = 0;
	if (api.AcquireImage(static_cast<int>(_eye), &image) != M64ERR_SUCCESS)
		return false;

	const ObjectHandle fbo = _eyeFramebuffer(_eye, static_cast<u32>(image));
	if (fbo.isNotNull()) {
		gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, fbo);
		gfxContext.enable(enable::SCISSOR_TEST, false);
		gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 1.0f);

		const f32 scaleX = static_cast<f32>(m_info.width) / static_cast<f32>(_areaWidth);
		const f32 scaleY = static_cast<f32>(m_info.height) / static_cast<f32>(_areaHeight);
		GraphicsDrawer & drawer = dwnd().getDrawer();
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
			params.dstWidth = m_info.width;
			params.dstHeight = m_info.height;
			params.invertY = true;    // GL swapchain images have their origin at the bottom left, like the window
			params.tex[0] = pTexture;
			params.tex[1] = nullptr;  // colour only: the eye image has no depth
			params.srcWidth = pTexture->width;
			params.srcHeight = pTexture->height;
			const bool downscale = std::abs(params.srcX1 - params.srcX0) >= std::abs(params.dstX1 - params.dstX0)
				|| std::abs(params.srcY1 - params.srcY0) >= std::abs(params.dstY1 - params.dstY0);
			params.filter = textureParameters::FILTER_LINEAR;
			params.combiner = downscale ? CombinerInfo::get().getTexrectDownscaleCopyProgram()
				: CombinerInfo::get().getTexrectUpscaleCopyProgram();
			drawer.copyTexturedRect(params);
		}
	}

	api.ReleaseImage(static_cast<int>(_eye));
	return fbo.isNotNull();
}

void Presenter::presentScreen(const ScreenPart * _parts, u32 _count,
	s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight)
{
	if (_count == 0 || _areaWidth <= 0 || _areaHeight <= 0 || !isPresenting())
		return;

	m_aspect = static_cast<f32>(_areaWidth) / static_cast<f32>(_areaHeight);
	const bool stereo = m_stereoFrame;
	bool drawn = _drawEye(0, stereo, _parts, _count, _areaX, _areaY, _areaWidth, _areaHeight);
	if (stereo)
		drawn = _drawEye(1, stereo, _parts, _count, _areaX, _areaY, _areaWidth, _areaHeight) && drawn;
	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	if (!drawn)
		return;

	m64p_vr_submit submit{};
	submit.size = sizeof(submit);
	submit.layer = stereo ? M64VR_LAYER_QUAD_STEREO : M64VR_LAYER_QUAD_MONO;
	for (u32 eye = 0; eye < 2; ++eye) {
		submit.rect[eye].x = 0;
		submit.rect[eye].y = 0;
		submit.rect[eye].width = static_cast<int32_t>(m_info.width);
		submit.rect[eye].height = static_cast<int32_t>(m_info.height);
	}
	submit.quad_aspect = m_aspect;
	coreApi().Submit(&submit);
	++m_presented;
}

} // namespace vr
