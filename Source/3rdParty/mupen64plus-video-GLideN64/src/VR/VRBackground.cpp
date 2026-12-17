#include "VRBackground.h"

#include <algorithm>
#include <cmath>

#include "DisplayWindow.h"
#include "FrameBuffer.h"
#include "gDP.h"
#include "gSP.h"
#include "GraphicsDrawer.h"
#include "Log.h"
#include "Textures.h"
#include "Graphics/Context.h"
#include "Graphics/Parameters.h"
#include "Graphics/ShaderProgram.h"
#include "VR/VRCoreApi.h"

using namespace graphics;

namespace vr {

namespace {
constexpr u32 GL_TEXTURE_2D_TARGET = 0x0DE1;
}

Background & Background::get()
{
	static Background background;
	return background;
}

void Background::destroy()
{
	m_program.reset();
	m_programTried = false;
	if (m_pCopy != nullptr) {
		gfxContext.deleteFramebuffer(m_copyFBO);
		textureCache().removeFrameBufferTexture(m_pCopy);
		m_pCopy = nullptr;
		m_copyFBO = ObjectHandle();
	}
	m_generateMipmap = nullptr;
}

bool Background::warp(FrameBuffer * _pBuffer, VRBackgroundParameters & _params)
{
	if (_pBuffer == nullptr)
		return false;
	if (!m_programTried) {
		m_programTried = true;
		m_program.reset(gfxContext.createVRBackgroundShader());
		if (coreApi().GetProcAddress != nullptr)
			m_generateMipmap = reinterpret_cast<void (*)(u32)>(coreApi().GetProcAddress("glGenerateMipmap"));
		LOG(LOG_MINIMAL, "VR: background shader %s, mipmaps %s", m_program ? "ready" : "not available",
			m_generateMipmap != nullptr ? "yes" : "no");
	}
	if (!m_program)
		return false;

	GraphicsDrawer & drawer = dwnd().getDrawer();
	// Native resolution texrects are drawn in batches: the background must be complete
	drawer.flush();

	CachedTexture * pSource = _pBuffer->m_pTexture;
	ObjectHandle readBuffer = _pBuffer->m_FBO;
	if (pSource->frameBufferTexture == CachedTexture::fbMultiSample) {
		_pBuffer->resolveMultisampledTexture(true);
		// The 3D is drawn into the buffer next: a later resolve (the copy to RDRAM, Mario Kart 64's
		// jumbotron) must not reuse this one, which holds only the background
		_pBuffer->m_resolved = false;
		pSource = _pBuffer->m_pResolveTexture;
		readBuffer = _pBuffer->m_resolveFBO;
	}
	const u32 width = pSource->width;
	const u32 height = pSource->height;
	if (width == 0 || height == 0 || _pBuffer->m_scale <= 0.0f)
		return false;

	// The copy, mipmapped for the colour averages
	if (m_pCopy == nullptr || m_pCopy->width != width || m_pCopy->height != height) {
		if (m_pCopy != nullptr) {
			gfxContext.deleteFramebuffer(m_copyFBO);
			textureCache().removeFrameBufferTexture(m_pCopy);
		}
		m_pCopy = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
		m_copyFBO = gfxContext.createFramebuffer();
		CachedTexture * pTexture = m_pCopy;
		pTexture->format = G_IM_FMT_RGBA;
		pTexture->size = pSource->size;
		pTexture->clampS = 1;
		pTexture->clampT = 1;
		pTexture->frameBufferTexture = CachedTexture::fbOneSample;
		pTexture->width = width;
		pTexture->height = height;
		pTexture->textureBytes = width * height * 4;
		m_levels = 1;
		while ((std::max(width, height) >> m_levels) > 0)
			++m_levels;
		if (m_generateMipmap == nullptr)
			m_levels = 1;

		const FramebufferTextureFormats & formats = gfxContext.getFramebufferTextureFormats();
		Context::InitTextureParams init;
		init.handle = pTexture->name;
		init.width = width;
		init.height = height;
		init.mipMapLevels = m_levels;
		init.internalFormat = formats.colorInternalFormat;
		init.format = formats.colorFormat;
		init.dataType = formats.colorType;
		gfxContext.init2DTexture(init);

		Context::FrameBufferRenderTarget target;
		target.bufferHandle = m_copyFBO;
		target.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
		target.attachment = bufferAttachment::COLOR_ATTACHMENT0;
		target.textureTarget = textureTarget::TEXTURE_2D;
		target.textureHandle = pTexture->name;
		gfxContext.addFrameBufferRenderTarget(target);
	}

	Context::BlitFramebuffersParams blit;
	blit.readBuffer = readBuffer;
	blit.drawBuffer = m_copyFBO;
	blit.srcX0 = 0;
	blit.srcY0 = 0;
	blit.srcX1 = static_cast<s32>(width);
	blit.srcY1 = static_cast<s32>(height);
	blit.dstX0 = 0;
	blit.dstY0 = 0;
	blit.dstX1 = static_cast<s32>(width);
	blit.dstY1 = static_cast<s32>(height);
	blit.mask = blitMask::COLOR_BUFFER;
	blit.filter = textureParameters::FILTER_NEAREST;
	gfxContext.enable(enable::SCISSOR_TEST, false);
	gfxContext.blitFramebuffers(blit);

	Context::BindTextureParameters bind;
	bind.texture = m_pCopy->name;
	bind.textureUnitIndex = textureIndices::Tex[0];
	bind.target = textureTarget::TEXTURE_2D;
	gfxContext.bindTexture(bind);
	if (m_generateMipmap != nullptr && m_levels > 1)
		m_generateMipmap(GL_TEXTURE_2D_TARGET);

	Context::TexParameters texParams;
	texParams.handle = m_pCopy->name;
	texParams.textureUnitIndex = textureIndices::Tex[0];
	texParams.target = textureTarget::TEXTURE_2D;
	texParams.minFilter = m_levels > 1 ? textureParameters::FILTER_LINEAR_MIPMAP_NEAREST : textureParameters::FILTER_LINEAR;
	texParams.magFilter = textureParameters::FILTER_LINEAR;
	texParams.wrapS = textureParameters::WRAP_CLAMP_TO_EDGE;
	texParams.wrapT = textureParameters::WRAP_CLAMP_TO_EDGE;
	texParams.maxMipmapLevel = Parameter(static_cast<s32>(m_levels) - 1);
	gfxContext.setTextureParameters(texParams);

	// Sizes in N64 pixels; the averages sample the window 8 across
	const f32 scale = _pBuffer->m_scale;
	_params.texSize[0] = static_cast<f32>(width) / scale;
	_params.texSize[1] = static_cast<f32>(height) / scale;
	const f32 windowTexels = std::max(1.0f, (_params.window[2] - _params.window[0]) * scale);
	_params.lod = std::max(0.0f, std::min(std::log2(windowTexels / 8.0f), static_cast<f32>(m_levels) - 1.0f));
	m_program->setParameters(_params);

	// Over the whole picture, nothing else
	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, _pBuffer->m_FBO);
	gfxContext.setViewport(0, 0, static_cast<s32>(width), static_cast<s32>(height));
	gfxContext.enable(enable::CULL_FACE, false);
	gfxContext.enable(enable::BLEND, false);
	gfxContext.enable(enable::DEPTH_TEST, false);
	gfxContext.enableDepthWrite(false);

	RectVertex quad[4] = {};
	const f32 corners[4][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { -1.0f, 1.0f }, { 1.0f, 1.0f } };
	for (int i = 0; i < 4; ++i) {
		quad[i].x = corners[i][0];
		quad[i].y = corners[i][1];
		quad[i].z = 0.0f;
		quad[i].w = 1.0f;
		quad[i].s0 = (corners[i][0] + 1.0f) * 0.5f;
		quad[i].t0 = (corners[i][1] + 1.0f) * 0.5f;
	}
	Context::DrawRectParameters rect;
	rect.mode = drawmode::TRIANGLE_STRIP;
	rect.verticesCount = 4;
	rect.vertices = quad;
	rect.combiner = m_program.get();
	m_program->activate();
	gfxContext.drawRects(rect);
	gfxContext.enable(enable::SCISSOR_TEST, true);

	// GLideN64 sets its own state again at the next draw
	gSP.changed |= CHANGED_GEOMETRYMODE | CHANGED_VIEWPORT;
	gDP.changed |= CHANGED_RENDERMODE | CHANGED_TILE | CHANGED_COMBINE | CHANGED_SCISSOR;
	drawer.dropRenderState();
	return true;
}

} // namespace vr
