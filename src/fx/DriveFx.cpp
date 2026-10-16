#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>

namespace rigkit {
namespace audio {

namespace {

/**
 * @brief Full-band saturation with a tone lowpass.
 * @details `drive` 0..1 blends a tanh waveshaper onto the dry input (0 is a
 * copy). `tone` 0..1 opens the post lowpass from about 800 Hz to 16 kHz.
 * Wet is the shaped signal.
 */
class DriveSendFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override {
		m_lp[0] = 0.f;
		m_lp[1] = 0.f;
	}

	void process(const float* send, float* wet, int frames) override {
		const float d = std::clamp(m_drive, 0.f, 1.f);
		const float tone = std::clamp(m_tone, 0.f, 1.f);
		const float g = 1.f + d * d * 24.f;
		const float norm = 1.f / std::tanh(g);
		const float hz = 800.f * std::exp(tone * 2.9957323f);
		const float coeff = 1.f - std::exp(-6.2831853f * hz / m_sampleRate);
		for (int f = 0; f < frames; ++f) {
			for (int c = 0; c < 2; ++c) {
				const float in = send[f * 2 + c];
				float y = in;
				if (d > 1e-5f) {
					const float sat = std::tanh(in * g) * norm;
					y = in + (sat - in) * d;
				}
				m_lp[c] += coeff * (y - m_lp[c]);
				if (std::fabs(m_lp[c]) < 1e-20f) {
					m_lp[c] = 0.f;
				}
				float out = d <= 1e-5f ? in : (m_lp[c] + (y - m_lp[c]) * tone);
				if (!std::isfinite(out) || !std::isfinite(m_lp[c])) {
					m_lp[c] = 0.f;
					out = 0.f;
				}
				wet[f * 2 + c] = out;
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "drive") {
			m_drive = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "tone") {
			m_tone = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "drive") {
			return m_drive;
		}
		if (id == "tone") {
			return m_tone;
		}
		return 0.f;
	}

  private:
	float m_sampleRate = 44100.f;
	float m_drive = 0.45f;
	float m_tone = 0.65f;
	float m_lp[2] = {0.f, 0.f};
};

} // namespace

std::unique_ptr<ISendFx> makeDriveSendFx() {
	return std::make_unique<DriveSendFx>();
}

} // namespace audio
} // namespace rigkit
