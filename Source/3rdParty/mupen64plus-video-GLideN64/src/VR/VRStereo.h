#pragma once

// Two-pass stereo for the virtual screen. Each display list is walked once per
// eye (RSP_ProcessDList); after the vertex transform every perspective vertex
// gets a horizontal shift in clip space:
//
//   x' = x + s * (w - c),  |s * (w - c)| <= |s * w|
//
// s is the eye's separation (negative for the left eye), c the convergence
// depth in the game's w units. Geometry at depth c lies on the screen plane,
// nearer geometry in front of it, distant geometry approaches the parallax at
// infinity. The game's matrices are never modified.

#include "Types.h"

struct SPVertex;

namespace vr {

enum class Eye : u32 { Mono = 0, Left = 1, Right = 2 };

class Stereo
{
public:
	static Stereo & get();

	// Before each display list. _separation: parallax at infinity per eye in
	// normalized device units (> 0); _convergence: 0 for automatic.
	void beginDisplayList(bool _enabled, f32 _separation, f32 _convergence);
	// Walk the display list once per eye.
	bool isEnabled() const { return m_enabled; }
	// Before each walk.
	void setEye(Eye _eye);
	Eye eye() const { return m_eye; }
	bool isShifting() const { return m_eye != Eye::Mono; }

	// After the transform of _count vertices with _combined, before clipping.
	void shiftVertices(SPVertex * _vertices, u32 _count, const f32 _combined[4][4]);

	f32 convergence() const;

private:
	Stereo() = default;
	void _measure(f32 _w);
	f32 _percentile(f32 _fraction) const;

	static constexpr int Bins = 96;   // log2(w) from -8 to 40 in steps of 0.5
	u32 m_histogram[Bins] = {};
	u32 m_measured = 0;
	f32 m_autoLogConvergence = 0.0f;
	f32 m_autoConvergence = 0.0f;
	bool m_haveAutoConvergence = false;

	bool m_enabled = false;
	f32 m_separation = 0.0f;
	f32 m_fixedConvergence = 0.0f;
	Eye m_eye = Eye::Mono;
	// Flat geometry drawn before any perspective geometry of a walk is a
	// background (a sky) and goes to infinity; drawn after it, an overlay on the
	// screen plane.
	bool m_perspectiveSeen = false;
};

} // namespace vr
