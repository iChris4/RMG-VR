#pragma once

// The display list is walked once per eye, both walks drawing into the same N64
// frame buffers, so the left eye has to be put aside before the right one
// overwrites it. Ported from M64Plus Quest (mupen64plus-ae-quest).

#include <map>
#include <memory>
#include <set>

#include "Types.h"

struct FrameBuffer;

namespace vr {

class StereoFrames
{
public:
	static StereoFrames & get();

	// Keeps a copy of a buffer the first (left eye) walk drew.
	void captureLeftEye(FrameBuffer * _pBuffer);

	// True during the first walk of a stereo frame. Every color image that walk
	// leaves is kept, not only the last one: games that draw through
	// intermediate buffers end on one of those.
	void setCapturing(bool _capturing) { m_capturing = _capturing; m_enteredThisPass.clear(); }
	bool isCapturing() const { return m_capturing; }

	// The first walk made this color image current. Only such images are kept
	// when the walk leaves them: when the walk starts, the current image is the
	// one the previous frame's right eye drew.
	void noteEntered(u32 _address) { if (m_capturing) m_enteredThisPass.insert(_address); }
	bool wasEntered(u32 _address) const { return m_enteredThisPass.count(_address) != 0; }

	// A buffer drawn by a single (mono) walk has no left eye any more.
	void forget(u32 _address) { m_captured.erase(_address); }

	// The kept copy for this N64 frame buffer, or null if there is none.
	FrameBuffer * leftEye(const FrameBuffer * _pBuffer) const;

	// Frees the copies; needs the graphics context.
	void destroy();

private:
	StereoFrames() = default;
	StereoFrames(const StereoFrames &) = delete;

	std::unique_ptr<FrameBuffer> _createBuffer(const FrameBuffer * _pMainBuffer);

	// A frame may touch several color images (a scene and an overlay), so copies
	// are keyed by N64 address. A copy stays valid until its buffer is drawn
	// again: games running at 30 fps show every image twice.
	std::map<u32, std::unique_ptr<FrameBuffer>> m_leftEyes;
	std::set<u32> m_captured;
	std::set<u32> m_enteredThisPass;
	bool m_capturing = false;
};

} // namespace vr
