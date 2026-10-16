#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {

namespace {

constexpr float kRelLog = 2.99573227f; ///< ln(400/20)
constexpr float kAttackSec = 0.001f;

/**
 * @brief Linked-stereo peak limiter - ducks above a threshold.
 * @details Infinite ratio above `threshold` (0..1 = 0 .. -24 dBFS). Nothing
 * below it. One gain from max(|L|,|R|) so the image does not wander. Attack
 * is about 1 ms; `release` 0..1 maps ~20 ms .. 400 ms.
 */
class LimiterFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override { m_env = 1.f; }

	void process(const float* send, float* wet, int frames) override {
		if (m_sampleRate <= 0.f || frames <= 0) {
			if (frames > 0) {
				std::memcpy(wet, send, static_cast<size_t>(frames) * 2 * sizeof(float));
			}
			return;
		}
		const float threshDb = -24.f * std::clamp(m_threshold, 0.f, 1.f);
		const float thresh = std::pow(10.f, threshDb / 20.f);
		const float atk = 1.f - std::exp(-1.f / (kAttackSec * m_sampleRate));
		const float relMs = 20.f * std::exp(std::clamp(m_release, 0.f, 1.f) * kRelLog);
		const float rel = 1.f - std::exp(-1.f / (relMs * 0.001f * m_sampleRate));
		for (int f = 0; f < frames; ++f) {
			const float left = send[f * 2];
			const float right = send[f * 2 + 1];
			const float peak = std::max(std::fabs(left), std::fabs(right));
			const float target = peak > thresh && peak > 1e-12f ? thresh / peak : 1.f;
			const float coeff = target < m_env ? atk : rel;
			m_env += coeff * (target - m_env);
			if (std::fabs(m_env) < 1e-20f) {
				m_env = 0.f;
			}
			if (!std::isfinite(m_env)) {
				m_env = 1.f;
			}
			wet[f * 2] = left * m_env;
			wet[f * 2 + 1] = right * m_env;
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "threshold") {
			m_threshold = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "release") {
			m_release = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "threshold") {
			return m_threshold;
		}
		if (id == "release") {
			return m_release;
		}
		return 0.f;
	}

  private:
	float m_sampleRate = 44100.f;
	float m_threshold = 0.125f; ///< ~-3 dBFS
	float m_release = 0.54f;	///< ~100 ms
	float m_env = 1.f;
};

} // namespace

std::unique_ptr<ISendFx> makeLimiterFx() {
	return std::make_unique<LimiterFx>();
}

} // namespace audio
} // namespace rigkit
