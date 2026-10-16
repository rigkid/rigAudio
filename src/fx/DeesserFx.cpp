#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {

namespace {

constexpr float kHzLo = 2000.f;
constexpr float kHzHi = 12000.f;
constexpr float kHzLog = 1.79175947f; ///< ln(12000/2000)
constexpr float kQ = 0.70710678f;	  ///< Linkwitz-Riley 24 dB/oct

/**
 * @brief Split-band de-esser - ducks sibilance in the high band.
 * @details Linkwitz-Riley 24 dB/oct split. Detects on the high mid
 * ((L+R)/2). When that envelope is over `threshold`, only the high band
 * is reduced by `amount`. `freq` 0..1 maps ~2 kHz .. 12 kHz. `threshold`
 * 0..1 is 0 .. -24 dB. `amount` 0..1 is 0 .. 12 dB of band cut.
 */
class DeesserFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override {
		for (int i = 0; i < 8; ++i) {
			m_ic1[i] = 0.f;
			m_ic2[i] = 0.f;
		}
		m_env = 0.f;
		m_gain = 1.f;
	}

	void process(const float* send, float* wet, int frames) override {
		if (m_sampleRate <= 0.f || frames <= 0) {
			if (frames > 0) {
				std::memcpy(wet, send, static_cast<size_t>(frames) * 2 * sizeof(float));
			}
			return;
		}
		const float nyquist = m_sampleRate * 0.45f;
		const float hz = std::min(kHzLo * std::exp(std::clamp(m_freq, 0.f, 1.f) * kHzLog), nyquist);
		const float g = std::tan(3.14159265f * hz / m_sampleRate);
		const float k = 1.f / kQ;
		const float a1 = 1.f / (1.f + g * (g + k));
		const float a2 = g * a1;
		const float a3 = g * a2;
		const float threshDb = -24.f * std::clamp(m_threshold, 0.f, 1.f);
		const float thresh = std::pow(10.f, threshDb / 20.f);
		const float amountDb = std::clamp(m_amount, 0.f, 1.f) * 12.f;
		const float ducked = std::pow(10.f, -amountDb / 20.f);
		const float atk = 1.f - std::exp(-1.f / (0.002f * m_sampleRate));
		const float rel = 1.f - std::exp(-1.f / (0.040f * m_sampleRate));
		for (int f = 0; f < frames; ++f) {
			float low[2];
			float high[2];
			for (int c = 0; c < 2; ++c) {
				const float in = send[f * 2 + c];
				float lp = in;
				float hp = in;
				svf(c, lp, a1, a2, a3, k, true);
				svf(c + 2, lp, a1, a2, a3, k, true);
				svf(c + 4, hp, a1, a2, a3, k, false);
				svf(c + 6, hp, a1, a2, a3, k, false);
				low[c] = lp;
				high[c] = hp;
			}
			const float detect = std::fabs(0.5f * (high[0] + high[1]));
			const float eCoeff = detect > m_env ? atk : rel;
			m_env += eCoeff * (detect - m_env);
			if (std::fabs(m_env) < 1e-20f) {
				m_env = 0.f;
			}
			const float target = m_env > thresh ? ducked : 1.f;
			const float gCoeff = target < m_gain ? atk : rel;
			m_gain += gCoeff * (target - m_gain);
			if (!std::isfinite(m_env) || !std::isfinite(m_gain)) {
				m_env = 0.f;
				m_gain = 1.f;
			}
			wet[f * 2] = low[0] + high[0] * m_gain;
			wet[f * 2 + 1] = low[1] + high[1] * m_gain;
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "freq" || id == "cutoff") {
			m_freq = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "threshold") {
			m_threshold = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "amount") {
			m_amount = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "freq" || id == "cutoff") {
			return m_freq;
		}
		if (id == "threshold") {
			return m_threshold;
		}
		if (id == "amount") {
			return m_amount;
		}
		return 0.f;
	}

  private:
	void svf(int slot, float& x, float a1, float a2, float a3, float k, bool lowpass) {
		const float v3 = x - m_ic2[slot];
		const float v1 = a1 * m_ic1[slot] + a2 * v3;
		const float v2 = m_ic2[slot] + a2 * m_ic1[slot] + a3 * v3;
		m_ic1[slot] = 2.f * v1 - m_ic1[slot];
		m_ic2[slot] = 2.f * v2 - m_ic2[slot];
		if (std::fabs(m_ic1[slot]) < 1e-20f) {
			m_ic1[slot] = 0.f;
		}
		if (std::fabs(m_ic2[slot]) < 1e-20f) {
			m_ic2[slot] = 0.f;
		}
		float out = lowpass ? v2 : (x - k * v1 - v2);
		if (!std::isfinite(out) || !std::isfinite(m_ic1[slot]) || !std::isfinite(m_ic2[slot])) {
			m_ic1[slot] = 0.f;
			m_ic2[slot] = 0.f;
			out = 0.f;
		}
		x = out;
	}

	float m_sampleRate = 44100.f;
	float m_freq = 0.613f;	  ///< ~6 kHz
	float m_threshold = 0.5f; ///< -12 dB
	float m_amount = 0.5f;	  ///< 6 dB
	float m_ic1[8] = {};
	float m_ic2[8] = {};
	float m_env = 0.f;
	float m_gain = 1.f;
};

} // namespace

std::unique_ptr<ISendFx> makeDeesserFx() {
	return std::make_unique<DeesserFx>();
}

} // namespace audio
} // namespace rigkit
