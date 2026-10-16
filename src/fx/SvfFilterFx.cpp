#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {

namespace {

/**
 * @brief Resonant highpass or lowpass (trapezoidal SVF).
 * @details `cutoff` 0..1 sweeps ~20 Hz .. 18 kHz. `resonance` 0..1 raises Q
 * from 0.5 to 8. Stable up to the Nyquist limit of the device rate.
 */
class SvfFilterFx : public ISendFx {
  public:
	enum class Mode { Highpass, Lowpass };

	explicit SvfFilterFx(Mode mode) : m_mode(mode) {}

	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override {
		for (int c = 0; c < 2; ++c) {
			m_ic1[c] = 0.f;
			m_ic2[c] = 0.f;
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
			std::min(20.f * std::exp(std::clamp(m_cutoff, 0.f, 1.f) * 6.802395f), nyquist);
		const float g = std::tan(3.14159265f * hz / m_sampleRate);
		const float q = 0.5f + std::clamp(m_resonance, 0.f, 1.f) * 7.5f;
		const float k = 1.f / q;
		const float a1 = 1.f / (1.f + g * (g + k));
		const float a2 = g * a1;
		const float a3 = g * a2;
		const bool hp = m_mode == Mode::Highpass;
		for (int f = 0; f < frames; ++f) {
			for (int c = 0; c < 2; ++c) {
				const float in = send[f * 2 + c];
				const float v3 = in - m_ic2[c];
				const float v1 = a1 * m_ic1[c] + a2 * v3;
				const float v2 = m_ic2[c] + a2 * m_ic1[c] + a3 * v3;
				m_ic1[c] = 2.f * v1 - m_ic1[c];
				m_ic2[c] = 2.f * v2 - m_ic2[c];
				if (std::fabs(m_ic1[c]) < 1e-20f) {
					m_ic1[c] = 0.f;
				}
				if (std::fabs(m_ic2[c]) < 1e-20f) {
					m_ic2[c] = 0.f;
				}
				float out = hp ? (in - k * v1 - v2) : v2;
				if (!std::isfinite(out) || !std::isfinite(m_ic1[c]) || !std::isfinite(m_ic2[c])) {
					m_ic1[c] = 0.f;
					m_ic2[c] = 0.f;
					out = 0.f;
				}
				wet[f * 2 + c] = out;
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "cutoff") {
			m_cutoff = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "resonance" || id == "reso") {
			m_resonance = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "cutoff") {
			return m_cutoff;
		}
		if (id == "resonance" || id == "reso") {
			return m_resonance;
		}
		return 0.f;
	}

  private:
	Mode m_mode = Mode::Lowpass;
	float m_sampleRate = 44100.f;
	float m_cutoff = 0.5f;
	float m_resonance = 0.f;
	float m_ic1[2] = {0.f, 0.f};
	float m_ic2[2] = {0.f, 0.f};
};

} // namespace

std::unique_ptr<ISendFx> makeHighpassFx() {
	return std::make_unique<SvfFilterFx>(SvfFilterFx::Mode::Highpass);
}

std::unique_ptr<ISendFx> makeLowpassFx() {
	return std::make_unique<SvfFilterFx>(SvfFilterFx::Mode::Lowpass);
}

} // namespace audio
} // namespace rigkit
