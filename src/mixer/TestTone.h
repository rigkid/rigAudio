#pragma once

#include <atomic>
#include <cmath>

#include "mixer/ISynth.h"

namespace rigkit {
namespace audio {

/**
 * @brief Pipeline test sine (Pure Data-style "Test Audio").
 * @details Registered on the Mixer by `rigAudio::setTestTone`. Parameters are
 * atomics so the UI thread can tweak them while `render` runs on the audio
 * thread. `channel` routes the tone for speaker checks: 0 both, 1 left, 2 right.
 */
class TestToneSynth : public ISynth {
  public:
	std::atomic<float> freq{440.f};
	std::atomic<float> level{0.25f};
	std::atomic<int> channel{0}; ///< 0 = both, 1 = left, 2 = right.

	void setup(float sampleRate, int /*maxBlockFrames*/) override {
		m_sr = sampleRate > 0.f ? sampleRate : 48000.f;
	}

	void render(float* out, int frames) override {
		constexpr float kTau = 6.28318530718f;
		const float f = freq.load(std::memory_order_relaxed);
		const float g = level.load(std::memory_order_relaxed);
		const int ch = channel.load(std::memory_order_relaxed);
		const float inc = kTau * f / m_sr;
		for (int i = 0; i < frames; ++i) {
			const float s = std::sin(m_phase) * g;
			out[i * 2] = ch == 2 ? 0.f : s;
			out[i * 2 + 1] = ch == 1 ? 0.f : s;
			m_phase += inc;
			if (m_phase >= kTau) {
				m_phase -= kTau;
			}
		}
	}

	void noteOn(int /*note*/, float /*velocity*/) override {}
	void noteOff(int /*note*/) override {}
	void allNotesOff() override {}

  private:
	float m_sr = 48000.f;
	float m_phase = 0.f;
};

} // namespace audio
} // namespace rigkit
