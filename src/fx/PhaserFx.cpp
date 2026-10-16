#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>

namespace rigkit {
namespace audio {

namespace {

constexpr int kStages = 4;

/// First-order allpass. `coef` in (-1, 1); near 1 sits low, near 0 sits high.
float allpass(float in, float coef, float& z) {
	const float out = z + coef * in;
	z = in - coef * out;
	if (std::fabs(z) < 1e-20f) {
		z = 0.f;
	}
	return out;
}

float coefAt(float hz, float sampleRate) {
	const float fc = std::min(hz / sampleRate, 0.45f);
	const float t = std::tan(3.14159265f * fc);
	return (1.f - t) / (1.f + t);
}

float hzAt(float lfo01, float depth) {
	const float u = std::clamp(0.5f + (lfo01 - 0.5f) * depth, 0.f, 1.f);
	return 80.f * std::exp(u * 4.1351666f);
}

/**
 * @brief Four-stage stereo phaser.
 * @details `rate` 0..1 sweeps the LFO from about 0.05 Hz to 8 Hz. `depth`
 * 0..1 widens the sweep around a mid allpass. `feedback` 0..1 regenerates the
 * chain (capped below unity). Left and right LFOs are in quadrature. Wet is
 * the phased signal; mix it with dry to hear the notches.
 */
class PhaserSendFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override {
		m_phase = 0.0;
		for (int c = 0; c < 2; ++c) {
			m_fb[c] = 0.f;
			for (int s = 0; s < kStages; ++s) {
				m_z[c][s] = 0.f;
			}
		}
	}

	void process(const float* send, float* wet, int frames) override {
		const float rateHz = 0.05f * std::exp(std::clamp(m_rate, 0.f, 1.f) * 5.0751738f);
		const float depth = std::clamp(m_depth, 0.f, 1.f);
		const float fb = std::clamp(m_feedback, 0.f, 1.f) * 0.9f;
		const double step = static_cast<double>(rateHz) / static_cast<double>(m_sampleRate);
		for (int f = 0; f < frames; ++f) {
			const float lfoL = 0.5f * (1.f + static_cast<float>(std::sin(m_phase * 6.28318530718)));
			const float lfoR = 0.5f * (1.f + static_cast<float>(std::cos(m_phase * 6.28318530718)));
			const float coefL = coefAt(hzAt(lfoL, depth), m_sampleRate);
			const float coefR = coefAt(hzAt(lfoR, depth), m_sampleRate);
			const float coef[2] = {coefL, coefR};
			for (int c = 0; c < 2; ++c) {
				float y = send[f * 2 + c] - m_fb[c] * fb;
				for (int s = 0; s < kStages; ++s) {
					y = allpass(y, coef[c], m_z[c][s]);
				}
				if (!std::isfinite(y)) {
					m_fb[c] = 0.f;
					for (int s = 0; s < kStages; ++s) {
						m_z[c][s] = 0.f;
					}
					y = 0.f;
				}
				m_fb[c] = y;
				wet[f * 2 + c] = y;
			}
			m_phase += step;
			if (m_phase >= 1.0) {
				m_phase -= 1.0;
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "rate") {
			m_rate = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "depth") {
			m_depth = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "feedback") {
			m_feedback = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "rate") {
			return m_rate;
		}
		if (id == "depth") {
			return m_depth;
		}
		if (id == "feedback") {
			return m_feedback;
		}
		return 0.f;
	}

  private:
	float m_sampleRate = 44100.f;
	float m_rate = 0.35f;
	float m_depth = 0.7f;
	float m_feedback = 0.4f;
	double m_phase = 0.0;
	float m_fb[2] = {0.f, 0.f};
	float m_z[2][kStages] = {};
};

} // namespace

std::unique_ptr<ISendFx> makePhaserSendFx() {
	return std::make_unique<PhaserSendFx>();
}

} // namespace audio
} // namespace rigkit
