#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {

namespace {

constexpr float kHzLo = 1.f;
constexpr float kHzHi = 4000.f;
constexpr float kHzLog = 8.29404964f; ///< ln(4000/1)

/**
 * @brief Ring modulator - multiply by a sine carrier.
 * @details `freq` 0..1 maps ~1 Hz .. 4 kHz. `spread` 0..1 rotates the right
 * carrier toward quadrature (0 is the same sine on both sides). Wet is the
 * product; insert mix is the dry blend.
 */
class RingModFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override { m_phase = 0.0; }

	void process(const float* send, float* wet, int frames) override {
		if (m_sampleRate <= 0.f || frames <= 0) {
			if (frames > 0) {
				std::memcpy(wet, send, static_cast<size_t>(frames) * 2 * sizeof(float));
			}
			return;
		}
		const float hz = kHzLo * std::exp(std::clamp(m_freq, 0.f, 1.f) * kHzLog);
		const float spread = std::clamp(m_spread, 0.f, 1.f);
		const double step = static_cast<double>(hz) / static_cast<double>(m_sampleRate);
		const double twoPi = 6.283185307179586;
		const double shift = static_cast<double>(spread) * 1.5707963267948966;
		for (int f = 0; f < frames; ++f) {
			const float carL = static_cast<float>(std::sin(m_phase * twoPi));
			const float carR = static_cast<float>(std::sin(m_phase * twoPi + shift));
			wet[f * 2] = send[f * 2] * carL;
			wet[f * 2 + 1] = send[f * 2 + 1] * carR;
			m_phase += step;
			if (m_phase >= 1.0) {
				m_phase -= std::floor(m_phase);
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "freq" || id == "rate") {
			m_freq = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "spread") {
			m_spread = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "freq" || id == "rate") {
			return m_freq;
		}
		if (id == "spread") {
			return m_spread;
		}
		return 0.f;
	}

  private:
	float m_sampleRate = 44100.f;
	float m_freq = 0.65f; ///< ~220 Hz
	float m_spread = 0.f;
	double m_phase = 0.0;
};

} // namespace

std::unique_ptr<ISendFx> makeRingModFx() {
	return std::make_unique<RingModFx>();
}

} // namespace audio
} // namespace rigkit
