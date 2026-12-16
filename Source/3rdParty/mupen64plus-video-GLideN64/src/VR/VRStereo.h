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
//
// 2D in immersive mode. Flat geometry (orthographic triangles, texture and
// fill rectangles) drawn into the shown picture is placed by when it comes:
// - before any 3D of the frame, a background: at infinity, in the directions
//   the game camera saw;
// - after it, an overlay (HUD, menus): on the virtual screen, a panel fixed in
//   the room where the cinema screen is, seen by each eye from where it is,
//   and clipped to its edges as the game's own screen clipped it;
// - covering the whole picture (clears, fades, full screen effects): over the
//   eye's whole view, as before.
// 3D drawn into a small viewport (OoT's A button) is part of the 2D layer and
// goes on the virtual screen too. Both placements are linear maps of the
// game's clip position, so billboard offsets follow their anchor exactly.
//
// Sprites in the scene. A texture rectangle drawn after the 3D at a depth of
// its own (prim depth) and hidden by what is in front of it (depth compare)
// is part of the scene: Rayman 2's lums and Murphy's eyes. Its depth gives
// its distance from the game camera through the scene's depth mapping,
//   z/w = -A + k B / w,  so  w = k B / (z/w + A)
// (z/w from the prim depth through the viewport), and it is placed there,
// facing the game camera as the game drew it, and depth tested from the eye.

#include "Types.h"

struct SPVertex;
struct RectVertex;

namespace vr {

// Where flat geometry went (SPVertex::vrPlace)
namespace place {
	constexpr u8 Scene = 0;      // 3D, or left as the game drew it outside immersive pictures
	constexpr u8 Panel = 1;      // on the virtual screen
	constexpr u8 Infinity = 2;   // a background, at infinity
	constexpr u8 WholeView = 3;  // over the eye's whole view (fades)
}

enum class Eye : u32 { Mono = 0, Left = 1, Right = 2 };
enum class StereoMode : u32 { Off = 0, Screen, Immersive };

// One eye relative to the game camera (rig space: +X right, +Y up, -Z forward).
struct EyeView
{
	f32 rotation[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };  // eye to rig, column vectors
	f32 position[3] = { 0, 0, 0 };                                   // metres, camera offset applied
	f32 roomPosition[3] = { 0, 0, 0 };                               // metres, from home: for the virtual screen
	f32 tanLeft = -1, tanRight = 1, tanUp = 1, tanDown = -1;          // field of view
};

struct ImmersiveSetup
{
	EyeView eyes[2];  // left, right
	f32 unitsPerMeter = 100.0f;
	// The virtual screen: centred straight ahead of home, facing it
	f32 screenDistance = 2.0f;   // metres
	f32 screenHeight = 1.5f;     // metres
	f32 screenAspect = 4.0f / 3.0f;
};

// What a game frame drew into its shown pictures.
struct FrameStats
{
	bool perspective = false;  // any 3D
	f32 cameraFovY = 0.0f;     // vertical field of view of the camera that drew most of it, degrees; 0 if unknown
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
	// ... and the depth image the game reads back is drawn in software
	// (SoftwareRender), from the game's own camera: what that camera sees is
	// drawn too, even out of the eye's view.
	bool drawsGameDepth() const;

	// After the transform of _count vertices, before billboarding and clipping.
	// _billboardAnchor: in billboard mode, the vertex (already moved) added to
	// these afterwards; they are offsets from it, mapped as it was.
	void processVertices(SPVertex * _vertices, u32 _count, const SPVertex * _billboardAnchor);
	// Around processVertices of vertices whose Y the microcode negates after
	// (software vertices, Factor 5): the game's clip position is (x, -y, z, w),
	// the projection is read with that Y, and the vertices come back with
	// their Y as given, for the caller to negate.
	void setNegatedY(bool _negated) { m_negatedY = _negated; }

	// A texture or fill rectangle the game drew, in N64 pixels of the color
	// image (see the 2D rules above). Infinity, Panel, Scene: moved, the
	// vertices are now homogeneous. _fillColor: a fill mode rectangle's color
	// (RGBA), else null. Full width fill mode strips are clears; black ones at
	// the top or bottom after the scene are letterbox bars, hidden since the
	// eyes see past them. _textured: a texture rectangle, else a fill
	// rectangle. The rule of the rect's element (VRElements) comes before these.
	// Scene: a sprite in the scene (see above), to draw with sceneRectDepth()
	// as its prim depth. _period: the N64 pixels a texture rectangle's picture
	// repeats over, across and down (0: it does not), or null; a background
	// keeps it for the Tile mode.
	enum class RectPlacement { Unchanged, Infinity, Panel, Hidden, Scene };
	RectPlacement placeRect(RectVertex * _vertices, u32 _count, const f32 * _fillColor, bool _textured,
		const f32 * _period = nullptr);
	// The last Scene rect's depth from the eye, as the game's prim depth
	// (normalized, through the viewport): the depth image is the eye's.
	f32 sceneRectDepth() const { return m_sceneRectDepth; }

