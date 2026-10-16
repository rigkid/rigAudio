#pragma once

#include <cstdint>

namespace rigkit {
namespace audio {

/** @brief One-hop spectral / pitch / pulse snapshot for the audio bus. */
struct AudioFeatureFrame {
	float centroid = 0.f; ///< 0..1 log brightness (~80 Hz .. 8 kHz)
	float spread = 0.f;	  ///< 0..1 bandwidth around the centroid
	float rolloff = 0.f;  ///< 0..1 frequency holding 85% of energy
	float flatness = 0.f; ///< 0 = tone, 1 = noise (timbre)
	float flux = 0.f;	  ///< 0..1 half-wave spectral change
	float hue = 0.f;	  ///< 0..1 colour from centroid (warm to cool)
	float warmth = 0.f;	  ///< 0..1 bass vs treble
	float onset = 0.f;	  ///< 1 on a detected attack this call
	float pitchHz = 0.f;
	float midi = 0.f;	///< Fractional MIDI note
	float chroma = 0.f; ///< Pitch class 0..1 (C = 0)
	float pitchConf = 0.f;
	float bpm = 0.f;
	float beatConf = 0.f; ///< Pulse stability, 0..1
	double beat = 0.0;	  ///< Running quarter-note count
	bool tempoLocked = false;
};

/**
 * @brief Hop analysis of a mono capture stream.
 * @details `push` appends samples and analyzes every 512-sample hop in a
 * 1024-sample Hann window. Spectral fields match the audio bus. Tempo and
 * beat phase are a causal predominant local pulse: a tempogram of the
 * half-wave flux (60..180 BPM), overlap-added cosine kernels about 6 s long.
 * The decision sits one hop ahead of "now", cancelling the hop delay.
 * `onset` is 1 when any hop in the call crossed the flux threshold.
 */
class AudioAnalyzer {
  public:
	static constexpr int kFrame = 1024;
	static constexpr int kHop = 512;
	static constexpr int kBins = 512;
	static constexpr int kFftBins = kBins;
	static constexpr int kWave = kFrame;

	void reset();

	/**
	 * @brief Append mono samples at `sampleRate`.
	 * @param bass Current bass meter, 0..1, for warmth.
	 * @param treble Current treble meter, 0..1, for warmth.
	 * @return Latest features. `onset` is 0 when `count` is 0.
	 */
	AudioFeatureFrame push(const float* mono, int count, float sampleRate, float bass,
						   float treble);

  private:
	static constexpr int kMaxKernel = 1201; ///< ~6 s at 96 kHz, hop 512
	static constexpr int kFluxHist = 20;

	void configure(int sampleRate);
	void analyzeHop(const float* frame, float bass, float treble, bool& onset);

	float m_hist[kFrame]{};
	int m_histFill = 0;
	int m_histPos = 0;
	int m_untilHop = kFrame;

	float m_prevMag[kBins]{};
	bool m_havePrev = false;
	float m_fluxPeak = 0.02f;
	float m_fluxHist[kFluxHist]{};
	int m_fluxCount = 0;
	int m_fluxWrite = 0;
	float m_onsetRefractory = 0.f;
	float m_lastMidi = 69.f;

	int m_srHz = 0;
	int m_N = 0;
	int m_K = 0;
	float m_hann[kMaxKernel]{};
	float m_winSum = 1.f;
	float m_act[kMaxKernel]{};
	float m_plp[kMaxKernel]{};
	double m_timeNow = 0.0;
	int m_hops = 0;
	float m_bpm = 0.f;
	float m_beatConf = 0.f;
	double m_beat = 0.0;
	float m_prevPhase = 0.f;
	bool m_havePhase = false;

	AudioFeatureFrame m_last{};
};

/** @brief Hann magnitude spectrum. `frame` is 1024 samples, `mag` receives 512 bins. */
void magnitudeSpectrum(const float* frame, float* mag);

/** @brief Autocorrelation pitch (80..1000 Hz). `n` is typically 1024. */
void detectPitch(const float* wave, int n, float sampleRate, float& hz, float& midi,
				 float& confidence);

/** @brief 12-bin chroma; returns dominant pitch-class 0..1 and writes bins. */
float dominantChroma(const float* mag, int bins, float sampleRate, float chroma[12]);

} // namespace audio
} // namespace rigkit
