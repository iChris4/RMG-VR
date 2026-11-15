#include "VRPresenter.h"

#include <algorithm>
#include <cstdlib>

#include "Combiner.h"
#include "Config.h"
#include "DisplayWindow.h"
#include "Graphics/Context.h"
#include "Graphics/Parameters.h"
#include "Log.h"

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
	m_presented = 0;
	if (!m_enabled)
		return;

	m_info = m64p_vr_swapchain_info{};
	m_info.size = sizeof(m_info);
	const m64p_error result = coreApi().Init(M64VR_GFX_OPENGL, nullptr, &m_info);
	if (result != M64ERR_SUCCESS) {
		LOG(LOG_WARNING, "VR: no headset session (error %d); rendering to the desktop only", static_cast<int>(result));
		return;
	}

	m_session = true;
	LOG(LOG_MINIMAL, "VR: session started, eye images %ux%u", m_info.width, m_info.height);
}

void Presenter::stop()
{
	if (!m_session)
		return;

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

void Presenter::presentScreen(const GraphicsDrawer::CopyRectParams * _copies, u32 _count,
	s32 _areaX, s32 _areaY, s32 _areaWidth, s32 _areaHeight)
{
	if (_count == 0 || _areaWidth <= 0 || _areaHeight <= 0 || !isPresenting())
		return;

	CoreApi & api = coreApi();
	uint64_t image = 0;
	if (api.AcquireImage(0, &image) != M64ERR_SUCCESS)
		return;

	const ObjectHandle fbo = _eyeFramebuffer(0, static_cast<u32>(image));
	if (fbo.isNotNull()) {
		gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, fbo);
		gfxContext.enable(enable::SCISSOR_TEST, false);
		gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 1.0f);

		const f32 scaleX = static_cast<f32>(m_info.width) / static_cast<f32>(_areaWidth);
		const f32 scaleY = static_cast<f32>(m_info.height) / static_cast<f32>(_areaHeight);
		GraphicsDrawer & drawer = dwnd().getDrawer();
		for (u32 i = 0; i < _count; ++i) {
			GraphicsDrawer::CopyRectParams params = _copies[i];
			params.dstX0 = static_cast<s32>((params.dstX0 - _areaX) * scaleX);
			params.dstX1 = static_cast<s32>((params.dstX1 - _areaX) * scaleX);
			params.dstY0 = static_cast<s32>((params.dstY0 - _areaY) * scaleY);
			params.dstY1 = static_cast<s32>((params.dstY1 - _areaY) * scaleY);
			params.dstWidth = m_info.width;
			params.dstHeight = m_info.height;
			params.invertY = true;    // GL swapchain images have their origin at the bottom left, like the window
			params.tex[1] = nullptr;  // colour only: the eye image has no depth
			const bool downscale = std::abs(params.srcX1 - params.srcX0) >= std::abs(params.dstX1 - params.dstX0)
				|| std::abs(params.srcY1 - params.srcY0) >= std::abs(params.dstY1 - params.dstY0);
			params.filter = textureParameters::FILTER_LINEAR;
			params.combiner = downscale ? CombinerInfo::get().getTexrectDownscaleCopyProgram()
				: CombinerInfo::get().getTexrectUpscaleCopyProgram();
			drawer.copyTexturedRect(params);
		}
	}

	api.ReleaseImage(0);
	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	if (!fbo.isNotNull())
		return;

	m64p_vr_submit submit{};
	submit.size = sizeof(submit);
	submit.layer = M64VR_LAYER_QUAD_MONO;
	submit.rect[0].x = 0;
	submit.rect[0].y = 0;
	submit.rect[0].width = static_cast<int32_t>(m_info.width);
	submit.rect[0].height = static_cast<int32_t>(m_info.height);
	submit.quad_aspect = static_cast<float>(_areaWidth) / static_cast<float>(_areaHeight);
	api.Submit(&submit);
	++m_presented;
}

} // namespace vr
