#pragma once

#include <cstdint>

namespace rigkit {
namespace audio {

/** @brief One-frame spectral / pitch / onset snapshot for the audio bus. */
struct AudioFeatureFrame {
	float centroid = 0.f; ///< 0..1 log brightness (~80 Hz .. 8 kHz)
	float spread = 0.f;	  ///< 0..1 bandwidth around the centroid
	float rolloff = 0.f;  ///< 0..1 frequency holding 85% of energy
	float flatness = 0.f; ///< 0 = tone, 1 = noise (timbre)
	float flux = 0.f;	  ///< 0..1 half-wave spectral change
	float hue = 0.f;	  ///< 0..1 colour from centroid (warm → cool)
	float warmth = 0.f;	  ///< 0..1 bass vs treble
	float onset = 0.f;	  ///< 1 on a detected attack this frame
	float pitchHz = 0.f;
	float midi = 0.f;	  ///< Fractional MIDI note
	float chroma = 0.f;	  ///< Pitch class 0..1 (C = 0)
	float pitchConf = 0.f;
	float bpm = 0.f;
	float beatConf = 0.f;
	double beat = 0.0; ///< Running quarter-note count from the tracker
	bool tempoLocked = false;
};

/**
 * @brief Frame analysis over a mono window + magnitude spectrum.
 * @details Keeps previous-spectrum / onset / IOI state so flux, beats, and
 * pitch can stay stable across UI frames. `sampleRate` is the capture rate.
 */
class AudioAnalyzer {
  public:
	static constexpr int kFftBins = 512;
	static constexpr int kWave = 1024;
	static constexpr int kOnsetHist = 24;
	static constexpr int kFluxHist = 20;

	void reset();
	AudioFeatureFrame process(const float* wave, const float* mag, float sampleRate, float dt,
							  float bass, float treble);

  private:
	float m_prevMag[kFftBins]{};
	bool m_havePrev = false;
	float m_fluxPeak = 0.02f;
	float m_fluxHist[kFluxHist]{};
	int m_fluxCount = 0;
	int m_fluxWrite = 0;
	float m_onsetRefractory = 0.f;
	float m_onsetTimes[kOnsetHist]{};
	int m_onsetCount = 0;
	int m_onsetWrite = 0;
	float m_time = 0.f;
	float m_bpm = 0.f;
	float m_beatConf = 0.f;
	double m_beat = 0.0;
	float m_lastMidi = 69.f;
};

/** @brief Autocorrelation pitch (80..1000 Hz). `n` is typically 1024. */
void detectPitch(const float* wave, int n, float sampleRate, float& hz, float& midi,
				 float& confidence);

/** @brief 12-bin chroma; returns dominant pitch-class 0..1 and writes bins. */
float dominantChroma(const float* mag, int bins, float sampleRate, float chroma[12]);

} // namespace audio
} // namespace rigkit
