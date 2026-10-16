#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {

namespace {

constexpr float kHzLo = 30.f;
constexpr float kHzHi = 16000.f;
constexpr float kHzLog = 6.27914671f; ///< ln(16000/30)
constexpr float kBellQ = 1.f;

enum class EqMode { LowShelf, HighShelf, Bell };

/**
 * @brief One RBJ biquad, stereo or mid/side.
 * @details `cutoff` 0..1 maps ~30 Hz .. 16 kHz. `gain` 0..1 is about
 * -12 .. +12 dB (0.5 = 0 dB). `focus` picks the target: 0 stereo, 0.5 mid,
 * 1 side. Bell Q is 1. Stacking these is the mid/side EQ.
 */
class EqFx : public ISendFx {
  public:
	explicit EqFx(EqMode mode) : m_mode(mode) {}

	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override {
		for (int c = 0; c < 2; ++c) {
			m_x1[c] = 0.f;
			m_x2[c] = 0.f;
			m_y1[c] = 0.f;
			m_y2[c] = 0.f;
		}
	}

	void process(const float* send, float* wet, int frames) override {
		if (m_sampleRate <= 0.f || frames <= 0) {
			if (frames > 0) {
				std::memcpy(wet, send, static_cast<size_t>(frames) * 2 * sizeof(float));
			}
			return;
		}
		updateCoeffs();
		const float focus = std::clamp(m_focus, 0.f, 1.f);
		const int target = focus < 0.25f ? 0 : (focus < 0.75f ? 1 : 2);
		for (int f = 0; f < frames; ++f) {
			const float left = send[f * 2];
			const float right = send[f * 2 + 1];
			if (target == 0) {
				wet[f * 2] = tick(0, left);
				wet[f * 2 + 1] = tick(1, right);
			} else {
				const float mid = 0.5f * (left + right);
				const float side = 0.5f * (left - right);
				if (target == 1) {
					const float m = tick(0, mid);
					wet[f * 2] = m + side;
					wet[f * 2 + 1] = m - side;
				} else {
					const float s = tick(0, side);
					wet[f * 2] = mid + s;
					wet[f * 2 + 1] = mid - s;
				}
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "cutoff") {
			m_cutoff = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "gain") {
			m_gain = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "focus") {
			m_focus = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "cutoff") {
			return m_cutoff;
		}
		if (id == "gain") {
			return m_gain;
		}
		if (id == "focus") {
			return m_focus;
		}
		return 0.f;
	}

  private:
	void updateCoeffs() {
		const float nyquist = m_sampleRate * 0.45f;
		const float hz =
			std::min(kHzLo * std::exp(std::clamp(m_cutoff, 0.f, 1.f) * kHzLog), nyquist);
		const float db = (std::clamp(m_gain, 0.f, 1.f) - 0.5f) * 24.f;
		const float A = std::pow(10.f, db / 40.f);
		const float w0 = 6.2831853f * hz / m_sampleRate;
		const float cosw = std::cos(w0);
		const float sinw = std::sin(w0);
		float b0 = 1.f;
		float b1 = 0.f;
		float b2 = 0.f;
		float a0 = 1.f;
		float a1 = 0.f;
		float a2 = 0.f;
		if (m_mode == EqMode::Bell) {
			const float alpha = sinw / (2.f * kBellQ);
			b0 = 1.f + alpha * A;
			b1 = -2.f * cosw;
			b2 = 1.f - alpha * A;
			a0 = 1.f + alpha / A;
			a1 = -2.f * cosw;
			a2 = 1.f - alpha / A;
		} else {
			const float alpha = sinw * 0.5f * 1.41421356f;
			if (m_mode == EqMode::LowShelf) {
				const float twoSqrtA = 2.f * std::sqrt(A) * alpha;
				b0 = A * ((A + 1.f) - (A - 1.f) * cosw + twoSqrtA);
				b1 = 2.f * A * ((A - 1.f) - (A + 1.f) * cosw);
				b2 = A * ((A + 1.f) - (A - 1.f) * cosw - twoSqrtA);
				a0 = (A + 1.f) + (A - 1.f) * cosw + twoSqrtA;
				a1 = -2.f * ((A - 1.f) + (A + 1.f) * cosw);
				a2 = (A + 1.f) + (A - 1.f) * cosw - twoSqrtA;
			} else {
				const float twoSqrtA = 2.f * std::sqrt(A) * alpha;
				b0 = A * ((A + 1.f) + (A - 1.f) * cosw + twoSqrtA);
				b1 = -2.f * A * ((A - 1.f) + (A + 1.f) * cosw);
				b2 = A * ((A + 1.f) + (A - 1.f) * cosw - twoSqrtA);
				a0 = (A + 1.f) - (A - 1.f) * cosw + twoSqrtA;
				a1 = 2.f * ((A - 1.f) - (A + 1.f) * cosw);
				a2 = (A + 1.f) - (A - 1.f) * cosw - twoSqrtA;
			}
		}
		const float inv = 1.f / a0;
		m_b0 = b0 * inv;
		m_b1 = b1 * inv;
		m_b2 = b2 * inv;
		m_a1 = a1 * inv;
		m_a2 = a2 * inv;
	}

	float tick(int c, float in) {
		float y = m_b0 * in + m_b1 * m_x1[c] + m_b2 * m_x2[c] - m_a1 * m_y1[c] - m_a2 * m_y2[c];
		m_x2[c] = m_x1[c];
		m_x1[c] = in;
		m_y2[c] = m_y1[c];
		m_y1[c] = y;
		if (std::fabs(m_x1[c]) < 1e-20f) {
			m_x1[c] = 0.f;
		}
		if (std::fabs(m_x2[c]) < 1e-20f) {
			m_x2[c] = 0.f;
		}
		if (std::fabs(m_y1[c]) < 1e-20f) {
			m_y1[c] = 0.f;
		}
		if (std::fabs(m_y2[c]) < 1e-20f) {
			m_y2[c] = 0.f;
		}
		if (!std::isfinite(y) || !std::isfinite(m_y1[c]) || !std::isfinite(m_y2[c])) {
			m_x1[c] = 0.f;
			m_x2[c] = 0.f;
			m_y1[c] = 0.f;
			m_y2[c] = 0.f;
			y = 0.f;
		}
		return y;
	}

	EqMode m_mode = EqMode::Bell;
	float m_sampleRate = 44100.f;
	float m_cutoff = 0.56f;
	float m_gain = 0.5f;
	float m_focus = 0.f;
	float m_b0 = 1.f;
	float m_b1 = 0.f;
	float m_b2 = 0.f;
	float m_a1 = 0.f;
	float m_a2 = 0.f;
	float m_x1[2] = {0.f, 0.f};
	float m_x2[2] = {0.f, 0.f};
	float m_y1[2] = {0.f, 0.f};
	float m_y2[2] = {0.f, 0.f};
};

} // namespace

std::unique_ptr<ISendFx> makeLowShelfFx() {
	return std::make_unique<EqFx>(EqMode::LowShelf);
}

std::unique_ptr<ISendFx> makeHighShelfFx() {
	return std::make_unique<EqFx>(EqMode::HighShelf);
}

std::unique_ptr<ISendFx> makeBellFx() {
	return std::make_unique<EqFx>(EqMode::Bell);
}

} // namespace audio
} // namespace rigkit