	// Draw time, for triangles drawn into an immersive picture: the rule of
	// their element (VRElements) may place them elsewhere than where they went
	// when loaded. _elements: indices into _vertices, or null for a plain array.
	// Returns false when the draw is hidden; else _out is the vertex array to
	// draw: _vertices, or a copy placed again from the game's own positions
	// (SPVertex::vrClip). _panel: the draw is on the virtual screen (in, out).
	bool placeTriangles(SPVertex * _vertices, u32 _vertexCount, const u16 * _elements, u32 _elementCount,
		SPVertex *& _out, bool & _panel);

	// 2D on the virtual screen is clipped to its edges there (the game's
	// scissor, within the picture), as the game's viewport and scissor clipped
	// it on its own screen: what lay outside would otherwise show around the
	// panel. Draws of it are batched apart and enable the planes (PanelClip).
	// A vertex placed on the screen in the current walk:
	bool onPanel(const SPVertex & _vertex) const;
	// Before each draw's state update: the planes for the current eye and
	// scissor. A change marks the state changed, so the shader gets them.
	void updatePanelClip();
	// The planes, for the combiner shaders: dot(plane, position) >= 0 inside,
	// with the position in N64 pixels of the picture (homogeneous, Y down).
	const f32 * panelClipPlanes() const { return &m_clipPlanes[0][0]; }

	// At the start of a game frame: what the frame that ended drew.
	FrameStats takeFrameStats();

	// Backgrounds that fill the view (the Fill, Stretch, Sphere and Tile modes,
	// see VRBackground) are drawn first in the game's picture, where the game drew
	// them, and warped into the eye's view once complete: at the walk's first
	// 3D in the picture, or before the walk leaves the picture (its color
	// image changes, the walk ends), which call this.
	void finishBackground();

	// The walk starts a picture of a new game frame (its first draw into the
	// picture since the frame was locked): nothing of it is 3D yet. A game can
	// draw its next frame before the last one is shown (Mario Kart 64, triple
	// buffered, during a race), so this is not always at the frame lock.
	void beginPicture();
	// Game frames drawn before the last was shown, since the last call
	u32 takeFramesAhead() { const u32 count = m_framesAhead; m_framesAhead = 0; return count; }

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
		f32 B = 0;             // depth offset, z = -A w + k B (see _finishedProjection)
		bool precise = false;  // read from rows 0..2 large enough for their fixed point precision
	};
	struct EyeTransform
	{
		f32 r[3][3];
		f32 tau[3];
		f32 ax, bx, ay, by;
	};

