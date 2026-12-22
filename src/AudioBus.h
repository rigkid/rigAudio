#pragma once

/**
 * @file
 * @brief Live audio / CV / spectrum / tempo buses owned by **rigAudio** (no miniaudio).
 * @details Typed snapshots published once per frame on the main thread. The
 * `rigAudioBus` CMake target is this TU only, so readers (**rigNode** graph
 * eval, **rigPixelFx** audio effects, ISF hosts) link values without linking
 * capture. Ownership is an `AudioLiveBus` instance: pack-owned when
 * **rigAudio** is registered, else a process default so `rigAudioBus`-only
 * readers still work. Picture / presence / pose / host tempo stay on the
 * **rigNode** `NodeLiveBus`. Not Mixer `ISendFx` and not **rigScope** XY layers.
 */

namespace rigkit {
namespace audio {

/**
 * @brief Live audio analysis values read by `mod.audio` / `mod.note` nodes.
 * @details An audio capture pack (rigAudio) publishes these once per frame on the
 * main thread; graph eval reads them the same frame. Level / bands / peak are
 * normalized to roughly 0..1 by the publisher. Spectral fields are 0..1 control
 * values (centroid / hue / warmth / flux / onset) plus pitch as Hz / MIDI.
 * `active` is false while no capture device is running so audio nodes idle at
 * zero instead of holding a stale level.
 */
struct AudioBusValues {
	float level = 0.f;	  ///< Broadband loudness (RMS, auto-levelled)
	float peak = 0.f;	  ///< Fast peak follower
	float bass = 0.f;	  ///< Energy below ~200 Hz
	float mid = 0.f;	  ///< Energy ~200 Hz .. 2 kHz
	float treble = 0.f;	  ///< Energy above ~2 kHz
	float centroid = 0.f; ///< 0..1 spectral brightness (timbre / colour)
	float spread = 0.f;	  ///< 0..1 bandwidth around the centroid
	float rolloff = 0.f;  ///< 0..1 frequency holding 85% of energy
	float flatness = 0.f; ///< 0 = tone, 1 = noise
	float flux = 0.f;	  ///< 0..1 spectral change (onset energy)
	float hue = 0.f;	  ///< 0..1 colour from centroid (warm to cool)
	float warmth = 0.f;	  ///< 0..1 bass vs treble
	float colorR = 0.f;	  ///< Shared feedback rgba from hue + energy
	float colorG = 0.f;
	float colorB = 0.f;
	float colorA = 1.f;
	float temperature = 0.5f; ///< Shared name: same as warmth (0 cold, 1 warm)
	float onset = 0.f;		  ///< 1 on a detected attack this frame
	float pitchHz = 0.f;	  ///< Detected fundamental
	float note = 0.f;		  ///< Fractional MIDI note
	float chroma = 0.f;		  ///< Pitch class 0..1 (C = 0)
	float pitchConf = 0.f;
	bool active = false;
};

/**
 * @brief Waveform + FFT packed the way ISF hosts serve `audio` / `audioFFT`.
 * @details Two rows (L/R). Wave samples are 0.5-centered amplitude. FFT bins
 * are 0..1 magnitudes from DC (x=0) to Nyquist (last column).
 */
struct AudioSpectrum {
	static constexpr int kChannels = 2;
	static constexpr int kWave = 1024;
	static constexpr int kFft = 512;
	float wave[kChannels][kWave]{};
	float fft[kChannels][kFft]{};
	int channels = 2;
	bool active = false;

	AudioSpectrum() {
		for (int ch = 0; ch < kChannels; ++ch) {
			for (int i = 0; i < kWave; ++i) {
				wave[ch][i] = 0.5f;
			}
		}
	}
};

/**
 * @brief Live control voltages read by `mod.cv` nodes.
 * @details rigAudio driving a DC-coupled interface (e.g. Expert Sleepers ES-8/9)
 * publishes per-channel DC levels once per frame. Values are normalized -1..1
 * where full scale is the interface's CV range (+/-10V on the ES-9). `active`
 * is false while no CV device is running.
 */
struct CvBusValues {
	static constexpr int kMaxChannels = 16;
	float value[kMaxChannels]{};
	int channels = 0;
	bool active = false;
};

/**
 * @brief rigAudio's musical clock: transport beat or detected pulse.
 * @details Published every frame from the rigAudio `BeatClock` (follows
 * `CMusicTransport`) or, when no transport plays, the capture beat tracker
 * (`detected`). **rigNode** `mod.beat` / BPM-synced LFOs read this when the
 * host `TempoBusValues` on `NodeLiveBus` is not `active`; an active host
 * publish wins.
 */
struct AudioTempoSnapshot {
	double beat = 0.0; ///< Running beat count (quarter notes)
	float bpm = 120.f;
	float beatsPerBar = 4.f;
	bool active = false;
	bool detected = false; ///< True when the capture beat tracker is contributing
	float confidence = 0.f;
};

/**
 * @brief One ownership home for audio / spectrum / CV / tempo slots.
 * @details Free `set*` / `get*` forward to the active instance (see
 * `bindAudioLiveBus`).
 */
class AudioLiveBus {
  public:
	void setAudio(const AudioBusValues& v) { m_audio = v; }
	void setSpectrum(const AudioSpectrum& s) { m_spectrum = s; }
	void setCv(const CvBusValues& v) { m_cv = v; }
	void setTempo(const AudioTempoSnapshot& v) { m_tempo = v; }

	AudioBusValues audio() const { return m_audio; }
	const AudioSpectrum& spectrum() const { return m_spectrum; }
	CvBusValues cv() const { return m_cv; }
	AudioTempoSnapshot tempo() const { return m_tempo; }

	void clear() {
		m_audio = {};
		m_spectrum = {};
		m_cv = {};
		m_tempo = {};
	}

  private:
	AudioBusValues m_audio;
	AudioSpectrum m_spectrum;
	CvBusValues m_cv;
	AudioTempoSnapshot m_tempo;
};

/**
 * @brief Point free functions at @p bus. Null restores the process default.
 * @details **rigAudio** binds its member in `init` / clears in `cleanup`.
 * `rigAudioBus`-only apps keep the default instance.
 */
void bindAudioLiveBus(AudioLiveBus* bus);

/** @brief Publish this frame's values (main thread, once per frame). */
void setAudioBus(const AudioBusValues& v);
void setAudioSpectrum(const AudioSpectrum& s);
void setCvBus(const CvBusValues& v);
void setAudioTempo(const AudioTempoSnapshot& v);

/** @brief Last published values (zeros / inactive when never published). */
AudioBusValues getAudioBus();
const AudioSpectrum& getAudioSpectrum();
CvBusValues getCvBus();
AudioTempoSnapshot getAudioTempo();

} // namespace audio
} // namespace rigkit
