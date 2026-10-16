#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {

namespace {

constexpr float kHzLo = 40.f;
constexpr float kHzHi = 300.f;
constexpr float kHzLog = 2.01490302f; ///< ln(300/40)
constexpr float kQ = 0.70710678f;	  ///< Linkwitz-Riley 24 dB/oct (two Butterworth)

/**
 * @brief Elliptical bass-mono - highpass the side below a crossover.
 * @details Encodes mid/side, runs a 24 dB/oct highpass on the side, then
 * decodes. Lows of the difference fall away so the groove's vertical motion
 * drops below the crossover. `cutoff` 0..1 maps ~40 Hz .. 300 Hz (default
 * near 120 Hz). Insert wet/dry is the amount; full wet is a hard bass-mono.
 */
class EllipseFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override {
		for (int s = 0; s < 2; ++s) {
			m_ic1[s] = 0.f;
			m_ic2[s] = 0.f;
		}
	}

	void process(const float* send, float* wet, int frames) override {
		if (m_sampleRate <= 0.f || frames <= 0) {
			if (frames > 0) {
				std::memcpy(wet, send, static_cast<size_t>(frames) * 2 * sizeof(float));
			}
			return;
		}
		const float nyquist = m_sampleRate * 0.45f;
		const float hz =
			std::min(kHzLo * std::exp(std::clamp(m_cutoff, 0.f, 1.f) * kHzLog), nyquist);
		const float g = std::tan(3.14159265f * hz / m_sampleRate);
		const float k = 1.f / kQ;
		const float a1 = 1.f / (1.f + g * (g + k));
		const float a2 = g * a1;
		const float a3 = g * a2;
		for (int f = 0; f < frames; ++f) {
			const float left = send[f * 2];
			const float right = send[f * 2 + 1];
			const float mid = 0.5f * (left + right);
			float side = 0.5f * (left - right);
			side = hp(side, 0, a1, a2, a3, k);
			side = hp(side, 1, a1, a2, a3, k);
			wet[f * 2] = mid + side;
			wet[f * 2 + 1] = mid - side;
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "cutoff") {
			m_cutoff = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "cutoff") {
			return m_cutoff;
		}
		return 0.f;
	}

  private:
	float hp(float in, int stage, float a1, float a2, float a3, float k) {
		const float v3 = in - m_ic2[stage];
		const float v1 = a1 * m_ic1[stage] + a2 * v3;
		const float v2 = m_ic2[stage] + a2 * m_ic1[stage] + a3 * v3;
		m_ic1[stage] = 2.f * v1 - m_ic1[stage];
		m_ic2[stage] = 2.f * v2 - m_ic2[stage];
		if (std::fabs(m_ic1[stage]) < 1e-20f) {
			m_ic1[stage] = 0.f;
		}
		if (std::fabs(m_ic2[stage]) < 1e-20f) {
			m_ic2[stage] = 0.f;
		}
		float out = in - k * v1 - v2;
		if (!std::isfinite(out) || !std::isfinite(m_ic1[stage]) || !std::isfinite(m_ic2[stage])) {
			m_ic1[stage] = 0.f;
			m_ic2[stage] = 0.f;
			out = 0.f;
		}
		return out;
	}

	float m_sampleRate = 44100.f;
	float m_cutoff = 0.545f; ///< ~120 Hz
	float m_ic1[2] = {0.f, 0.f};
	float m_ic2[2] = {0.f, 0.f};
};

} // namespace

std::unique_ptr<ISendFx> makeEllipseFx() {
	return std::make_unique<EllipseFx>();
}

} // namespace audio
} // namespace rigkit
