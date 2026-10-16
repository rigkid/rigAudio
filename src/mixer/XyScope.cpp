#include "mixer/XyScope.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>

#include <glm/glm.hpp>

namespace rigkit {
namespace audio {

namespace {

uint32_t floatBits(float v) {
	uint32_t bits = 0;
	std::memcpy(&bits, &v, sizeof(bits));
	return bits;
}

uint64_t fnvMix(uint64_t sig, uint64_t v) {
	sig ^= v;
	sig *= 1099511628211ull;
	return sig;
}

constexpr int kMinTraceSamples = 48;

void apportion(const std::vector<float>& weight, int budget, std::vector<int>& count) {
	const size_t n = weight.size();
	count.assign(n, 0);
	if (n == 0 || budget <= 0) {
		return;
	}
	double sum = 0.0;
	for (float w : weight) {
		if (w > 0.f) {
			sum += static_cast<double>(w);
		}
	}
	if (sum <= 1e-12) {
		const int base = budget / static_cast<int>(n);
		const int extra = budget % static_cast<int>(n);
		for (size_t i = 0; i < n; ++i) {
			count[i] = base + (static_cast<int>(i) < extra ? 1 : 0);
		}
		return;
	}
	std::vector<double> remain(n);
	int used = 0;
	for (size_t i = 0; i < n; ++i) {
		const double w = weight[i] > 0.f ? static_cast<double>(weight[i]) : 0.0;
		const double share = static_cast<double>(budget) * (w / sum);
		count[i] = static_cast<int>(std::floor(share));
		remain[i] = share - static_cast<double>(count[i]);
		used += count[i];
	}
	while (used < budget) {
		size_t best = 0;
		for (size_t i = 1; i < n; ++i) {
			if (remain[i] > remain[best]) {
				best = i;
			}
		}
		count[best] += 1;
		remain[best] = -1.0;
		++used;
	}
}

int nearestFrame(const std::vector<float>& interleaved, float x, float y) {
	const int n = static_cast<int>(interleaved.size() / 2);
	if (n <= 0) {
		return 0;
	}
	int best = 0;
	float bestD = 1e30f;
	for (int i = 0; i < n; ++i) {
		const float dx = interleaved[static_cast<size_t>(i) * 2] - x;
		const float dy = interleaved[static_cast<size_t>(i) * 2 + 1] - y;
		const float d = dx * dx + dy * dy;
		if (d < bestD) {
			bestD = d;
			best = i;
		}
	}
	return best;
}

} // namespace

constexpr float kFit = 0.92f;

XyScopeFit xyScopeFit(float frameW, float frameH,
					  const std::vector<std::vector<glm::vec2>>& contours) {
	float minX = 0.f;
	float minY = 0.f;
	float maxX = 0.f;
	float maxY = 0.f;
	bool any = false;
	for (const auto& contour : contours) {
		for (const glm::vec2& p : contour) {
			if (!any) {
				minX = maxX = p.x;
				minY = maxY = p.y;
				any = true;
			} else {
				minX = std::min(minX, p.x);
				minY = std::min(minY, p.y);
				maxX = std::max(maxX, p.x);
				maxY = std::max(maxY, p.y);
			}
		}
	}
	XyScopeFit fit;
	fit.cx = (frameW >= 1.f) ? frameW * 0.5f : (minX + maxX) * 0.5f;
	fit.cy = (frameH >= 1.f) ? frameH * 0.5f : (minY + maxY) * 0.5f;
	fit.span = std::max(frameW, frameH);
	if (fit.span < 1.f) {
		fit.span = std::max(maxX - minX, maxY - minY);
	}
	if (fit.span < 1e-4f) {
		fit.span = 1.f;
	}
	if (any) {
		const float reach = std::max(std::max(std::fabs(minX - fit.cx), std::fabs(maxX - fit.cx)),
									 std::max(std::fabs(minY - fit.cy), std::fabs(maxY - fit.cy)));
		fit.span = std::max(fit.span, reach * 2.f);
	}
	return fit;
}

glm::vec2 xyScopeFitPoint(glm::vec2 p, const XyScopeFit& fit, bool flipY) {
	const float half = std::max(fit.span * 0.5f, 1e-4f);
	float x = (p.x - fit.cx) / half * kFit;
	float y = (p.y - fit.cy) / half * kFit;
	if (flipY) {
		y = -y;
	}
	return {std::clamp(x, -1.f, 1.f), std::clamp(y, -1.f, 1.f)};
}

float XyScopeSynth::maxTraceHzFor(float sampleRate) {
	const float sr = sampleRate > 0.f ? sampleRate : 48000.f;
	return std::clamp(sr / static_cast<float>(kMinTraceSamples), kMinTraceHz, kMaxTraceHz);
}

void XyScopeSynth::setup(float sampleRate, int /*maxBlockFrames*/) {
	m_sr = sampleRate > 0.f ? sampleRate : 48000.f;
	m_traceHz = std::clamp(m_traceHz, kMinTraceHz, maxTraceHz());
	m_sig = 0;
	rebuild();
}

void XyScopeSynth::setTraceHz(float hz) {
	const float clamped = std::clamp(hz, kMinTraceHz, maxTraceHz());
	if (clamped == m_traceHz) {
		return;
	}
	m_traceHz = clamped;
	rebuild();
}

void XyScopeSynth::setGain(float gain) {
	m_gain.store(std::clamp(gain, 0.f, 1.f), std::memory_order_relaxed);
}

void XyScopeSynth::setFlipY(bool flip) {
	m_flipY = flip;
}

void XyScopeSynth::setContourSets(const std::vector<XyContourSet>& sets) {
	std::vector<std::string> ids;
	ids.reserve(sets.size());
	for (size_t i = 0; i < sets.size(); ++i) {
		ids.push_back(std::to_string(i));
	}
	setLayers(ids, sets);
}

void XyScopeSynth::setLayers(const std::vector<std::string>& ids,
							 const std::vector<XyContourSet>& sets) {
	const size_t n = std::min(ids.size(), sets.size());
	m_ids.assign(ids.begin(), ids.begin() + static_cast<std::ptrdiff_t>(n));
	m_sets.assign(sets.begin(), sets.begin() + static_cast<std::ptrdiff_t>(n));
	rebuild();
}

uint64_t XyScopeSynth::signature() const {
	uint64_t sig = 14695981039346656037ull;
	sig = fnvMix(sig, static_cast<uint64_t>(std::lround(m_traceHz * 10.f)));
	sig = fnvMix(sig, static_cast<uint64_t>(std::lround(m_sr)));
	sig = fnvMix(sig, m_flipY ? 1u : 0u);
	for (const auto& id : m_ids) {
		sig = fnvMix(sig, id.size());
		for (unsigned char c : id) {
			sig = fnvMix(sig, c);
		}
	}
	for (const auto& set : m_sets) {
		sig = fnvMix(sig, floatBits(set.frameW));
		sig = fnvMix(sig, floatBits(set.frameH));
		for (const auto& contour : set.contours) {
			sig = fnvMix(sig, contour.size());
			for (const glm::vec2& p : contour) {
				sig = fnvMix(sig, floatBits(p.x));
				sig = fnvMix(sig, floatBits(p.y));
			}
		}
	}
	return sig;
}

void XyScopeSynth::rebuild() {
	const uint64_t sig = signature();
	if (sig == m_sig) {
		return;
	}

	struct Seg {
		glm::vec2 a{0.f};
		glm::vec2 b{0.f};
		bool draw = true;
	};
	std::vector<Seg> segs;
	glm::vec2 prev{0.f};
	glm::vec2 loopStart{0.f};
	bool hasPrev = false;
	bool hasLoop = false;

	for (const auto& set : m_sets) {
		const XyScopeFit fit = xyScopeFit(set.frameW, set.frameH, set.contours);
		for (const auto& contour : set.contours) {
			if (contour.size() < 2) {
				continue;
			}
			const glm::vec2 first = xyScopeFitPoint(contour.front(), fit, m_flipY);
			if (hasPrev) {
				segs.push_back({prev, first, false});
			} else {
				loopStart = first;
				hasLoop = true;
			}
			glm::vec2 a = first;
			for (size_t i = 1; i < contour.size(); ++i) {
				const glm::vec2 b = xyScopeFitPoint(contour[i], fit, m_flipY);
				if (glm::distance(a, b) < 1e-6f) {
					continue;
				}
				segs.push_back({a, b, true});
				a = b;
			}
			prev = a;
			hasPrev = true;
		}
	}
	if (hasPrev && hasLoop && glm::distance(prev, loopStart) >= 1e-6f) {
		segs.push_back({prev, loopStart, false});
	}

	float drawLen = 0.f;
	int jumpN = 0;
	std::vector<float> drawW;
	std::vector<float> jumpW;
	drawW.reserve(segs.size());
	jumpW.reserve(segs.size());
	for (const Seg& s : segs) {
		const float len = glm::distance(s.a, s.b);
		if (s.draw) {
			drawLen += len;
			drawW.push_back(len);
		} else {
			++jumpN;
			jumpW.push_back(1.f);
		}
	}

	std::vector<float> built;
	if (drawLen > 1e-6f) {
		const float hz = std::clamp(m_traceHz, kMinTraceHz, maxTraceHz());
		int totalN = static_cast<int>(std::lround(m_sr / hz));
		totalN = std::clamp(totalN, kMinTraceSamples, static_cast<int>(m_sr));
		// Blanks stay within a fifth of the pass, so a dense picture still
		// finishes at traceHz instead of stretching out and flickering.
		int blankN = 0;
		if (jumpN > 0) {
			blankN = std::min(jumpN * 2, std::max(1, totalN / 5));
		}
		const int drawN = std::max(1, totalN - blankN);
		std::vector<int> drawCount;
		std::vector<int> jumpCount;
		apportion(drawW, drawN, drawCount);
		apportion(jumpW, blankN, jumpCount);

		built.reserve(static_cast<size_t>(totalN) * 2);
		size_t di = 0;
		size_t ji = 0;
		for (const Seg& s : segs) {
			const int n = s.draw ? drawCount[di++] : jumpCount[ji++];
			if (n <= 0) {
				continue;
			}
			for (int i = 1; i <= n; ++i) {
				const float t = static_cast<float>(i) / static_cast<float>(n);
				const glm::vec2 p = glm::mix(s.a, s.b, t);
				built.push_back(p.x);
				built.push_back(p.y);
			}
		}
	}

	float prevX = 0.f;
	float prevY = 0.f;
	bool havePrev = false;
	{
		std::lock_guard<std::mutex> lock(m_mtx);
		if (m_count > 0 && m_cursor >= 0 && m_cursor < m_count) {
			prevX = m_buffer[static_cast<size_t>(m_cursor) * 2];
			prevY = m_buffer[static_cast<size_t>(m_cursor) * 2 + 1];
			havePrev = true;
		}
	}
	const int cursor = havePrev ? nearestFrame(built, prevX, prevY) : 0;

	std::lock_guard<std::mutex> lock(m_mtx);
	m_buffer.swap(built);
	m_count = static_cast<int>(m_buffer.size() / 2);
	m_cursor = m_count > 0 ? cursor % m_count : 0;
	m_sig = sig;
}

void XyScopeSynth::render(float* out, int frames) {
	const float g = m_gain.load(std::memory_order_relaxed);
	std::lock_guard<std::mutex> lock(m_mtx);
	if (m_count <= 0) {
		std::fill(out, out + static_cast<std::ptrdiff_t>(frames) * 2, 0.f);
		return;
	}
	for (int i = 0; i < frames; ++i) {
		const size_t o = static_cast<size_t>(m_cursor) * 2;
		out[i * 2] = m_buffer[o] * g;
		out[i * 2 + 1] = m_buffer[o + 1] * g;
		if (++m_cursor >= m_count) {
			m_cursor = 0;
		}
	}
}

int XyScopeSynth::traceFrames() const {
	std::lock_guard<std::mutex> lock(m_mtx);
	return m_count;
}

void XyScopeSynth::noteOn(int /*note*/, float /*velocity*/) {}
void XyScopeSynth::noteOff(int /*note*/) {}
void XyScopeSynth::allNotesOff() {}

} // namespace audio
} // namespace rigkit
