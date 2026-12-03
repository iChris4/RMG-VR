#include "VRStereo.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "3DMath.h"
#include "gDP.h"
#include "gSP.h"
#include "Log.h"
#include "VI.h"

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
	m_perspectiveSeen = false;
	m_eyeTransformValid = false;
	// The shader viewport and the scissor depend on the kind of walk
	gSP.changed |= CHANGED_VIEWPORT;
	gDP.changed |= CHANGED_SCISSOR;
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

void Stereo::_updateMatrix()
{
	if (m_matrixValid && std::memcmp(m_matrix, gSP.matrix.combined, sizeof(m_matrix)) == 0)
		return;
	std::memcpy(m_matrix, gSP.matrix.combined, sizeof(m_matrix));
	m_matrixValid = true;
	m_eyeTransformValid = false;
	m_orthographic = _isOrthographic(gSP.matrix.combined);
	m_projection = GameProjection();
	if (m_mode != StereoMode::Immersive || m_orthographic)
		return;

	// Measure on the projection matrix when the combined one is modelview x
	// projection: objects scaled in their modelview then cannot distort it.
	// Microcodes that install a finished matrix are measured on that.
	const f32 (*source)[4] = gSP.matrix.combined;
	if (!_isOrthographic(gSP.matrix.projection)) {
		f32 product[4][4];
		MultMatrix(gSP.matrix.projection, gSP.matrix.modelView[gSP.matrix.modelViewi], product);
		bool same = true;
		for (int i = 0; i < 4 && same; ++i)
			for (int j = 0; j < 4 && same; ++j)
				same = std::fabs(product[i][j] - gSP.matrix.combined[i][j]) <= 1e-4f * (std::fabs(product[i][j]) + 1.0f);
		if (same)
			source = gSP.matrix.projection;
	}

	GameProjection & p = m_projection;
	p.valid = _analyse(source, p.sx, p.sy, p.ox, p.oy, p.k, p.A);
	if (p.valid) {
		m_lastProjection = p;
	} else {
		static u32 failures = 0;
		if (failures++ < 5)
			LOG(LOG_WARNING, "VR: a perspective matrix could not be read back; drawn from the game camera");
	}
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

bool Stereo::isImmersiveTarget() const
{
	return isImmersiveWalk() &&
		gDP.colorImage.address != gDP.depthImageAddress &&
		gDP.colorImage.width >= VI.width * 98 / 100;
}

void Stereo::processVertices(SPVertex * _vertices, u32 _count, bool _linearOnly)
{
	if (m_eye == Eye::Mono) {
		if (m_tracking && !_isOrthographic(gSP.matrix.combined))
			m_perspectiveSinceTake = true;
		m_countUntouched += _count;
		return;
	}
	// Pictures drawn for use as textures keep the game camera
	if (m_mode == StereoMode::Immersive && !isImmersiveTarget()) {
		m_countUntouched += _count;
		return;
	}

	_updateMatrix();
	if (!m_orthographic) {
		m_perspectiveSeen = true;
		m_perspectiveSinceTake = true;
		m_countPerspective += _count;
	} else {
		m_countFlat += _count;
	}

	if (m_mode == StereoMode::Immersive)
		_immersiveVertices(_vertices, _count, m_orthographic, _linearOnly);
	else
		_screenVertices(_vertices, _count, m_orthographic, _linearOnly);
}

void Stereo::_screenVertices(SPVertex * _vertices, u32 _count, bool _orthographic, bool _linearOnly)
{
	const f32 separation = m_eye == Eye::Left ? -m_separation : m_separation;

	if (_orthographic) {
		// No depth to follow: a background keeps the parallax at infinity, an
		// overlay stays on the screen plane like texture rectangles.
		if (m_perspectiveSeen)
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

void Stereo::_immersiveVertices(SPVertex * _vertices, u32 _count, bool _orthographic, bool _linearOnly)
{
	if (_orthographic) {
		// A background drawn before the scene (a sky) covers the game camera's
		// view: it is placed at infinity in the directions that view covered
		// (the camera of the last scene), so it turns with the world. Overlays
		// stay where the game drew them.
		const GameProjection & p = m_lastProjection;
		if (m_perspectiveSeen || !p.valid)
			return;
		if (!m_eyeTransformValid)
			_updateEyeTransform();
		const EyeTransform & t = m_eyeTransform;
		for (u32 i = 0; i < _count; ++i) {
			SPVertex & vtx = _vertices[i];
			const f32 w = vtx.w != 0.0f ? vtx.w : 1.0f;
			const f32 d[3] = { (vtx.x / w + p.ox) / p.sx, m_flipY * (vtx.y / w + p.oy) / p.sy, -1.0f };
			f32 q[3];
			for (int j = 0; j < 3; ++j)
				q[j] = d[0] * t.r[0][j] + d[1] * t.r[1][j] + d[2] * t.r[2][j];
			const f32 w2 = -q[2];
			vtx.x = t.ax * q[0] + t.bx * q[2];
			vtx.y = m_flipY * (t.ay * q[1] + t.by * q[2]);
			vtx.z = (vtx.z / w) * w2;
			vtx.w = w2;
		}
		return;
	}

	const GameProjection & p = m_projection;
	if (!p.valid)
		return;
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

} // namespace vr
