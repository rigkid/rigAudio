#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>

namespace rigkit {
namespace audio {

namespace {

/**
 * @brief Bit/rate crusher into a resonant lowpass.
 * @details `crush` 0..1 raises sample-hold length and drops quantize depth;
 * `cutoff` 0..1 sweeps the Chamberlin SVF exponentially 40 Hz .. 18 kHz;
 * `resonance` 0..1 raises filter Q.
 */
class BitcrushSendFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override {
		m_holdCount = 0;
		for (int c = 0; c < 2; ++c) {
			m_held[c] = 0.f;
			m_low[c] = 0.f;
			m_band[c] = 0.f;
		}
	}

	void process(const float* send, float* wet, int frames) override {
		const float crush = std::clamp(m_crush, 0.f, 1.f);
		const int holdLen = 1 + static_cast<int>(crush * crush * 63.f);
		const float bits = 16.f - crush * 13.f;
		const float steps = std::exp2(bits - 1.f);
		const float hz = 40.f * std::exp(std::clamp(m_cutoff, 0.f, 1.f) * 6.109f);
		const float f1 = 2.f * std::sin(3.14159265f * std::min(hz / m_sampleRate, 0.24f));
		const float q1 = 1.f / (0.5f + std::clamp(m_resonance, 0.f, 1.f) * 7.5f);

		for (int f = 0; f < frames; ++f) {
			if (m_holdCount == 0) {
				for (int c = 0; c < 2; ++c) {
					const float in = send[f * 2 + c];
					m_held[c] = std::round(in * steps) / steps;
				}
			}
			if (++m_holdCount >= holdLen) {
				m_holdCount = 0;
			}
			for (int c = 0; c < 2; ++c) {
				m_low[c] += f1 * m_band[c];
				const float high = m_held[c] - m_low[c] - q1 * m_band[c];
				m_band[c] += f1 * high;
				wet[f * 2 + c] = m_low[c];
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "crush" || id == "bitcrush") {
			m_crush = std::clamp(value, 0.f, 1.f);
			return true;
		}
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
		if (id == "crush" || id == "bitcrush") {
			return m_crush;
		}
		if (id == "cutoff") {
			return m_cutoff;
		}
		if (id == "resonance" || id == "reso") {
			return m_resonance;
		}
		return 0.f;
	}

  private:
	float m_sampleRate = 44100.f;
	float m_crush = 0.5f;
	float m_cutoff = 1.f;
	float m_resonance = 0.f;
	int m_holdCount = 0;
	float m_held[2] = {0.f, 0.f};
	float m_low[2] = {0.f, 0.f};
	float m_band[2] = {0.f, 0.f};
};

} // namespace

std::unique_ptr<ISendFx> makeBitcrushSendFx() {
	return std::make_unique<BitcrushSendFx>();
}

} // namespace audio
} // namespace rigkit
