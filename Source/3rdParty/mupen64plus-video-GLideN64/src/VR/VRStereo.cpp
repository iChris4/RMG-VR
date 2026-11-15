#include "VRStereo.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "gSP.h"

namespace vr {

Stereo & Stereo::get()
{
	static Stereo stereo;
	return stereo;
}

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

void Stereo::beginDisplayList(bool _enabled, f32 _separation, f32 _convergence)
{
	m_enabled = _enabled;
	m_separation = std::fabs(_separation);
	m_fixedConvergence = _convergence;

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
}

f32 Stereo::convergence() const
{
	return m_fixedConvergence > 0.0f ? m_fixedConvergence : m_autoConvergence;
}

void Stereo::shiftVertices(SPVertex * _vertices, u32 _count, const f32 _combined[4][4])
{
	if (m_eye == Eye::Mono)
		return;

	const f32 separation = m_eye == Eye::Left ? -m_separation : m_separation;
	// Row vectors: w reads column 3. An orthographic matrix gives every vertex the same w.
	const bool orthographic = std::fabs(_combined[0][3]) < 1e-6f && std::fabs(_combined[1][3]) < 1e-6f
		&& std::fabs(_combined[2][3]) < 1e-6f;

	if (orthographic) {
		// No depth to follow: a background keeps the parallax at infinity, an
		// overlay stays on the screen plane like texture rectangles.
		if (m_perspectiveSeen)
			return;
		for (u32 i = 0; i < _count; ++i)
			_vertices[i].x += separation * _vertices[i].w;
		return;
	}

	m_perspectiveSeen = true;
	const bool measure = m_eye == Eye::Left;   // once per frame: the first walk
	const f32 convergence = this->convergence();
	for (u32 i = 0; i < _count; ++i) {
		SPVertex & vtx = _vertices[i];
		if (measure && vtx.w > 0.0f)
			_measure(vtx.w);
		if (convergence <= 0.0f) {
			// Nothing measured yet: everything at infinity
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

} // namespace vr
