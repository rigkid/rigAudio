#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace rigkit {
namespace audio {

namespace {

/**
 * @brief Stereo delay with ping-pong feedback.
 * @details `time` 0..1 maps exponentially ~20 ms .. 1.5 s. `feedback` 0..1 is
 * the regenerating echo (capped below unity). Wet is the delayed signal only.
 */
class DelaySendFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		const int n = std::max(8, static_cast<int>(kMaxSec * m_sampleRate) + 4);
		for (int c = 0; c < 2; ++c) {
			m_buf[c].assign(static_cast<size_t>(n), 0.f);
		}
		m_w = 0;
	}

	void reset() override {
		for (auto& b : m_buf) {
			std::fill(b.begin(), b.end(), 0.f);
		}
		m_w = 0;
	}

	void process(const float* send, float* wet, int frames) override {
		if (m_buf[0].empty()) {
			std::memset(wet, 0, static_cast<size_t>(frames) * 2 * sizeof(float));
			return;
		}
		const int n = static_cast<int>(m_buf[0].size());
		const float t = std::clamp(m_time, 0.f, 1.f);
		const float ms = 20.f * std::exp(t * 4.317488f);
		const float delay = std::clamp(ms * 0.001f * m_sampleRate, 1.f, static_cast<float>(n - 2));
		const float fb = std::clamp(m_feedback, 0.f, 1.f) * 0.97f;
		for (int f = 0; f < frames; ++f) {
			const float dL = read(0, delay, n);
			const float dR = read(1, delay, n);
			wet[f * 2] = dL;
			wet[f * 2 + 1] = dR;
			m_buf[0][static_cast<size_t>(m_w)] = send[f * 2] + dR * fb;
			m_buf[1][static_cast<size_t>(m_w)] = send[f * 2 + 1] + dL * fb;
			if (++m_w >= n) {
				m_w = 0;
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "time") {
			m_time = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "feedback") {
			m_feedback = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "time") {
			return m_time;
		}
		if (id == "feedback") {
			return m_feedback;
		}
		return 0.f;
	}

  private:
	static constexpr float kMaxSec = 2.f;

	float read(int ch, float delaySamp, int n) const {
		float pos = static_cast<float>(m_w) - delaySamp;
		while (pos < 0.f) {
			pos += static_cast<float>(n);
		}
		const int i0 = static_cast<int>(pos) % n;
		const int i1 = i0 + 1 < n ? i0 + 1 : 0;
		const float frac = pos - std::floor(pos);
		return m_buf[ch][static_cast<size_t>(i0)] +
			   (m_buf[ch][static_cast<size_t>(i1)] - m_buf[ch][static_cast<size_t>(i0)]) * frac;
	}

	float m_sampleRate = 44100.f;
	float m_time = 0.4f;
	float m_feedback = 0.35f;
	std::vector<float> m_buf[2];
	int m_w = 0;
};

} // namespace

std::unique_ptr<ISendFx> makeDelaySendFx() {
	return std::make_unique<DelaySendFx>();
}

} // namespace audio
} // namespace rigkit
