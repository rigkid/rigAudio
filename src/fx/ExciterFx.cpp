#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>

namespace rigkit {
namespace audio {

namespace {

/**
 * @brief Harmonic exciter - highpassed soft-clip mixed onto the dry input.
 * @details `tone` 0..1 sweeps the highpass ~800 Hz .. 8 kHz. `drive` 0..1
 * raises waveshaper gain and harmonic amount. Wet is the enhanced signal.
 */
class ExciterSendFx : public ISendFx {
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
		const float tone = std::clamp(m_tone, 0.f, 1.f);
		const float hz = 800.f * std::exp(tone * 2.302585f);
		const float coeff = 1.f - std::exp(-6.2831853f * hz / m_sampleRate);
		const float drive = std::clamp(m_drive, 0.f, 1.f);
		const float gain = 1.f + drive * 12.f;
		const float amt = 0.15f + drive * 0.85f;
		for (int f = 0; f < frames; ++f) {
			for (int c = 0; c < 2; ++c) {
				const float in = send[f * 2 + c];
				m_lp[c] += coeff * (in - m_lp[c]);
				const float hp = in - m_lp[c];
				const float harm = std::tanh(hp * gain);
				wet[f * 2 + c] = in + harm * amt;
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
	float m_drive = 0.4f;
	float m_tone = 0.55f;
	float m_lp[2] = {0.f, 0.f};
};

} // namespace

std::unique_ptr<ISendFx> makeExciterSendFx() {
	return std::make_unique<ExciterSendFx>();
}

} // namespace audio
} // namespace rigkit