	void _processVertices(SPVertex * _vertices, u32 _count, const SPVertex * _billboardAnchor);
	void _measure(f32 _w);
	f32 _percentile(f32 _fraction) const;
	void _screenVertices(SPVertex * _vertices, u32 _count, bool _orthographic, bool _linearOnly);
	void _immersiveVertices(SPVertex * _vertices, u32 _count, bool _orthographic, const SPVertex * _billboardAnchor);
	void _sceneVertices(SPVertex * _vertices, u32 _count, const GameProjection & _projection, bool _linearOnly);
	void _flatVertices(SPVertex * _vertices, u32 _count, u8 _place, bool _offsets);
	// _direct: at infinity from the eye even while a background is drawn in
	// the picture first (a backdrop)
	bool _flatMap(u8 _place, f32 _map[3][3], bool _direct = false);
	void _updateMatrix();
	void _finishedProjection(const f32 _m[4][4], GameProjection & _p) const;
	static bool _sameCamera(const GameProjection & _a, const GameProjection & _b, f32 _lens, f32 _depth);
	void _updateEyeTransform();
	void _countCamera(u32 _count);
	void _countDepth(u32 _count);
	void _takeReferences();
	RectPlacement _placeRect(RectVertex * _vertices, u32 _count, const f32 * _fillColor, bool _textured,
		const f32 * _period);
	// A texture rectangle drawn now is a sprite in the scene: its game clip
	// depth w, from its prim depth (see above)
	bool _spriteDepth(f32 & _w) const;
	// A point of the picture (game NDC) at game clip depth _w, as the scene's
	// camera _p saw it, from the eye: eye clip space (x, y, w; Y up)
	void _sceneToEye(const GameProjection & _p, f32 _ndcX, f32 _ndcY, f32 _w, f32 & _x, f32 & _y, f32 & _eyeW) const;
	// Game clip position (x, y, w) to the full picture's clip position, as
	// the game's viewport put it there: whole view placement of draws in any viewport.
	void _wholeViewMap(f32 _map[3][3]) const;
	bool _perspectiveSeen() const { return m_perspectiveSeen[static_cast<u32>(m_eye)]; }
	// The eye's view of a point at infinity in game direction (_ndcX, _ndcY), or
	// of a pixel of the picture on the virtual screen: eye clip space (x, y, w).
	bool _infinityToEye(f32 _ndcX, f32 _ndcY, f32 & _x, f32 & _y, f32 & _w);
	void _screenToEye(f32 _px, f32 _py, f32 & _x, f32 & _y, f32 & _w);
	void _panelClip(f32 _planes[4][4]) const;
	f32 _pictureHeight() const;
	bool _isInsetViewport() const;
	// Backgrounds go into the picture first (see finishBackground)
	bool _pictureBackground() const;
	// _period: see placeRect (null: none)
	void _addBackground(const f32 _bounds[4], const f32 * _period = nullptr);
	void _warpBackground();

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
	// Flat geometry drawn before any perspective geometry of the frame (in this
	// eye's walks) is a background and goes to infinity; drawn after, an overlay.
	bool m_perspectiveSeen[3] = {};   // by Eye
	bool m_perspectiveSinceTake = false;
	// Game cameras of the frame as read from precise matrices, by vertex count:
	// the one most is drawn with films the scene (see _finishedProjection).
	struct CameraCount { GameProjection projection; u32 vertices; };
	static constexpr u32 MaxCameras = 8;
	CameraCount m_cameras[MaxCameras] = {};
	u32 m_cameraCount = 0;
	// Depth offsets B as read, by vertex count: per camera (A), the one most
	// geometry has is the camera's own, that of unscaled objects. A finished
	// matrix's B holds its object's scale (B = (m32 + A m33) / k, k read from
	// the scaled rows): one read from a projection of its own is the camera's,
	// however many vertices the objects have (Rayman 2 draws its level with a
	// projection and its objects finished).
	struct DepthCount { f32 A, B, k; u32 vertices; bool finished; };
	static constexpr u32 MaxDepthCounts = 32;
	DepthCount m_depthCounts[MaxDepthCounts] = {};
	u32 m_depthCountSize = 0;
	// With the k read with that B: k B is the depth offset in clip units
	struct DepthReference { f32 A, B, k; };
	static constexpr u32 MaxDepthReferences = 4;
	DepthReference m_depthReferences[MaxDepthReferences] = {};
	u32 m_depthReferenceCount = 0;
	// From the last frame with 3D: the scene's camera, with its depth offset
	GameProjection m_reference;
	bool m_finishedMatrix = false;   // the current matrix came finished (no projection of its own)
	GameProjection m_read;           // the current matrix as read, for the counts

	bool m_negatedY = false;          // see setNegatedY
	// The combined matrix the cached analysis belongs to (with Y negated if so).
	f32 m_matrix[4][4] = {};
	bool m_matrixValid = false;
	bool m_orthographic = false;
	GameProjection m_projection;      // of the current matrix
	GameProjection m_lastProjection;  // last valid one, for skies
	f32 m_flipY = 1.0f;               // -1 when the game's viewport flips Y
	EyeTransform m_eyeTransform{};
	bool m_eyeTransformValid = false;
	// A background drawn in the picture, to warp (see finishBackground)
	bool m_backgroundPending = false;
	u32 m_framesAhead = 0;
	bool m_backgroundWarped[3] = {};   // by Eye, in this frame: later backgrounds go to infinity directly
	f32 m_backgroundBounds[4] = {};    // N64 pixels of the picture: x0, y0, x1, y1
	f32 m_backgroundViewport[4] = {};  // the game's viewport then: vscale x, y, vtrans x, y
	f32 m_backgroundPicture[2] = {};   // the picture's size, N64 pixels
	f32 m_backgroundPeriod[2] = {};    // N64 pixels its picture repeats over, across and down (0: it does not)
	u32 m_backgroundAddress = 0;       // its color image
	f32 m_sceneRectDepth = 0.0f;       // see sceneRectDepth
	// Virtual screen clip planes last given to the shaders (left, right, top, bottom)
	f32 m_clipPlanes[4][4] = { { 0, 0, 0, 1 }, { 0, 0, 0, 1 }, { 0, 0, 0, 1 }, { 0, 0, 0, 1 } };

	u32 m_countPerspective = 0;
	u32 m_countFlat = 0;
	u32 m_countUntouched = 0;
};

// Around a draw: clips it to the virtual screen's edges when _panel is set and
// the draw goes to an immersive picture (see Stereo::onPanel).
class PanelClip
{
public:
	explicit PanelClip(bool _panel);
	~PanelClip();
	PanelClip(const PanelClip &) = delete;
	PanelClip & operator=(const PanelClip &) = delete;

private:
	bool m_enabled = false;
};

} // namespace vr
