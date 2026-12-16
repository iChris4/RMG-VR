#include "VRStereo.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "3DMath.h"
#include "Config.h"
#include "FrameBuffer.h"
#include "gDP.h"
#include "gSP.h"
#include "Graphics/Context.h"
#include "Graphics/Parameters.h"
#include "Graphics/ShaderProgram.h"
#include "GraphicsDrawer.h"
#include "RSP.h"
#include "Log.h"
#include "VI.h"
#include "VR/VRAgent.h"
#include "VR/VRBackground.h"
#include "VR/VRElements.h"
#include "VR/VRPresenter.h"

namespace vr {

Stereo & Stereo::get()
{
	static Stereo stereo;
	return stereo;
}

static
bool _isOrthographic(const f32 _m[4][4])
{
	// Row vectors: w reads column 3. An orthographic matrix gives every vertex the same w.
	return std::fabs(_m[0][3]) < 1e-6f && std::fabs(_m[1][3]) < 1e-6f && std::fabs(_m[2][3]) < 1e-6f;
}

// ------------------------------------------------------------ convergence

void Stereo::_measure(f32 _w)
{
	int bin = static_cast<int>((std::log2(_w) + 8.0f) * 2.0f);
	bin = std::max(0, std::min(Bins - 1, bin));
	++m_histogram[bin];
	++m_measured;
}

f32 Stereo::_percentile(f32 _fraction) const
{
	const u32 target = static_cast<u32>(m_measured * _fraction);
	u32 sum = 0;
	for (int bin = 0; bin < Bins; ++bin) {
		sum += m_histogram[bin];
		if (sum > target)
			return (bin + 0.5f) * 0.5f - 8.0f;
	}
	return (Bins - 0.5f) * 0.5f - 8.0f;
}

f32 Stereo::convergence() const
{
	return m_fixedConvergence > 0.0f ? m_fixedConvergence : m_autoConvergence;
}

// --------------------------------------------------------------- per list

void Stereo::beginDisplayList(StereoMode _mode, f32 _separation, f32 _convergence, const ImmersiveSetup * _immersive,
	bool _track)
{
	if (_mode == StereoMode::Immersive && _immersive == nullptr)
		_mode = StereoMode::Off;
	m_mode = _mode;
	m_tracking = _track;
	m_separation = std::fabs(_separation);
	m_fixedConvergence = _convergence;
	if (_immersive != nullptr)
		m_immersive = *_immersive;
	m_matrixValid = false;
	m_eyeTransformValid = false;

	// Automatic convergence. The scale of w is whatever each game chose for its
	// world, so convergence goes to the near edge of the last walked scene (the
	// 10th percentile of w): nearly everything then lies behind the screen plane,
	// like looking through a window. Smoothed in log space so a sudden near
	// object does not make the depth pump.
	if (m_measured >= 32) {
		const f32 nearEdge = _percentile(0.1f);
		m_autoLogConvergence = m_haveAutoConvergence
			? m_autoLogConvergence + (nearEdge - m_autoLogConvergence) * 0.1f
			: nearEdge;
		m_haveAutoConvergence = true;
		m_autoConvergence = std::exp2(m_autoLogConvergence);
	}
	std::memset(m_histogram, 0, sizeof(m_histogram));
	m_measured = 0;
}

void Stereo::setEye(Eye _eye)
{
	m_eye = _eye;
	m_eyeTransformValid = false;
	m_backgroundPending = false;
	// The shader viewport and the scissor depend on the kind of walk
	gSP.changed |= CHANGED_VIEWPORT;
	gDP.changed |= CHANGED_SCISSOR;
	Agent::get().walkStarted(_eye);
}

// --------------------------------------------------------------- analysis

// Reads the game's projection back from a perspective matrix (row vectors,
// clip = v * M). With c0..c3 its columns over rows 0..2:
//   n2 = c3.c3, k = sqrt(n2), ox = -(c0.c3)/n2, oy = -(c1.c3)/n2, A = -(c2.c3)/n2,
//   sx = |c0 + ox c3| / k, sy = |c1 + oy c3| / k.
// Only dot products are used, so a rigid camera transform in front of the
// projection (games that put their view matrix in the projection) changes
// nothing. The z column must be parallel to the w column.
static
bool _analyse(const f32 _m[4][4], f32 & _sx, f32 & _sy, f32 & _ox, f32 & _oy, f32 & _k, f32 & _A)
{
	f32 c[4][3];
	for (int col = 0; col < 4; ++col)
		for (int row = 0; row < 3; ++row)
			c[col][row] = _m[row][col];

	auto dot = [](const f32 * _a, const f32 * _b) { return _a[0] * _b[0] + _a[1] * _b[1] + _a[2] * _b[2]; };
	const f32 n2 = dot(c[3], c[3]);
	if (!(n2 > 1e-12f))
		return false;
	const f32 k = std::sqrt(n2);
	const f32 ox = -dot(c[0], c[3]) / n2;
	const f32 oy = -dot(c[1], c[3]) / n2;
	const f32 A = -dot(c[2], c[3]) / n2;
	f32 ex[3], ey[3], ez[3];
	for (int i = 0; i < 3; ++i) {
		ex[i] = c[0][i] + ox * c[3][i];
		ey[i] = c[1][i] + oy * c[3][i];
		ez[i] = c[2][i] + A * c[3][i];
	}
	const f32 sx = std::sqrt(dot(ex, ex)) / k;
	const f32 sy = std::sqrt(dot(ey, ey)) / k;
	if (!(sx > 1e-6f) || !(sy > 1e-6f) || !std::isfinite(sx) || !std::isfinite(sy))
		return false;
	// Depth must depend on the distance along the view axis only
	if (std::sqrt(dot(ez, ez)) > 1e-3f * std::sqrt(dot(c[2], c[2])) + 1e-9f)
		return false;

	_sx = sx; _sy = sy; _ox = ox; _oy = oy; _k = k; _A = A;
	return true;
}

// Matrices are s15.16 fixed point: rows 0..2 whose w column is shorter than
// this are read with an error above about 0.1%.
static constexpr f32 PreciseScale = 0.02f;

void Stereo::_updateMatrix()
{
	// The game's matrices, giving its clip position: with Y negated for
	// vertices the microcode negates (see setNegatedY)
	f32 combined[4][4];
	f32 projection[4][4];
	std::memcpy(combined, gSP.matrix.combined, sizeof(combined));
	std::memcpy(projection, gSP.matrix.projection, sizeof(projection));
	if (m_negatedY) {
		for (int i = 0; i < 4; ++i) {
			combined[i][1] = -combined[i][1];
			projection[i][1] = -projection[i][1];
		}
	}
	if (m_matrixValid && std::memcmp(m_matrix, combined, sizeof(m_matrix)) == 0)
		return;
	std::memcpy(m_matrix, combined, sizeof(m_matrix));
	m_matrixValid = true;
	m_eyeTransformValid = false;
	m_orthographic = _isOrthographic(combined);
	m_projection = GameProjection();
	m_read = GameProjection();
	// Read in screen mode too: the game camera decides when to go immersive
	if (m_mode == StereoMode::Off || m_orthographic)
		return;

	// Measure on the projection matrix when the combined one is modelview x
	// projection: objects scaled in their modelview then cannot distort it.
	// Microcodes that install a finished matrix are measured on that.
	const f32 (*source)[4] = combined;
	if (!_isOrthographic(projection)) {
		f32 product[4][4];
		MultMatrix(projection, gSP.matrix.modelView[gSP.matrix.modelViewi], product);
		bool same = true;
		for (int i = 0; i < 4 && same; ++i)
			for (int j = 0; j < 4 && same; ++j)
				same = std::fabs(product[i][j] - combined[i][j]) <= 1e-4f * (std::fabs(product[i][j]) + 1.0f);
		if (same)
			source = projection;
	}
	m_finishedMatrix = source == combined;

	GameProjection & read = m_read;
	read.valid = _analyse(source, read.sx, read.sy, read.ox, read.oy, read.k, read.A);
	if (read.valid) {
		read.B = (source[3][2] + read.A * source[3][3]) / read.k;
		read.precise = read.k >= PreciseScale && std::isfinite(read.B) && read.B != 0.0f;
	}
	m_projection = read;
	if (m_finishedMatrix)
		_finishedProjection(source, m_projection);
	// Trace: the matrix as read and as used
	if (Presenter::get().tracing() && m_eye == Eye::Left)
		Presenter::get().trace("   matrix%s: read %s%s sx %.3f sy %.3f A %.4f k %.4f B %.1f -> %s sx %.3f sy %.3f k %.4f",
			m_finishedMatrix ? " finished" : "", read.valid ? "ok" : "FAILED", read.precise ? " precise" : "",
			read.sx, read.sy, read.A, read.k, read.B, m_projection.valid ? "ok" : "none", m_projection.sx,
			m_projection.sy, m_projection.k);

	if (m_projection.valid) {
		m_lastProjection = m_projection;
	} else if (m_mode == StereoMode::Immersive) {
		static u32 failures = 0;
		if (failures++ < 5)
			LOG(LOG_WARNING, "VR: a perspective matrix could not be read back; drawn from the game camera");
	}
}

// Same lens (sx, sy relative, ox, oy absolute, within _lens) and depth range
// (A, relative within _depth).
bool Stereo::_sameCamera(const GameProjection & _a, const GameProjection & _b, f32 _lens, f32 _depth)
{
	return std::fabs(_a.sx - _b.sx) <= _lens * _b.sx && std::fabs(_a.sy - _b.sy) <= _lens * _b.sy &&
		std::fabs(_a.ox - _b.ox) <= _lens && std::fabs(_a.oy - _b.oy) <= _lens &&
		std::fabs(_a.A - _b.A) <= _depth * std::fabs(_b.A) + 1e-6f;
}

// A finished matrix, model x view x projection worked out by the game (DKR,
// Rayman 2), holds the object's own size and shape in its rows 0..2 as well.
// - Read alone, its camera is off by the object's squash and stretch, and by
//   the fixed point precision when those rows are tiny (Rayman 2 scales them by
//   about 1/1000). The scene's camera is used when the read is imprecise or
//   close to it.
// - k, which scales the eye's offset into clip units, holds the object's size:
//   each part of a kart would move by its own amount as the head moves. Row 3,
//   where the model's origin lands, is precise and has the clip scale only:
//   z = -A w + k B there, B the camera's depth offset, the one most of the
//   scene is drawn with (unscaled: the track, the level).
void Stereo::_finishedProjection(const f32 _m[4][4], GameProjection & _p) const
{
	const GameProjection & ref = m_reference;
	f32 B = 0.0f;
	if (ref.valid && (!_p.valid || !_p.precise || _sameCamera(_p, ref, 0.2f, 0.01f))) {
		const f32 k = _p.valid ? _p.k : ref.k;
		_p = ref;
		_p.k = k;
		B = ref.B;
	} else if (_p.valid) {
		for (u32 i = 0; i < m_depthReferenceCount; ++i) {
			if (std::fabs(_p.A - m_depthReferences[i].A) <= 1e-3f * std::fabs(m_depthReferences[i].A) + 1e-6f) {
				B = m_depthReferences[i].B;
				break;
			}
		}
	}
	if (!_p.valid || B == 0.0f)
		return;
	const f32 k = (_m[3][2] + _p.A * _m[3][3]) / B;
	if (std::isfinite(k) && k > 0.0f)
		_p.k = k;
}

// Cameras of the frame by vertex count, as read from precise matrices.
void Stereo::_countCamera(u32 _count)
{
	const GameProjection & read = m_read;
	if (!read.valid || !read.precise)
		return;
	_countDepth(_count);
	for (u32 i = 0; i < m_cameraCount; ++i) {
		if (_sameCamera(read, m_cameras[i].projection, 0.005f, 1e-3f)) {
			m_cameras[i].vertices += _count;
			return;
		}
	}
	if (m_cameraCount < MaxCameras)
		m_cameras[m_cameraCount++] = { read, _count };
}

void Stereo::_countDepth(u32 _count)
{
	const f32 A = m_read.A, B = m_read.B;
	for (u32 i = 0; i < m_depthCountSize; ++i) {
		DepthCount & entry = m_depthCounts[i];
		if (entry.finished == m_finishedMatrix && std::fabs(entry.A - A) <= 1e-3f * std::fabs(A) + 1e-6f &&
			std::fabs(entry.B - B) <= 0.01f * std::fabs(B)) {
			entry.vertices += _count;
			return;
		}
	}
	if (m_depthCountSize < MaxDepthCounts)
		m_depthCounts[m_depthCountSize++] = { A, B, m_read.k, _count, m_finishedMatrix };
}

// After a frame with 3D: each camera's depth offset, the B most vertices were
// drawn with (from a projection of its own when there is one), and the
// scene's camera, the one most was drawn with.
void Stereo::_takeReferences()
{
	m_depthReferenceCount = 0;
	for (u32 i = 0; i < m_depthCountSize; ++i) {
		const DepthCount & entry = m_depthCounts[i];
		bool best = true;
		for (u32 j = 0; j < m_depthCountSize && best; ++j) {
			const DepthCount & other = m_depthCounts[j];
			if (j != i && std::fabs(other.A - entry.A) <= 1e-3f * std::fabs(entry.A) + 1e-6f &&
				((entry.finished && !other.finished) ||
				 (entry.finished == other.finished &&
				  (other.vertices > entry.vertices || (other.vertices == entry.vertices && j < i)))))
				best = false;
		}
		if (best && m_depthReferenceCount < MaxDepthReferences)
			m_depthReferences[m_depthReferenceCount++] = { entry.A, entry.B, entry.k };
	}

	u32 most = 0;
	for (u32 i = 0; i < m_cameraCount; ++i) {
		if (m_cameras[i].vertices > most) {
			most = m_cameras[i].vertices;
			m_reference = m_cameras[i].projection;
		}
	}
	m_reference.B = 0.0f;
	for (u32 i = 0; i < m_depthReferenceCount; ++i) {
		if (std::fabs(m_reference.A - m_depthReferences[i].A) <= 1e-3f * std::fabs(m_reference.A) + 1e-6f) {
			// the camera read first may be a finished matrix's, its k scaled
			// by its object: k B stays the scene's depth offset
			m_reference.B = m_depthReferences[i].B;
			m_reference.k = m_depthReferences[i].k;
			break;
		}
	}
}

FrameStats Stereo::takeFrameStats()
{
	FrameStats stats;
	stats.perspective = m_perspectiveSinceTake;
	if (m_cameraCount > 0) {
		_takeReferences();
		stats.cameraFovY = 2.0f * std::atan(1.0f / m_reference.sy) * 57.29578f;
	}
	m_perspectiveSinceTake = false;
	m_cameraCount = 0;
	m_depthCountSize = 0;
	for (bool & seen : m_perspectiveSeen)
		seen = false;
	for (bool & warped : m_backgroundWarped)
		warped = false;
	return stats;
}

// The eye transform for the current matrix: q = d * R + tau, with d the scaled
// view-space position (u, v, -w) of a vertex, R the eye's rotation and
// tau = -(k * UnitsPerMeter) * (e * R) its position e in game clip units.
// Then, with t the tangents of the eye's field of view,
//   x' = ax q.x + bx q.z,  y' = ay q.y + by q.z,  w' = -q.z
//   ax = 2 / (tR - tL), bx = (tR + tL) / (tR - tL), likewise ay, by.
void Stereo::_updateEyeTransform()
{
	m_eyeTransformValid = true;
	const EyeView & eye = m_immersive.eyes[m_eye == Eye::Left ? 0 : 1];
	const GameProjection & p = m_projection.valid ? m_projection : m_lastProjection;
	EyeTransform & t = m_eyeTransform;

	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			t.r[i][j] = eye.rotation[i][j];
	const f32 scale = p.k * m_immersive.unitsPerMeter;
	for (int j = 0; j < 3; ++j)
		t.tau[j] = -scale * (eye.position[0] * t.r[0][j] + eye.position[1] * t.r[1][j] + eye.position[2] * t.r[2][j]);

	const f32 width = eye.tanRight - eye.tanLeft;
	const f32 height = eye.tanUp - eye.tanDown;
	t.ax = 2.0f / width;
	t.bx = (eye.tanRight + eye.tanLeft) / width;
	t.ay = 2.0f / height;
	t.by = (eye.tanUp + eye.tanDown) / height;

	// The shader maps NDC onto the whole picture with the game's sign of Y
	m_flipY = gSP.viewport.vscale[1] < 0.0f ? -1.0f : 1.0f;
}

// --------------------------------------------------------------- vertices

// The color image is a picture that is shown: screen sized, not the depth image.
static
bool _isMainPicture()
{
	return gDP.colorImage.address != gDP.depthImageAddress &&
		gDP.colorImage.width >= VI.width * 98 / 100;
}

bool Stereo::isImmersiveTarget() const
{
	return isImmersiveWalk() && _isMainPicture();
}

bool Stereo::drawsGameDepth() const
{
	return isImmersiveWalk() && config.frameBufferEmulation.copyDepthToRDRAM == Config::cdSoftwareRender;
}

f32 Stereo::_pictureHeight() const
{
	return VI.height > 0 ? static_cast<f32>(VI.height) : static_cast<f32>(gDP.colorImage.width) * 0.75f;
}

// A viewport much smaller than the picture both ways: 3D drawn as an element
// of the 2D layer (OoT's A button), not a view of the scene. Split screens,
// halves and quarters, stay views.
bool Stereo::_isInsetViewport() const
{
	const f32 width = 2.0f * std::fabs(gSP.viewport.vscale[0]);
	const f32 height = 2.0f * std::fabs(gSP.viewport.vscale[1]);
	return width < 0.45f * static_cast<f32>(gDP.colorImage.width) && height < 0.45f * _pictureHeight();
}

void Stereo::processVertices(SPVertex * _vertices, u32 _count, const SPVertex * _billboardAnchor)
{
	if (!m_negatedY) {
		_processVertices(_vertices, _count, _billboardAnchor);
		return;
	}
	// Placed from the game's clip position, then given back with Y as it came
	for (u32 i = 0; i < _count; ++i)
		_vertices[i].y = -_vertices[i].y;
	_processVertices(_vertices, _count, _billboardAnchor);
	for (u32 i = 0; i < _count; ++i)
		_vertices[i].y = -_vertices[i].y;
}

void Stereo::_processVertices(SPVertex * _vertices, u32 _count, const SPVertex * _billboardAnchor)
{
	if (m_eye == Eye::Mono) {
		if (m_tracking && !_isOrthographic(gSP.matrix.combined) && !_isInsetViewport())
			m_perspectiveSinceTake = true;
		m_countUntouched += _count;
		return;
	}
	// Pictures drawn for use as textures keep the game camera
	const bool mainPicture = _isMainPicture();
	if (m_mode == StereoMode::Immersive && !mainPicture) {
		m_countUntouched += _count;
		return;
	}

	_updateMatrix();
	// 3D in a small viewport (OoT's A button) belongs to the 2D layer
	const bool inset = !m_orthographic && _isInsetViewport();
	if (!m_orthographic && !inset) {
		if (mainPicture) {
			// The background is complete
			if (m_backgroundPending && m_mode == StereoMode::Immersive && !_perspectiveSeen())
				_warpBackground();
			m_perspectiveSeen[static_cast<u32>(m_eye)] = true;
			m_perspectiveSinceTake = true;
			if (m_eye == Eye::Left)
				_countCamera(_count);
		}
		m_countPerspective += _count;
	} else {
		m_countFlat += _count;
	}

	// What the vertices belong to, for the element rules applied when drawn
	if (m_mode == StereoMode::Immersive) {
		const u8 kind = static_cast<u8>(m_orthographic ? ElementKind::Flat : (inset ? ElementKind::Inset : ElementKind::Scene));
		for (u32 i = 0; i < _count; ++i)
			_vertices[i].vrKind = kind;
	}

	if (m_mode == StereoMode::Immersive && inset) {
		if (Presenter::get().tracing() && m_eye == Eye::Left)
			Presenter::get().trace("   3D in a %.0fx%.0f viewport %u: on the screen", 2.0f * std::fabs(gSP.viewport.vscale[0]),
				2.0f * std::fabs(gSP.viewport.vscale[1]), _count);
		_flatVertices(_vertices, _count, place::Panel, false);
	} else if (m_mode == StereoMode::Immersive)
		_immersiveVertices(_vertices, _count, m_orthographic, _billboardAnchor);
	else
		_screenVertices(_vertices, _count, m_orthographic, _billboardAnchor != nullptr);
}

Stereo::RectPlacement Stereo::placeRect(RectVertex * _vertices, u32 _count, const f32 * _fillColor, bool _textured,
	const f32 * _period)
{
	Presenter & presenter = Presenter::get();
	if (!presenter.tracing() || m_eye != Eye::Left || _count < 4)
		return _placeRect(_vertices, _count, _fillColor, _textured, _period);

	const f32 ulx = _vertices[0].x, uly = _vertices[0].y, lrx = _vertices[3].x, lry = _vertices[3].y;
	const RectPlacement placement = _placeRect(_vertices, _count, _fillColor, _textured, _period);
	presenter.trace("   %s rect %.0f,%.0f - %.0f,%.0f in %08x%s%s: %s", _textured ? "tex" : "fill",
		ulx, uly, lrx, lry, gDP.colorImage.address, isImmersiveTarget() ? "" : " (not shown)",
		_perspectiveSeen() ? ", after 3D" : "",
		placement == RectPlacement::Hidden ? "hidden" :
		(placement == RectPlacement::Unchanged ? "whole view" :
		(placement == RectPlacement::Panel ? "on the screen" :
		(placement == RectPlacement::Scene ? "in the scene" : "at infinity"))));
	return placement;
}

Stereo::RectPlacement Stereo::_placeRect(RectVertex * _vertices, u32 _count, const f32 * _fillColor, bool _textured,
	const f32 * _period)
{
	if (!isImmersiveTarget() || _count == 0)
		return RectPlacement::Unchanged;
	// A depth clear drawn as a rect (the game's color image is the depth
	// buffer it has not declared yet, as in Super Mario 64): not 2D
	if (!_textured && gDP.otherMode.cycleType == G_CYC_FILL && gDP.fillColor.color == DepthClearColor)
		return RectPlacement::Unchanged;

	const f32 pictureWidth = static_cast<f32>(gDP.colorImage.width);
	const f32 pictureHeight = _pictureHeight();
	f32 minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
	for (u32 i = 0; i < _count; ++i) {
		minX = std::min(minX, _vertices[i].x); maxX = std::max(maxX, _vertices[i].x);
		minY = std::min(minY, _vertices[i].y); maxY = std::max(maxY, _vertices[i].y);
	}
	const bool fullWidth = maxX - minX >= pictureWidth * 0.9f;
	const bool overlay = _perspectiveSeen();

	RectPlacement automatic = overlay ? RectPlacement::Panel : RectPlacement::Infinity;
	if (fullWidth && maxY - minY >= pictureHeight * 0.9f) {
		// Clears, fades and full screen effects: over the whole view
		automatic = RectPlacement::Unchanged;
	} else if (_fillColor != nullptr && fullWidth) {
		const bool black = _fillColor[0] < 0.02f && _fillColor[1] < 0.02f && _fillColor[2] < 0.02f;
		const bool edge = minY <= 2.0f || maxY >= pictureHeight - 2.0f;
		// Letterbox bars are hidden; other full width strips are a clear done in strips
		automatic = overlay && black && edge && maxY - minY < pictureHeight * 0.25f
			? RectPlacement::Hidden : RectPlacement::Unchanged;
	}
	// A sprite in the scene (see the header)
	f32 spriteW = 0.0f;
	if (automatic == RectPlacement::Panel && _textured && _spriteDepth(spriteW))
		automatic = RectPlacement::Scene;

	// The element's rule comes first
	const f32 bounds[4] = { minX, minY, maxX, maxY };
	const Placement automaticPlacement = automatic == RectPlacement::Panel ? Placement::Screen
		: (automatic == RectPlacement::Infinity ? Placement::Background
		: (automatic == RectPlacement::Hidden ? Placement::Hidden
		: (automatic == RectPlacement::Scene ? Placement::Scene : Placement::WholeView)));
	RectPlacement placement = automatic;
	bool backdrop = false;
	switch (Elements::get().draw(_textured ? ElementKind::TexRect : ElementKind::FillRect, overlay, m_eye == Eye::Left,
		automaticPlacement, bounds, _count)) {
	case Placement::Screen: placement = RectPlacement::Panel; break;
	case Placement::Background: placement = RectPlacement::Infinity; break;
	case Placement::Backdrop: placement = RectPlacement::Infinity; backdrop = true; break;
	case Placement::WholeView: placement = RectPlacement::Unchanged; break;
	case Placement::Hidden: placement = RectPlacement::Hidden; break;
	default: break;
	}
	if (placement != RectPlacement::Panel && placement != RectPlacement::Infinity && placement != RectPlacement::Scene)
		return placement;
	if (placement == RectPlacement::Infinity && !backdrop && _pictureBackground()) {
		// In the picture first, where the game drew it. Black strips at its
		// edges (Paper Mario's border) are not part of the background: the
		// eye sees past them.
		const bool black = _fillColor != nullptr && _fillColor[0] < 0.02f && _fillColor[1] < 0.02f && _fillColor[2] < 0.02f;
		const bool border = black &&
			((maxX - minX < pictureWidth * 0.25f && (minX <= 2.0f || maxX >= pictureWidth - 2.0f)) ||
			(maxY - minY < pictureHeight * 0.25f && (minY <= 2.0f || maxY >= pictureHeight - 2.0f)));
		if (!border)
			_addBackground(bounds, _textured ? _period : nullptr);
		return RectPlacement::Unchanged;
	}

	const f32 * vscale = gSP.viewport.vscale;
	const f32 * vtrans = gSP.viewport.vtrans;
	const bool onPanel = placement == RectPlacement::Panel;
	if (!onPanel && (std::fabs(vscale[0]) < 1e-3f || std::fabs(vscale[1]) < 1e-3f || !m_lastProjection.valid))
		return RectPlacement::Unchanged;

	// Eye clip space to the picture's pixels, homogeneous (the rect shader
	// takes pixels): Y down
	const f32 halfWidth = pictureWidth * 0.5f;
	const f32 halfHeight = pictureHeight * 0.5f;
	if (placement == RectPlacement::Scene) {
		// Depth as the scene's from the eye, z = -A w + k B; the depth image
		// holds z/w through the viewport, as prim depth is given
		const GameProjection & p = m_reference;
		for (u32 i = 0; i < _count; ++i) {
			RectVertex & vtx = _vertices[i];
			f32 x, y, w;
			_sceneToEye(p, (vtx.x - vtrans[0]) / vscale[0], (vtrans[1] - vtx.y) / vscale[1], spriteW, x, y, w);
			vtx.x = halfWidth * (w + x);
			vtx.y = halfHeight * (w - y);
			vtx.z = -p.A * w + p.k * p.B;
			vtx.w = w;
		}
		// One depth for the whole sprite, its centre's: the shaders take prim
		// depth as the fragment's
		f32 x, y, w;
		_sceneToEye(p, ((minX + maxX) * 0.5f - vtrans[0]) / vscale[0], (vtrans[1] - (minY + maxY) * 0.5f) / vscale[1],
			spriteW, x, y, w);
		const f32 depthScale = RSP.LLE ? 0.5f : gSP.viewport.vscale[2];
		const f32 depthTrans = RSP.LLE ? 0.5f : gSP.viewport.vtrans[2];
		const f32 ndcZ = w > 0.0f ? -p.A + p.k * p.B / w : 1.0f;
		m_sceneRectDepth = std::min(1.0f, std::max(0.0f, ndcZ * depthScale + depthTrans));
		return placement;
	}
	for (u32 i = 0; i < _count; ++i) {
		RectVertex & vtx = _vertices[i];
		f32 x, y, w;
		if (onPanel)
			_screenToEye(vtx.x, vtx.y, x, y, w);
		else
			_infinityToEye((vtx.x - vtrans[0]) / vscale[0], (vtrans[1] - vtx.y) / vscale[1], x, y, w);
		const f32 z = vtx.w != 0.0f ? vtx.z / vtx.w : vtx.z;
		vtx.x = halfWidth * (w + x);
		vtx.y = halfHeight * (w - y);
		vtx.z = z * w;
		vtx.w = w;
	}
	return placement;
}

bool Stereo::_spriteDepth(f32 & _w) const
{
	// Prim depth, tested against the scene's (1 and 2 cycle modes have depth)
	if (gDP.otherMode.depthSource != G_ZS_PRIM || gDP.otherMode.depthCompare == 0 ||
		gDP.otherMode.cycleType > G_CYC_2CYCLE)
		return false;
	// The scene's camera with its depth offset, from the last frame with 3D
	const GameProjection & p = m_reference;
	if (!p.valid || p.B == 0.0f)
		return false;
	const f32 depthScale = RSP.LLE ? 0.5f : gSP.viewport.vscale[2];
	const f32 depthTrans = RSP.LLE ? 0.5f : gSP.viewport.vtrans[2];
	if (!(std::fabs(depthScale) > 1e-6f))
		return false;
	// At the near plane it is in front of everything: 2D drawn that way
	if (gDP.primDepth.z <= depthTrans - std::fabs(depthScale) + 1.0f / 1024.0f)
		return false;
	const f32 ndcZ = (gDP.primDepth.z - depthTrans) / depthScale;
	const f32 w = p.k * p.B / (ndcZ + p.A);
	if (!std::isfinite(w) || !(w > 0.0f))
		return false;
	_w = w;
	return true;
}

// As _sceneVertices does for a vertex at game clip position (ndc w, w), with
// the eye transform of _p (its k scales the eye's offset into clip units)
void Stereo::_sceneToEye(const GameProjection & _p, f32 _ndcX, f32 _ndcY, f32 _w, f32 & _x, f32 & _y,
	f32 & _eyeW) const
{
	const EyeView & eye = m_immersive.eyes[m_eye == Eye::Left ? 0 : 1];
	const f32 flipY = gSP.viewport.vscale[1] < 0.0f ? -1.0f : 1.0f;
	const f32 d[3] = { (_ndcX + _p.ox) * _w / _p.sx, flipY * (_ndcY + _p.oy) * _w / _p.sy, -_w };
	const f32 scale = _p.k * m_immersive.unitsPerMeter;
	f32 q[3];
	for (int j = 0; j < 3; ++j) {
		const f32 tau = -scale * (eye.position[0] * eye.rotation[0][j] + eye.position[1] * eye.rotation[1][j] +
			eye.position[2] * eye.rotation[2][j]);
		q[j] = d[0] * eye.rotation[0][j] + d[1] * eye.rotation[1][j] + d[2] * eye.rotation[2][j] + tau;
	}
	const f32 width = eye.tanRight - eye.tanLeft;
	const f32 height = eye.tanUp - eye.tanDown;
	_eyeW = -q[2];
	_x = 2.0f / width * q[0] + (eye.tanRight + eye.tanLeft) / width * q[2];
	_y = 2.0f / height * q[1] + (eye.tanUp + eye.tanDown) / height * q[2];
}

// ----------------------------------------------------------- element rules

static std::vector<SPVertex> s_placed;   // triangles placed again (placeTriangles)

bool Stereo::placeTriangles(SPVertex * _vertices, u32 _vertexCount, const u16 * _elements, u32 _elementCount,
	SPVertex *& _out, bool & _panel)
{
	_out = _vertices;
	if (!isImmersiveTarget() || _elementCount == 0 || _vertexCount == 0)
		return true;
	auto index = [_elements](u32 _i) -> u32 { return _elements != nullptr ? _elements[_i] : _i; };
	const SPVertex & first = _vertices[index(0)];
	const ElementKind kind = static_cast<ElementKind>(first.vrKind);
	if (kind == ElementKind::None)
		return true;

	// Where the game drew it, in N64 pixels of the picture
	const f32 * vscale = gSP.viewport.vscale;
	const f32 * vtrans = gSP.viewport.vtrans;
	f32 bounds[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
	for (u32 i = 0; i < _elementCount; ++i) {
		const SPVertex & vtx = _vertices[index(i)];
		const f32 w = vtx.vrClip[3];
		if (!(w > 0.0f))
			continue;
		const f32 px = vtx.vrClip[0] / w * vscale[0] + vtrans[0];
		const f32 py = -vtx.vrClip[1] / w * vscale[1] + vtrans[1];
		bounds[0] = std::min(bounds[0], px); bounds[2] = std::max(bounds[2], px);
		bounds[1] = std::min(bounds[1], py); bounds[3] = std::max(bounds[3], py);
	}

	Placement automatic = Placement::WholeView;
	switch (first.vrPlace) {
	case place::Panel: automatic = Placement::Screen; break;
	case place::Infinity: automatic = Placement::Background; break;
	case place::WholeView: automatic = Placement::WholeView; break;
	default: automatic = kind == ElementKind::Scene ? Placement::Scene : Placement::WholeView; break;
	}
	const Placement rule = Elements::get().draw(kind, _perspectiveSeen(), m_eye == Eye::Left, automatic, bounds, _elementCount);
	if ((rule == Placement::Background || (rule == Placement::Auto && automatic == Placement::Background)) &&
		_pictureBackground())
		_addBackground(bounds);
	if (rule == Placement::Auto || rule == automatic)
		return true;
	if (rule == Placement::Hidden)
		return false;

	// Placed again from the game's positions: all three placements are
	// linear maps of the game's clip position (see _flatMap). A backdrop is
	// at infinity from the eye, not in the picture a background is drawn in
	// first: those placed there automatically are placed again too.
	const bool backdrop = rule == Placement::Backdrop;
	u8 target = rule == Placement::Screen ? place::Panel :
		(rule == Placement::Background || backdrop ? place::Infinity : place::WholeView);
	f32 m[3][3];
	if (target == place::Infinity && !_flatMap(target, m, backdrop))
		target = place::WholeView;   // no scene seen yet: where the game drew it
	if (target == place::Panel)
		_flatMap(target, m);
	if (target == place::WholeView)
		_wholeViewMap(m);
	s_placed.assign(_vertices, _vertices + _vertexCount);
	for (u32 i = 0; i < _elementCount; ++i) {
		SPVertex & vtx = s_placed[index(i)];
		if (vtx.vrKind == 0 || (vtx.vrPlace == target && !backdrop) || vtx.modify != 0)
			continue;
		const f32 x = vtx.vrClip[0], y = vtx.vrClip[1], z = vtx.vrClip[2], w = vtx.vrClip[3];
		const f32 x2 = x * m[0][0] + y * m[1][0] + w * m[2][0];
		const f32 y2 = x * m[0][1] + y * m[1][1] + w * m[2][1];
		const f32 w2 = x * m[0][2] + y * m[1][2] + w * m[2][2];
		vtx.z = w != 0.0f ? z / w * w2 : z * m[2][2];
		vtx.x = x2;
		vtx.y = m_flipY * y2;
		vtx.w = w2;
		vtx.vrPlace = target;
		vtx.clip = 0;
		if (vtx.x > vtx.w) vtx.clip |= CLIP_POSX;
		if (vtx.x < -vtx.w) vtx.clip |= CLIP_NEGX;
		if (vtx.y > vtx.w) vtx.clip |= CLIP_POSY;
		if (vtx.y < -vtx.w) vtx.clip |= CLIP_NEGY;
		if (vtx.w < 0.01f) vtx.clip |= CLIP_W;
	}
	_out = s_placed.data();
	_panel = target == place::Panel;
	return true;
}

// The game's viewport, from its clip space to the full picture's (Y up, then
// flipped like the other placements):
//   x' = x 2 vs0 / W + w (2 vt0 / W - 1),  y' = y 2 vs1 / H + w (1 - 2 vt1 / H),  w' = w
void Stereo::_wholeViewMap(f32 _map[3][3]) const
{
	const f32 width = static_cast<f32>(gDP.colorImage.width);
	const f32 height = _pictureHeight();
	const f32 * vscale = gSP.viewport.vscale;
	const f32 * vtrans = gSP.viewport.vtrans;
	_map[0][0] = 2.0f * vscale[0] / width;    _map[0][1] = 0.0f;                        _map[0][2] = 0.0f;
	_map[1][0] = 0.0f;                         _map[1][1] = 2.0f * vscale[1] / height;   _map[1][2] = 0.0f;
	_map[2][0] = 2.0f * vtrans[0] / width - 1.0f; _map[2][1] = 1.0f - 2.0f * vtrans[1] / height; _map[2][2] = 1.0f;
}

// --------------------------------------------------------- panel clipping

bool Stereo::onPanel(const SPVertex & _vertex) const
{
	return _vertex.vrPlace == place::Panel && isImmersiveTarget();
}

void Stereo::updatePanelClip()
{
	if (!isImmersiveTarget())
		return;
	f32 planes[4][4];
	_panelClip(planes);
	if (std::memcmp(planes, m_clipPlanes, sizeof(planes)) != 0) {
		std::memcpy(m_clipPlanes, planes, sizeof(planes));
		// Any change runs the draw's state update, which updates the uniforms
		gDP.changed |= CHANGED_SCISSOR;
	}
}

// The planes through the eye that hold the edges of the game's scissor on the
// virtual screen. A plane n.q = 0 in the eye's view space is written for the
// position the combiner shaders end with, in N64 pixels of the picture:
//   p.x = W/2 (w + x),  p.y = H/2 (w - y)
// with (x, y, w) the eye's clip position, x = ax q.x + bx q.z, y = ay q.y +
// by q.z, w = -q.z (see _updateEyeTransform). So
//   q.x = p.x / (ax W/2) + w (bx - 1) / ax,  q.y = -p.y / (ay H/2) + w (1 + by) / ay
void Stereo::_panelClip(f32 _planes[4][4]) const
{
	const EyeView & eye = m_immersive.eyes[m_eye == Eye::Left ? 0 : 1];
	const f32 pictureWidth = static_cast<f32>(gDP.colorImage.width);
	const f32 pictureHeight = _pictureHeight();
	const f32 height = m_immersive.screenHeight;
	const f32 width = height * m_immersive.screenAspect;

	// The scissor within the picture, a quarter pixel wider so 2D that ends
	// exactly at an edge keeps its last pixels
	f32 x0 = std::max(0.0f, gDP.scissor.ulx), x1 = std::min(pictureWidth, gDP.scissor.lrx);
	f32 y0 = std::max(0.0f, gDP.scissor.uly), y1 = std::min(pictureHeight, gDP.scissor.lry);
	if (!(x1 - x0 >= 1.0f) || !(y1 - y0 >= 1.0f)) {
		x0 = 0.0f; x1 = pictureWidth;
		y0 = 0.0f; y1 = pictureHeight;
	}
	const f32 margin = 0.25f;
	x0 -= margin; x1 += margin;
	y0 -= margin; y1 += margin;

	// A pixel of the picture on the screen, in the eye's view space
	auto toEye = [&](f32 _px, f32 _py, f32 _q[3]) {
		const f32 v[3] = {
			(_px / pictureWidth - 0.5f) * width - eye.roomPosition[0],
			(0.5f - _py / pictureHeight) * height - eye.roomPosition[1],
			-m_immersive.screenDistance - eye.roomPosition[2]
		};
		for (int j = 0; j < 3; ++j)
			_q[j] = v[0] * eye.rotation[0][j] + v[1] * eye.rotation[1][j] + v[2] * eye.rotation[2][j];
	};
	f32 topLeft[3], topRight[3], bottomLeft[3], bottomRight[3], centre[3];
	toEye(x0, y0, topLeft);
	toEye(x1, y0, topRight);
	toEye(x0, y1, bottomLeft);
	toEye(x1, y1, bottomRight);
	toEye((x0 + x1) * 0.5f, (y0 + y1) * 0.5f, centre);

	const f32 tanWidth = eye.tanRight - eye.tanLeft;
	const f32 tanHeight = eye.tanUp - eye.tanDown;
	const f32 ax = 2.0f / tanWidth, bx = (eye.tanRight + eye.tanLeft) / tanWidth;
	const f32 ay = 2.0f / tanHeight, by = (eye.tanUp + eye.tanDown) / tanHeight;
	const f32 halfWidth = pictureWidth * 0.5f, halfHeight = pictureHeight * 0.5f;

	const f32 * edges[4][2] = {
		{ topLeft, bottomLeft }, { topRight, bottomRight }, { topLeft, topRight }, { bottomLeft, bottomRight }
	};
	for (int i = 0; i < 4; ++i) {
		const f32 * a = edges[i][0];
		const f32 * b = edges[i][1];
		f32 n[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
		f32 length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (n[0] * centre[0] + n[1] * centre[1] + n[2] * centre[2] < 0.0f)
			length = -length;
		if (!(std::fabs(length) > 1e-12f)) {
			// Degenerate (the eye in the screen's plane): no clipping
			_planes[i][0] = _planes[i][1] = _planes[i][2] = 0.0f;
			_planes[i][3] = 1.0f;
			continue;
		}
		for (f32 & c : n)
			c /= length;
		_planes[i][0] = n[0] / (ax * halfWidth);
		_planes[i][1] = -n[1] / (ay * halfHeight);
		_planes[i][2] = 0.0f;
		_planes[i][3] = n[0] * (bx - 1.0f) / ax + n[1] * (1.0f + by) / ay - n[2];
	}
}

PanelClip::PanelClip(bool _panel)
	: m_enabled(_panel && Stereo::get().isImmersiveTarget() && graphics::Context::ClipDistances)
{
	if (!m_enabled)
		return;
	gfxContext.enable(graphics::enable::CLIP_DISTANCE1, true);
	gfxContext.enable(graphics::enable::CLIP_DISTANCE2, true);
	gfxContext.enable(graphics::enable::CLIP_DISTANCE3, true);
	gfxContext.enable(graphics::enable::CLIP_DISTANCE4, true);
}

PanelClip::~PanelClip()
{
	if (!m_enabled)
		return;
	gfxContext.enable(graphics::enable::CLIP_DISTANCE1, false);
	gfxContext.enable(graphics::enable::CLIP_DISTANCE2, false);
	gfxContext.enable(graphics::enable::CLIP_DISTANCE3, false);
	gfxContext.enable(graphics::enable::CLIP_DISTANCE4, false);
}

void Stereo::_screenVertices(SPVertex * _vertices, u32 _count, bool _orthographic, bool _linearOnly)
{
	const f32 separation = m_eye == Eye::Left ? -m_separation : m_separation;

	if (_orthographic) {
		// No depth to follow: a background keeps the parallax at infinity, an
		// overlay stays on the screen plane like texture rectangles.
		if (_perspectiveSeen())
			return;
		for (u32 i = 0; i < _count; ++i)
			_vertices[i].x += separation * _vertices[i].w;
		return;
	}

	const bool measure = m_eye == Eye::Left && !_linearOnly;   // once per frame: the first walk
	const f32 convergence = this->convergence();
	for (u32 i = 0; i < _count; ++i) {
		SPVertex & vtx = _vertices[i];
		if (measure && vtx.w > 0.0f)
			_measure(vtx.w);
		if (convergence <= 0.0f || _linearOnly) {
			// Nothing measured yet (everything at infinity), or a billboard
			// vertex whose anchor brings the convergence term
			vtx.x += separation * vtx.w;
			continue;
		}
		// Capped to the parallax at infinity, so a convergence that suits one
		// game cannot throw the foreground of another out of the view.
		const f32 requested = separation * (vtx.w - convergence);
		const f32 limit = std::fabs(separation * vtx.w);
		vtx.x += std::max(-limit, std::min(requested, limit));
	}
}

// A point at infinity in the direction of game NDC (_ndcX, _ndcY), as the
// camera of the last scene saw it, in the eye's clip space (Y up).
bool Stereo::_infinityToEye(f32 _ndcX, f32 _ndcY, f32 & _x, f32 & _y, f32 & _w)
{
	const GameProjection & p = m_lastProjection;
	if (!p.valid)
		return false;
	if (!m_eyeTransformValid)
		_updateEyeTransform();
	const EyeTransform & t = m_eyeTransform;
	// The background modes but Black make the picture larger (as the warp does)
	const Elements & elements = Elements::get();
	const f32 scale = elements.backgroundMode() != BackgroundMode::Black ? elements.backgroundScale() : 1.0f;
	const f32 d[3] = { scale * (_ndcX + p.ox) / p.sx, scale * m_flipY * (_ndcY + p.oy) / p.sy, -1.0f };
	f32 q[3];
	for (int j = 0; j < 3; ++j)
		q[j] = d[0] * t.r[0][j] + d[1] * t.r[1][j] + d[2] * t.r[2][j];
	_w = -q[2];
	_x = t.ax * q[0] + t.bx * q[2];
	_y = t.ay * q[1] + t.by * q[2];
	return true;
}

// A pixel of the game's picture on the virtual screen, in the eye's clip
// space (Y up). The screen is in the room: the eye's position there counts,
// in metres, and the camera offset does not.
void Stereo::_screenToEye(f32 _px, f32 _py, f32 & _x, f32 & _y, f32 & _w)
{
	if (!m_eyeTransformValid)
		_updateEyeTransform();
	const EyeTransform & t = m_eyeTransform;
	const EyeView & eye = m_immersive.eyes[m_eye == Eye::Left ? 0 : 1];
	const f32 height = m_immersive.screenHeight;
	const f32 width = height * m_immersive.screenAspect;
	const f32 v[3] = {
		(_px / static_cast<f32>(gDP.colorImage.width) - 0.5f) * width - eye.roomPosition[0],
		(0.5f - _py / _pictureHeight()) * height - eye.roomPosition[1],
		-m_immersive.screenDistance - eye.roomPosition[2]
	};
	f32 q[3];
	for (int j = 0; j < 3; ++j)
		q[j] = v[0] * t.r[0][j] + v[1] * t.r[1][j] + v[2] * t.r[2][j];
	_w = -q[2];
	_x = t.ax * q[0] + t.bx * q[2];
	_y = t.ay * q[1] + t.by * q[2];
}

void Stereo::_immersiveVertices(SPVertex * _vertices, u32 _count, bool _orthographic, const SPVertex * _billboardAnchor)
{
	const bool linearOnly = _billboardAnchor != nullptr;
	if (!_orthographic) {
		if (m_projection.valid)
			_sceneVertices(_vertices, _count, m_projection, linearOnly);
		return;
	}

	// Billboard offsets: mapped the way their anchor was, so that anchor plus
	// offset lands where the game put it. An anchor in the scene (3D sprites)
	// has offsets in the scene's clip space.
	const bool anchorInBatch = linearOnly && _billboardAnchor >= _vertices && _billboardAnchor < _vertices + _count;
	if (linearOnly && !anchorInBatch) {
		const u8 anchorPlace = _billboardAnchor->vrPlace;
		if (anchorPlace == place::Panel || anchorPlace == place::Infinity) {
			_flatVertices(_vertices, _count, anchorPlace, true);
		} else if (anchorPlace == place::WholeView) {
			for (u32 i = 0; i < _count; ++i)
				_vertices[i].vrPlace = place::WholeView;
		} else if (m_lastProjection.valid) {
			_sceneVertices(_vertices, _count, m_lastProjection, true);
		}
		return;
	}

	// Positions in the game's picture, in its own viewport
	const f32 * vscale = gSP.viewport.vscale;
	const f32 * vtrans = gSP.viewport.vtrans;
	f32 minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
	for (u32 i = 0; i < _count; ++i) {
		const f32 w = _vertices[i].w != 0.0f ? _vertices[i].w : 1.0f;
		const f32 px = _vertices[i].x / w * vscale[0] + vtrans[0];
		const f32 py = -_vertices[i].y / w * vscale[1] + vtrans[1];
		minX = std::min(minX, px); maxX = std::max(maxX, px);
		minY = std::min(minY, py); maxY = std::max(maxY, py);
	}
	const bool whole = maxX - minX >= gDP.colorImage.width * 0.9f && maxY - minY >= _pictureHeight() * 0.9f;
	const bool overlay = _perspectiveSeen();
	if (Presenter::get().tracing() && m_eye == Eye::Left) {
		Presenter::get().trace("   flat %u: %.1f,%.1f - %.1f,%.1f px%s", _count, minX, minY, maxX, maxY,
			whole ? ", whole view" : (overlay ? ", on the screen" : ", at infinity"));
	}
	// Whole picture (a fade): over the whole view
	if (whole) {
		for (u32 i = 0; i < _count; ++i)
			_vertices[i].vrPlace = place::WholeView;
		return;
	}
	_flatVertices(_vertices, _count, overlay ? place::Panel : place::Infinity, false);
}

// 3D: the game camera's view, seen from the eye (see _updateEyeTransform).
// _linearOnly: billboard offsets, without the translation.
void Stereo::_sceneVertices(SPVertex * _vertices, u32 _count, const GameProjection & _projection, bool _linearOnly)
{
	const GameProjection & p = _projection;
	if (!m_eyeTransformValid)
		_updateEyeTransform();
	const EyeTransform & t = m_eyeTransform;
	const f32 translation = _linearOnly ? 0.0f : 1.0f;
	for (u32 i = 0; i < _count; ++i) {
		SPVertex & vtx = _vertices[i];
		const f32 d[3] = { (vtx.x + p.ox * vtx.w) / p.sx, m_flipY * (vtx.y + p.oy * vtx.w) / p.sy, -vtx.w };
		f32 q[3];
		for (int j = 0; j < 3; ++j)
			q[j] = d[0] * t.r[0][j] + d[1] * t.r[1][j] + d[2] * t.r[2][j] + translation * t.tau[j];
		const f32 w2 = -q[2];
		vtx.x = t.ax * q[0] + t.bx * q[2];
		vtx.y = m_flipY * (t.ay * q[1] + t.by * q[2]);
		vtx.z = vtx.z + p.A * (vtx.w - w2);
		vtx.w = w2;
	}
}

// Flat geometry on the virtual screen or at infinity. Both are linear maps of
// the game's clip position (see _flatMap), so billboard offsets (_offsets)
// map like their anchor and the sum lands right. Depth keeps the game's z/w;
// offsets, added to an anchor, scale with the depth of the picture's centre.
void Stereo::_flatVertices(SPVertex * _vertices, u32 _count, u8 _place, bool _offsets)
{
	f32 m[3][3];
	if (!_flatMap(_place, m))
		return;   // a background before any scene was seen: where the game drew it
	const f32 zScale = m[2][2];
	for (u32 i = 0; i < _count; ++i) {
		SPVertex & vtx = _vertices[i];
		const f32 x = vtx.x, y = vtx.y, w = vtx.w;
		const f32 x2 = x * m[0][0] + y * m[1][0] + w * m[2][0];
		const f32 y2 = x * m[0][1] + y * m[1][1] + w * m[2][1];
		const f32 w2 = x * m[0][2] + y * m[1][2] + w * m[2][2];
		vtx.z = (_offsets || w == 0.0f) ? vtx.z * zScale : vtx.z / w * w2;
		vtx.x = x2;
		vtx.y = m_flipY * y2;
		vtx.w = w2;
		vtx.vrPlace = _place;
	}
}

// Game NDC to the eye's clip position (x, y, w; Y up): on the virtual screen,
// at the pixel the game's viewport puts it; at infinity, in the direction the
// game camera saw there. Both are affine in NDC, so in the game's clip
// position (x, y, w) the map is linear:
//   eye = x m[0] + y m[1] + w m[2],  m[2] = f(0, 0), m[0] = f(1, 0) - f(0, 0), m[1] = f(0, 1) - f(0, 0)
bool Stereo::_flatMap(u8 _place, f32 _map[3][3], bool _direct)
{
	if (_place == place::Infinity && !_direct && _pictureBackground()) {
		// In the picture first, where the game drew it (see finishBackground)
		if (!m_eyeTransformValid)
			_updateEyeTransform();
		_wholeViewMap(_map);
		return true;
	}
	const f32 * vscale = gSP.viewport.vscale;
	const f32 * vtrans = gSP.viewport.vtrans;
	const f32 ndc[3][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.0f, 1.0f } };
	f32 f[3][3];
	for (int i = 0; i < 3; ++i) {
		if (_place == place::Panel)
			_screenToEye(ndc[i][0] * vscale[0] + vtrans[0], -ndc[i][1] * vscale[1] + vtrans[1], f[i][0], f[i][1], f[i][2]);
		else if (!_infinityToEye(ndc[i][0], ndc[i][1], f[i][0], f[i][1], f[i][2]))
			return false;
	}
	for (int j = 0; j < 3; ++j) {
		_map[2][j] = f[0][j];
		_map[0][j] = f[1][j] - f[0][j];
		_map[1][j] = f[2][j] - f[0][j];
	}
	return true;
}

// ------------------------------------------------------------- backgrounds

bool Stereo::_pictureBackground() const
{
	if (!isImmersiveTarget() || _perspectiveSeen() || m_backgroundWarped[static_cast<u32>(m_eye)])
		return false;
	const BackgroundMode mode = Elements::get().backgroundMode();
	return mode == BackgroundMode::Fill || mode == BackgroundMode::Stretch || mode == BackgroundMode::Sphere ||
		mode == BackgroundMode::Tile;
}

// A background drawn into the picture, _bounds in its N64 pixels. Its
// period holds when every part has the same one (strips of one sky).
void Stereo::_addBackground(const f32 _bounds[4], const f32 * _period)
{
	const f32 width = static_cast<f32>(gDP.colorImage.width);
	const f32 height = _pictureHeight();
	const f32 x0 = std::max(std::max(_bounds[0], gDP.scissor.ulx), 0.0f);
	const f32 y0 = std::max(std::max(_bounds[1], gDP.scissor.uly), 0.0f);
	const f32 x1 = std::min(std::min(_bounds[2], gDP.scissor.lrx), width);
	const f32 y1 = std::min(std::min(_bounds[3], gDP.scissor.lry), height);
	if (!(x1 - x0 >= 1.0f) || !(y1 - y0 >= 1.0f))
		return;
	f32 * b = m_backgroundBounds;
	if (m_backgroundPending && m_backgroundAddress == gDP.colorImage.address) {
		b[0] = std::min(b[0], x0); b[1] = std::min(b[1], y0);
		b[2] = std::max(b[2], x1); b[3] = std::max(b[3], y1);
		for (int i = 0; i < 2; ++i) {
			const f32 period = _period != nullptr ? _period[i] : 0.0f;
			if (!(std::fabs(period - m_backgroundPeriod[i]) <= 1e-3f * m_backgroundPeriod[i]))
				m_backgroundPeriod[i] = 0.0f;
		}
		return;
	}
	m_backgroundPending = true;
	m_backgroundAddress = gDP.colorImage.address;
	b[0] = x0; b[1] = y0; b[2] = x1; b[3] = y1;
	m_backgroundPeriod[0] = _period != nullptr ? _period[0] : 0.0f;
	m_backgroundPeriod[1] = _period != nullptr ? _period[1] : 0.0f;
	m_backgroundPicture[0] = width;
	m_backgroundPicture[1] = height;
	// The game's viewport, which places its camera's view in the picture
	f32 * v = m_backgroundViewport;
	v[0] = gSP.viewport.vscale[0]; v[1] = gSP.viewport.vscale[1];
	v[2] = gSP.viewport.vtrans[0]; v[3] = gSP.viewport.vtrans[1];
	if (std::fabs(v[0]) < 1e-3f || std::fabs(v[1]) < 1e-3f) {
		v[0] = width * 0.5f; v[1] = height * 0.5f;
		v[2] = width * 0.5f; v[3] = height * 0.5f;
	}
}

void Stereo::beginPicture()
{
	const u32 eye = static_cast<u32>(m_eye);
	if (m_perspectiveSeen[eye] || m_backgroundWarped[eye]) {
		Presenter::get().trace("   new game frame before the last was shown");
		if (m_eye == Eye::Left)
			++m_framesAhead;
	}
	m_perspectiveSeen[eye] = false;
	m_backgroundWarped[eye] = false;
}

void Stereo::finishBackground()
{
	if (m_backgroundPending)
		_warpBackground();
}

// The background, drawn in the picture as the game drew it, seen at infinity
// from the eye. An eye pixel p (N64 pixels, Y down) looks along
//   d_eye = (tL + p.x (tR - tL) / W, tU - p.y (tU - tD) / H, -1)
// d = R d_eye in the game camera's frame; the camera saw the direction of
// tangents t = d.xy / -d.z at the picture pixel (see _infinityToEye, with s
// the background's scale)
//   x = t.x sx vs0 / s + vt0 - ox vs0,  y = -t.y sy |vs1| / s + vt1 + oy vs1
void Stereo::_warpBackground()
{
	m_backgroundPending = false;
	m_backgroundWarped[static_cast<u32>(m_eye)] = true;
	FrameBuffer * pBuffer = frameBufferList().getCurrent();
	const GameProjection & p = m_lastProjection;
	if (pBuffer == nullptr || pBuffer->m_startAddress != m_backgroundAddress || !p.valid || m_eye == Eye::Mono)
		return;   // left where the game drew it

	const EyeView & eye = m_immersive.eyes[m_eye == Eye::Left ? 0 : 1];
	const f32 width = m_backgroundPicture[0];
	const f32 height = m_backgroundPicture[1];
	graphics::VRBackgroundParameters params;
	const f32 toEye[3][3] = {
		{ (eye.tanRight - eye.tanLeft) / width, 0.0f, eye.tanLeft },
		{ 0.0f, -(eye.tanUp - eye.tanDown) / height, eye.tanUp },
		{ 0.0f, 0.0f, -1.0f }
	};
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			params.eye[i][j] = eye.rotation[i][0] * toEye[0][j] + eye.rotation[i][1] * toEye[1][j] +
				eye.rotation[i][2] * toEye[2][j];

	const Elements & elements = Elements::get();
	const f32 scale = elements.backgroundScale();
	const f32 * v = m_backgroundViewport;
	params.project[0] = p.sx * v[0] / scale;
	params.project[1] = v[2] - p.ox * v[0];
	params.project[2] = -p.sy * std::fabs(v[1]) / scale;
	params.project[3] = v[3] + p.oy * v[1];

	// The window, a pixel inside so its edges are not blended with what lies around
	const f32 * b = m_backgroundBounds;
	const f32 inset = std::min(1.0f, 0.25f * std::min(b[2] - b[0], b[3] - b[1]));
	params.window[0] = b[0] + inset; params.window[1] = b[1] + inset;
	params.window[2] = b[2] - inset; params.window[3] = b[3] - inset;
	const f32 tx0 = (params.window[0] - params.project[1]) / params.project[0];
	const f32 tx1 = (params.window[2] - params.project[1]) / params.project[0];
	const f32 ty0 = (params.window[1] - params.project[3]) / params.project[2];
	const f32 ty1 = (params.window[3] - params.project[3]) / params.project[2];
	params.tangents[0] = std::min(tx0, tx1); params.tangents[1] = std::max(tx0, tx1);
	params.tangents[2] = std::min(ty0, ty1); params.tangents[3] = std::max(ty0, ty1);

	const BackgroundMode mode = elements.backgroundMode();
	params.mode = mode == BackgroundMode::Fill ? 1 : (mode == BackgroundMode::Stretch ? 2 : 3);
	params.lod = 0.0f;
	for (int i = 0; i < 4; ++i)
		params.tile[i] = 0.0f;
	if (mode == BackgroundMode::Tile) {
		// One period of the picture and room to filter around it within the
		// window; no period across: the Sphere mode
		const f32 across = m_backgroundPeriod[0], down = m_backgroundPeriod[1];
		if (across > 0.0f && across <= params.window[2] - params.window[0] - 2.0f) {
			// Picture pixels a radian, as the camera's axis has them; a whole
			// number of periods all around, so that it meets itself behind
			constexpr f32 TwoPi = 6.28318531f;
			const f32 turn = TwoPi * std::fabs(params.project[0]);
			const f32 periods = std::max(1.0f, std::round(turn / across));
			params.tile[0] = across;
			params.tile[1] = down > 0.0f && down <= params.window[3] - params.window[1] - 2.0f ? down : 0.0f;
			params.tile[2] = std::copysign(periods * across / TwoPi, params.project[0]);
			params.tile[3] = params.project[2];
			params.mode = 4;
		}
	}
	const bool warped = Background::get().warp(pBuffer, params);
	if (warped)
		Agent::get().backgroundWarped(m_eye == Eye::Left, width, height, params);
	if (Presenter::get().tracing() && m_eye == Eye::Left)
		Presenter::get().trace("   background %.0f,%.0f - %.0f,%.0f in %08x: %s, mode %d, period %.1f x %.1f", b[0], b[1],
			b[2], b[3], m_backgroundAddress, warped ? "warped" : "left as drawn", params.mode,
			m_backgroundPeriod[0], m_backgroundPeriod[1]);
}

} // namespace vr
