#pragma once

// The display list is walked once per eye, both walks drawing into the same N64
// frame buffers, so the left eye has to be put aside before the right one
// overwrites it. Ported from M64Plus Quest (mupen64plus-ae-quest).
//
// Each walk goes on from its own eye's picture: games build a frame over
// several display lists drawn into the same color image (Wipeout, Paper
// Mario). While the left eye walk is in an image, the image holds the left
// eye's picture (its copy put back) and the right eye's is put aside; when the
// walk leaves the image (selects another one, or ends), the left eye's is kept
// and the right eye's put back, for the right eye walk.

#include <map>
#include <memory>
#include <set>

#include "Types.h"
#include "Graphics/ObjectHandle.h"

struct FrameBuffer;

namespace vr {

class StereoFrames
{
public:
	static StereoFrames & get();

	// True during the first walk of a stereo frame.
	void setCapturing(bool _capturing) { m_capturing = _capturing; }
	bool isCapturing() const { return m_capturing; }

	// The left eye walk enters a color image (it is current when the walk starts,
	// or the walk selects it), and leaves it.
	void enterLeftEye(FrameBuffer * _pBuffer);
	void leaveLeftEye(FrameBuffer * _pBuffer);
	bool isIn(u32 _address) const { return m_in.count(_address) != 0; }
	// The end of the left eye walk: leaves the images it is still in.
	void endLeftEyeWalk();
	// The left eye walk stops for the CPU and is finished as a single walk: the
	// images keep what it drew.
	void abandonLeftEyeWalk();

	// A buffer drawn by a single (mono) walk has no left eye any more.
	void forget(u32 _address) { m_captured.erase(_address); }

	// The kept copy for this N64 frame buffer, or null if there is none.
	FrameBuffer * leftEye(const FrameBuffer * _pBuffer) const;

	bool hasCopies() const { return !m_leftEyes.empty() || !m_rightEyes.empty(); }

	// Frees the copies; needs the graphics context.
	void destroy();

private:
	StereoFrames() = default;
	StereoFrames(const StereoFrames &) = delete;

	using Copies = std::map<u32, std::unique_ptr<FrameBuffer>>;
	static std::unique_ptr<FrameBuffer> _createBuffer(const FrameBuffer * _pMainBuffer);
	// Copies the buffer's picture into its copy in _copies (made or remade to
	// fit). Copies are single-sample: a multisampled buffer is resolved.
	static bool _save(FrameBuffer * _pBuffer, Copies & _copies);
	// Puts a copy back into the buffer (into each sample of a multisampled one).
	static bool _restore(const FrameBuffer * _pCopy, FrameBuffer * _pBuffer);

	// A frame may touch several color images (a scene and an overlay), so copies
	// are keyed by N64 address. A left eye copy stays valid until its buffer is
	// drawn again: games running at 30 fps show every image twice.
	Copies m_leftEyes;
	Copies m_rightEyes;            // put aside while the left eye walk draws
	std::set<u32> m_captured;      // left eye copies that are valid
	std::set<u32> m_in;            // images the left eye walk is in
	std::set<u32> m_rightAside;    // ... whose right eye picture is put aside
	bool m_capturing = false;
};

} // namespace vr
