#include "fx/DelayLine.h"
#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>

namespace rigkit {
namespace audio {

namespace {

/**
 * @brief Schroeder reverb - 4 parallel combs into 3 series allpasses per channel.
 * @details Classic 44.1 kHz lengths scaled to the device rate; the right channel
 * runs slightly longer lines for stereo spread. `time` 0..1 maps to comb
 * feedback, `level` scales the wet output.
 */
class SchroederSendFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		static constexpr int kCombs44k[4] = {1116, 1188, 1277, 1356};
		static constexpr int kAllpass44k[3] = {556, 441, 341};
		static constexpr int kSpread = 23;
		const float scale = m_sampleRate / 44100.f;
		for (int c = 0; c < 2; ++c) {
			for (int i = 0; i < 4; ++i) {
				m_comb[c][i].resize(
					static_cast<int>(static_cast<float>(kCombs44k[i] + c * kSpread) * scale));
			}
			for (int i = 0; i < 3; ++i) {
				m_allpass[c][i].resize(
					static_cast<int>(static_cast<float>(kAllpass44k[i] + c * kSpread) * scale));
			}
		}
	}

	void reset() override {
		for (int c = 0; c < 2; ++c) {
			for (auto& d : m_comb[c]) {
				d.clear();
			}
			for (auto& d : m_allpass[c]) {
				d.clear();
			}
		}
	}

	void process(const float* send, float* wet, int frames) override {
		const float feedback = 0.5f + 0.48f * std::clamp(m_time, 0.f, 1.f);
		for (int f = 0; f < frames; ++f) {
			for (int c = 0; c < 2; ++c) {
				const float in = send[f * 2 + c];
				float acc = 0.f;
				for (auto& d : m_comb[c]) {
					acc += d.comb(in, feedback);
				}
				acc *= 0.25f;
				for (auto& d : m_allpass[c]) {
					acc = d.allpass(acc, 0.5f);
				}
				wet[f * 2 + c] = acc * m_level;
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "time") {
			m_time = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "level") {
			m_level = std::clamp(value, 0.f, 2.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "time") {
			return m_time;
		}
		if (id == "level") {
			return m_level;
		}
		return 0.f;
	}

  private:
	float m_sampleRate = 44100.f;
	float m_time = 0.7f;
	float m_level = 0.7f;
	DelayLine m_comb[2][4];
	DelayLine m_allpass[2][3];
};

} // namespace

std::unique_ptr<ISendFx> makeSchroederSendFx() {
	return std::make_unique<SchroederSendFx>();
}

} // namespace audio
} // namespace rigkit
