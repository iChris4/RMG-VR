#pragma once

// Per-eye rendering. Each display list is walked once per eye
// (RSP_ProcessDList); after the vertex transform every vertex is moved into
// that eye's view. The game's matrices are never modified.
//
// Screen mode (3D on the virtual screen): a horizontal shift in clip space,
//   x' = x + s * (w - c),  |s * (w - c)| <= |s * w|
// s is the eye's separation, c the convergence depth in the game's w units.
//
// Immersive mode (6DoF): the game's clip position is taken back to the game
// camera's view space with the game's own projection, read from its matrix:
//   x_c = k (sx X + ox Z),  y_c = k (sy Y + oy Z),  z_c = -A w_c + kB,  w_c = -k Z
// The point is then seen from the eye, posed relative to the game camera in
// metres (UnitsPerMeter converts), and projected with the eye's own field of
// view. Depth keeps the game's mapping z = -A w + kB, now of the eye's depth,
// so the depth test and fog behave as the game expects.

#include "Types.h"

struct SPVertex;

namespace vr {

enum class Eye : u32 { Mono = 0, Left = 1, Right = 2 };
enum class StereoMode : u32 { Off = 0, Screen, Immersive };

// One eye relative to the game camera (rig space: +X right, +Y up, -Z forward).
struct EyeView
{
	f32 rotation[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };  // eye to rig, column vectors
	f32 position[3] = { 0, 0, 0 };                                   // metres
	f32 tanLeft = -1, tanRight = 1, tanUp = 1, tanDown = -1;          // field of view
};

struct ImmersiveSetup
{
	EyeView eyes[2];  // left, right
	f32 unitsPerMeter = 100.0f;
};

class Stereo
{
public:
	static Stereo & get();

	// Before each display list. _track: note perspective geometry even in single walks.
	void beginDisplayList(StereoMode _mode, f32 _separation, f32 _convergence, const ImmersiveSetup * _immersive,
		bool _track);
	// Vertices must go through processVertices.
	bool isActive() const { return m_eye != Eye::Mono || m_tracking; }
	// Walk the display list once per eye.
	bool isEnabled() const { return m_mode != StereoMode::Off; }
	StereoMode mode() const { return m_mode; }
	// Before each walk.
	void setEye(Eye _eye);
	Eye eye() const { return m_eye; }
	bool isShifting() const { return m_eye != Eye::Mono; }
	// The current walk renders the headset's whole view.
	bool isImmersiveWalk() const { return m_eye != Eye::Mono && m_mode == StereoMode::Immersive; }
	// ... and the current draw goes to a picture that is shown (not an
	// auxiliary buffer used as a texture, not the depth image). Its clip space
	// then spans the whole picture: the shader viewport and the scissor cover
	// it all, whatever the game set.
	bool isImmersiveTarget() const;

	// After the transform of _count vertices, before billboarding and clipping.
	// _linearOnly: billboard vertices, whose anchor (already moved) is added
	// afterwards, get no translation.
	void processVertices(SPVertex * _vertices, u32 _count, bool _linearOnly);

	// Whether perspective geometry was drawn since the last call.
	bool takePerspectiveSeen() { const bool seen = m_perspectiveSinceTake; m_perspectiveSinceTake = false; return seen; }

	f32 convergence() const;

	// Debug trace: vertices seen since the last call (perspective, flat, left alone).
	void takeVertexCounts(u32 & _perspective, u32 & _flat, u32 & _untouched)
	{
		_perspective = m_countPerspective; _flat = m_countFlat; _untouched = m_countUntouched;
		m_countPerspective = m_countFlat = m_countUntouched = 0;
	}

private:
	Stereo() = default;

	struct GameProjection
	{
		bool valid = false;
		f32 sx = 1, sy = 1, ox = 0, oy = 0, k = 1, A = 0;
	};
	struct EyeTransform
	{
		f32 r[3][3];
		f32 tau[3];
		f32 ax, bx, ay, by;
	};

	void _measure(f32 _w);
	f32 _percentile(f32 _fraction) const;
	void _screenVertices(SPVertex * _vertices, u32 _count, bool _orthographic, bool _linearOnly);
	void _immersiveVertices(SPVertex * _vertices, u32 _count, bool _orthographic, bool _linearOnly);
	void _updateMatrix();
	void _updateEyeTransform();

	static constexpr int Bins = 96;   // log2(w) from -8 to 40 in steps of 0.5
	u32 m_histogram[Bins] = {};
	u32 m_measured = 0;
	f32 m_autoLogConvergence = 0.0f;
	f32 m_autoConvergence = 0.0f;
	bool m_haveAutoConvergence = false;

	StereoMode m_mode = StereoMode::Off;
	bool m_tracking = false;
	f32 m_separation = 0.0f;
	f32 m_fixedConvergence = 0.0f;
	ImmersiveSetup m_immersive;
	Eye m_eye = Eye::Mono;
	// Flat geometry drawn before any perspective geometry of a walk is a
	// background (a sky) and goes to infinity; drawn after it, an overlay.
	bool m_perspectiveSeen = false;
	bool m_perspectiveSinceTake = false;

	// The combined matrix the cached analysis belongs to.
	f32 m_matrix[4][4] = {};
	bool m_matrixValid = false;
	bool m_orthographic = false;
	GameProjection m_projection;      // of the current matrix
	GameProjection m_lastProjection;  // last valid one, for skies
	f32 m_flipY = 1.0f;               // -1 when the game's viewport flips Y
	EyeTransform m_eyeTransform{};
	bool m_eyeTransformValid = false;

	u32 m_countPerspective = 0;
	u32 m_countFlat = 0;
	u32 m_countUntouched = 0;
};

} // namespace vr
