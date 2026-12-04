#include "StereoFrames.h"

#include "DepthBuffer.h"
#include "FrameBuffer.h"
#include "GBI.h"
#include "Log.h"
#include "Textures.h"
#include "Graphics/Context.h"
#include "Graphics/Parameters.h"
#include "VR/VRPresenter.h"

using namespace graphics;

namespace vr {

StereoFrames & StereoFrames::get()
{
	static StereoFrames frames;
	return frames;
}

// Like PostProcessor's result buffer: a single-sample buffer shaped like the main one.
std::unique_ptr<FrameBuffer> StereoFrames::_createBuffer(const FrameBuffer * _pMainBuffer)
{
	std::unique_ptr<FrameBuffer> leftEye(new FrameBuffer());
	leftEye->m_startAddress = _pMainBuffer->m_startAddress;
	leftEye->m_endAddress = _pMainBuffer->m_endAddress;
	leftEye->m_size = _pMainBuffer->m_size;
	leftEye->m_width = _pMainBuffer->m_width;
	leftEye->m_height = _pMainBuffer->m_height;
	leftEye->m_scale = _pMainBuffer->m_scale;

	const CachedTexture * pMainTexture = _pMainBuffer->m_pTexture;
	CachedTexture * pTexture = leftEye->m_pTexture;
	pTexture->format = G_IM_FMT_RGBA;
	pTexture->size = pMainTexture->size;
	pTexture->clampS = 1;
	pTexture->clampT = 1;
	pTexture->frameBufferTexture = CachedTexture::fbOneSample;
	pTexture->maskS = 0;
	pTexture->maskT = 0;
	pTexture->mirrorS = 0;
	pTexture->mirrorT = 0;
	pTexture->width = pMainTexture->width;
	pTexture->height = pMainTexture->height;
	pTexture->textureBytes = pTexture->width * pTexture->height * 4;

	const FramebufferTextureFormats & fbTexFormats = gfxContext.getFramebufferTextureFormats();
	Context::InitTextureParams initParams;
	initParams.handle = pTexture->name;
	initParams.width = pTexture->width;
	initParams.height = pTexture->height;
	initParams.internalFormat = fbTexFormats.colorInternalFormat;
	initParams.format = fbTexFormats.colorFormat;
	initParams.dataType = fbTexFormats.colorType;
	gfxContext.init2DTexture(initParams);

	Context::TexParameters setParams;
	setParams.handle = pTexture->name;
	setParams.target = textureTarget::TEXTURE_2D;
	setParams.minFilter = textureParameters::FILTER_LINEAR;
	setParams.magFilter = textureParameters::FILTER_LINEAR;
	gfxContext.setTextureParameters(setParams);

	Context::FrameBufferRenderTarget bufTarget;
	bufTarget.bufferHandle = leftEye->m_FBO;
	bufTarget.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
	bufTarget.attachment = bufferAttachment::COLOR_ATTACHMENT0;
	bufTarget.textureTarget = textureTarget::TEXTURE_2D;
	bufTarget.textureHandle = pTexture->name;
	gfxContext.addFrameBufferRenderTarget(bufTarget);
	return leftEye;
}

static
bool _multisampled(const FrameBuffer * _pBuffer)
{
	return _pBuffer->m_pTexture->frameBufferTexture == CachedTexture::fbMultiSample;
}

// The buffer has a depth buffer attached, as a texture a blit can reach
static
bool _hasDepth(const FrameBuffer * _pBuffer)
{
	return _pBuffer->m_pDepthBuffer != nullptr && Context::DepthFramebufferTextures;
}

bool StereoFrames::_save(FrameBuffer * _pBuffer, Copies & _copies)
{
	const CachedTexture * pSource = _pBuffer->m_pTexture;
	std::unique_ptr<FrameBuffer> & copy = _copies[_pBuffer->m_startAddress];
	if (copy == nullptr ||
		copy->m_pTexture->width != pSource->width ||
		copy->m_pTexture->height != pSource->height)
		copy = _createBuffer(_pBuffer);
	copy->m_width = _pBuffer->m_width;
	copy->m_height = _pBuffer->m_height;
	copy->m_scale = _pBuffer->m_scale;

	// A multisampled buffer has to be resolved before it can be read
	ObjectHandle readBuffer = _pBuffer->m_FBO;
	if (_multisampled(_pBuffer)) {
		_pBuffer->resolveMultisampledTexture(true);
		readBuffer = _pBuffer->m_resolveFBO;
	}

	Context::BlitFramebuffersParams params;
	params.readBuffer = readBuffer;
	params.drawBuffer = copy->m_FBO;
	params.srcX0 = 0;
	params.srcY0 = 0;
	params.srcX1 = pSource->width;
	params.srcY1 = pSource->height;
	params.dstX0 = 0;
	params.dstY0 = 0;
	params.dstX1 = copy->m_pTexture->width;
	params.dstY1 = copy->m_pTexture->height;
	params.mask = blitMask::COLOR_BUFFER;
	params.filter = textureParameters::FILTER_NEAREST;
	if (!gfxContext.blitFramebuffers(params))
		return false;

	// The depth too: each eye's walk tests against its own
	if (_hasDepth(_pBuffer) && !_multisampled(_pBuffer)) {
		if (copy->m_pDepthTexture == nullptr) {
			copy->m_pDepthTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
			DepthBuffer::_initDepthBufferTexture(_pBuffer, copy->m_pDepthTexture, false);
			Context::FrameBufferRenderTarget target;
			target.bufferHandle = copy->m_FBO;
			target.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
			target.attachment = bufferAttachment::DEPTH_ATTACHMENT;
			target.textureHandle = copy->m_pDepthTexture->name;
			target.textureTarget = textureTarget::TEXTURE_2D;
			gfxContext.addFrameBufferRenderTarget(target);
		}
		params.mask = blitMask::DEPTH_BUFFER;
		gfxContext.blitFramebuffers(params);
	}
	return true;
}

bool StereoFrames::_restore(const FrameBuffer * _pCopy, FrameBuffer * _pBuffer)
{
	const CachedTexture * pTexture = _pBuffer->m_pTexture;
	if (_multisampled(_pBuffer) ||
		_pCopy->m_pTexture->width != pTexture->width ||
		_pCopy->m_pTexture->height != pTexture->height)
		return false;

	Context::BlitFramebuffersParams params;
	params.readBuffer = _pCopy->m_FBO;
	params.drawBuffer = _pBuffer->m_FBO;
	params.srcX0 = 0;
	params.srcY0 = 0;
	params.srcX1 = pTexture->width;
	params.srcY1 = pTexture->height;
	params.dstX0 = 0;
	params.dstY0 = 0;
	params.dstX1 = pTexture->width;
	params.dstY1 = pTexture->height;
	params.mask = blitMask::COLOR_BUFFER;
	params.filter = textureParameters::FILTER_NEAREST;
	if (!gfxContext.blitFramebuffers(params))
		return false;

	if (_hasDepth(_pBuffer) && _pCopy->m_pDepthTexture != nullptr &&
		_pCopy->m_pDepthTexture->width == pTexture->width && _pCopy->m_pDepthTexture->height == pTexture->height) {
		params.mask = blitMask::DEPTH_BUFFER;
		gfxContext.blitFramebuffers(params);
		// Copies of the depth buffer made before are stale
		_pBuffer->m_pDepthBuffer->m_copied = false;
		_pBuffer->m_pDepthBuffer->m_resolved = false;
	}
	return true;
}

void StereoFrames::enterLeftEye(FrameBuffer * _pBuffer)
{
	if (!m_capturing || _pBuffer == nullptr || _pBuffer->m_pTexture == nullptr || _pBuffer->m_isDepthBuffer)
		return;
	const u32 address = _pBuffer->m_startAddress;
	if (!m_in.insert(address).second)
		return;

	// A multisampled buffer cannot take a copy back: the left eye walk draws
	// over the right eye's picture there
	if (!_multisampled(_pBuffer) && _save(_pBuffer, m_rightEyes)) {
		m_rightAside.insert(address);
		const FrameBuffer * pLeft = leftEye(_pBuffer);
		if (pLeft != nullptr)
			_restore(pLeft, _pBuffer);
	}
	// The walk goes on drawing into this buffer
	gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, _pBuffer->m_FBO);
}

