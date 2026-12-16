#pragma once

// Backgrounds that fill the view (VRElements' Fill, Stretch, Sphere and Tile
// modes).
//
// A background is drawn by the game for its own camera, which sees only part
// of the headset's view. In these modes the background is first drawn into
// the eye's picture as the game drew it, in the game's picture space; once the
// background is complete (the frame's first 3D in that walk), it is copied and
// drawn back seen from the eye at infinity, with the rest of the view filled:
// its mean colour, its edges drawn out, or a dome that continues its rows (the
// SpaghettiKart skybox idea, with the colours taken from the picture).
//
// Tile: a background drawn with a repeating texture (a texture rectangle whose
// tiles wrap, as Rayman 2's clouds) repeats in the picture every period. Each
// direction of the view is mapped by its angles from the game camera's axis
// (yaw across, elevation up, a whole number of periods around) to the picture
// and wrapped into one period inside the window: the texture all around, at
// the size the game drew it, fading to its mean colour toward straight up and
// down where it narrows to a point. Without a period across: Sphere.

#include <memory>

#include "Types.h"
#include "Graphics/ObjectHandle.h"

struct FrameBuffer;
struct CachedTexture;

namespace graphics {
	class VRBackgroundShaderProgram;
	struct VRBackgroundParameters;
}

namespace vr {

class Background
{
public:
	static Background & get();

	// Draws the background in _pBuffer (in its picture space, inside
	// _params.window) back into the same buffer, as the eye sees it. The
	// caller fills the geometry of _params; texSize and lod are set here.
	bool warp(FrameBuffer * _pBuffer, graphics::VRBackgroundParameters & _params);

	// Frees the GL objects; needs the context.
	void destroy();

private:
	Background() = default;

	std::unique_ptr<graphics::VRBackgroundShaderProgram> m_program;
	bool m_programTried = false;
	// The picture as the game drew it, mipmapped (a texture of its own: a
	// FrameBuffer's may be multisampled)
	CachedTexture * m_pCopy = nullptr;
	graphics::ObjectHandle m_copyFBO;
	u32 m_levels = 1;
	void (*m_generateMipmap)(u32 _target) = nullptr;
};

} // namespace vr