void StereoFrames::leaveLeftEye(FrameBuffer * _pBuffer)
{
	if (_pBuffer == nullptr)
		return;
	const u32 address = _pBuffer->m_startAddress;
	if (m_in.erase(address) == 0)
		return;
	const bool rightAside = m_rightAside.erase(address) != 0;
	if (_pBuffer->m_pTexture == nullptr || _pBuffer->m_isDepthBuffer)
		return;

	Presenter::get().trace("  left eye copy of %08x%s", address, rightAside ? ", right eye back" : "");
	if (_save(_pBuffer, m_leftEyes)) {
		m_captured.insert(address);
	} else {
		m_captured.erase(address);
		static u32 failures = 0;
		if (failures++ < 5)
			LOG(LOG_WARNING, "VR: left eye copy failed for a %ux%u buffer", _pBuffer->m_pTexture->width,
				_pBuffer->m_pTexture->height);
	}
	if (rightAside) {
		const auto right = m_rightEyes.find(address);
		if (right != m_rightEyes.end())
			_restore(right->second.get(), _pBuffer);
	}
	gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, _pBuffer->m_FBO);
}

void StereoFrames::endLeftEyeWalk()
{
	const std::set<u32> in = m_in;
	for (u32 address : in)
		leaveLeftEye(frameBufferList().getBuffer(address));
	m_in.clear();
	m_rightAside.clear();
	// The right eye walk starts in the current buffer
	FrameBuffer * pCurrent = frameBufferList().getCurrent();
	if (pCurrent != nullptr)
		gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, pCurrent->m_FBO);
}

void StereoFrames::abandonLeftEyeWalk()
{
	m_in.clear();
	m_rightAside.clear();
}

FrameBuffer * StereoFrames::leftEye(const FrameBuffer * _pBuffer) const
{
	if (_pBuffer == nullptr || m_captured.count(_pBuffer->m_startAddress) == 0)
		return nullptr;
	const auto iter = m_leftEyes.find(_pBuffer->m_startAddress);
	return iter != m_leftEyes.end() ? iter->second.get() : nullptr;
}

void StereoFrames::destroy()
{
	m_captured.clear();
	m_in.clear();
	m_rightAside.clear();
	m_leftEyes.clear();
	m_rightEyes.clear();
	m_capturing = false;
}

} // namespace vr
