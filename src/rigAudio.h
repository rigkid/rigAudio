#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/pack/IPack.h"

#include "AudioWriter.h"
#include "BeatClock.h"
#include "CaptureSettings.h"
#include "Mixer.h"

namespace rigkit {

/**
 * @brief Audio in and out - capture analysis, playback mixer, beat clock.
 * @details Three seams, all optional per app:
 *
 * Capture: opens a capture device (microphone) or, on Windows, a WASAPI loopback
 * of whatever the machine is playing. Source and input device are user preferences
 * (`rigAudio.capture`, "Audio" in Preferences); changing either restarts capture.
 * The audio thread runs cheap one-pole
 * band splits (~200 Hz / ~2 kHz) and keeps a short waveform ring; every UI frame
 * `update` turns those into normalized 0..1 levels (slow auto-gain so quiet and loud
 * material both land in range), a Hann-windowed FFT, and publishes both to the node
 * `AudioBus` (`mod.audio` scalars + ISF `audio` / `audioFFT` images).
 * `startRecord` / `takeRecord` streams capture to a 16-bit WAV (apps pick the path).
 *
 * Playback: `mixer()` renders registered `ISynth` sources (rigOpen303, rigDexed,
 * app-local synths) and `AudioFile` sample voices through send effects
 * (`ISendFx`: pass / schroeder / bitcrush). Idle until `mixer().start()`.
 *
 * Beat: `beat()` is a polled musical clock. When the scene has a
 * `CMusicTransport` entity that POD stays the authority - `update` advances it
 * (unless an external sync like rigAbletonLink already does) and the clock
 * follows; without one the clock free-runs on its own bpm.
 */
class rigAudio : public IPack {
  public:
	enum class Source { Microphone = 0, Loopback = 1 };

	/// Capture state + accumulators shared with the audio-thread callback.
	struct Capture;

	rigAudio();
	~rigAudio() override;

	bool init() override;
	void setup() override;
	void update(float deltaTime) override;
	void cleanup() override;

	/** @brief Switch capture source; restarts the device. Returns false if it failed. */
	bool setSource(Source src);
	Source source() const { return m_source; }

	bool capturing() const { return m_running; }
	const std::string& deviceName() const { return m_deviceName; }

	/**
	 * @brief CV capture over a DC-coupled interface (Expert Sleepers ES-8/9 etc.).
	 * @details A second, independent capture device selected by the `CV Device`
	 * preference. Every frame `update` publishes each channel's DC level
	 * (block mean, normalized -1..1 where full scale = the interface's ±10V) to
	 * the node `CvBus`; `mod.cv` nodes read it per channel. Runs alongside the
	 * mic/loopback analysis capture so audio-reactive visuals keep working.
	 */
	bool cvCapturing() const { return m_cvRunning; }
	const std::string& cvDeviceName() const { return m_cvDeviceName; }
	/** @brief Live CV channel count (0 while no CV device runs). */
	int cvChannels() const;

	/// Live user preferences (`rigAudio.capture` section, "Audio" in Preferences).
	CaptureSettings& captureSettings() { return m_prefs; }
	const CaptureSettings& captureSettings() const { return m_prefs; }

	/** @brief Playback mixer (synths, sample voices, send fx). Idle until started. */
	audio::Mixer& mixer() { return m_mixer; }

	/** @brief Polled beat clock; follows the scene `CMusicTransport` when present. */
	audio::BeatClock& beat() { return m_beat; }
	const audio::BeatClock& beat() const { return m_beat; }

	/// Last published normalized values (for UI meters).
	float level() const { return m_pubLevel; }
	float bass() const { return m_pubBass; }
	float mid() const { return m_pubMid; }
	float treble() const { return m_pubTreble; }
	float peak() const { return m_pubPeak; }

	/** @brief Capture device rate in Hz (0 until a device is open). */
	int captureSampleRate() const;
	/** @brief Capture channel count (0 until a device is open). */
	int captureChannels() const;
	/** @brief Pick a capture input (0 = system default) and restart the device. */
	bool setInputDevice(int index);

	/**
	 * @brief Start streaming capture to a 16-bit PCM WAV at `path`.
	 * @details No time cap. The audio callback writes a short ring; `update`
	 * drains it to disk (never on the audio thread). Classic RIFF tops out
	 * around 4 GiB (~6 hours stereo 48 kHz). `recordIoError` is set if a
	 * write fails; recording keeps going and those samples are dropped.
	 */
	bool startRecord(const std::string& path);
	bool recording() const;
	float recordSeconds() const;
	bool recordOverflow() const;
	bool recordIoError() const;
	/**
	 * @brief Stop recording, patch the WAV header, and return the path.
	 * @return False when nothing was written.
	 */
	bool takeRecord(std::string& path, int& channels, int& sampleRate);

  private:
	bool startDevice();
	bool tryStartDevice(Source src, int input);
	void stopDevice();
	bool startCvDevice();
	void stopCvDevice();
	void enumerateInputs();
	void applyPrefs();
	void driveBeat(float deltaTime);
	void drainRecord();

	audio::Mixer m_mixer;
	audio::BeatClock m_beat;
	std::unique_ptr<Capture> m_cap;
	audio::WavStream m_wav; ///< Take file; written only on the UI thread.
	Source m_source = Source::Microphone;
	bool m_running = false;
	std::string m_deviceName;

	CaptureSettings m_prefs;
	std::vector<std::string> m_inputNames;		///< "System Default" + capture devices.
	std::vector<const char*> m_inputLabels;		///< Stable pointers for the prefs combo.
	std::vector<std::string> m_cvNames;			///< "Off" + capture devices.
	std::vector<const char*> m_cvLabels;		///< Stable pointers for the prefs combo.
	Source m_activeSource = Source::Microphone; ///< What the running device opened.
	int m_activeInput = 0;

	bool m_cvRunning = false;
	std::string m_cvDeviceName;
	int m_activeCvDevice = 0; ///< cvNames index the running CV device opened (0 = off).
	/// Last published per-channel CV levels (held when the UI outpaces audio).
	float m_cvLast[16] = {};

	/// Slow auto-gain reference: tracks the loudest recent RMS, decays slowly,
	/// floored so room noise does not get amplified into a full-scale signal.
	float m_refLevel = 0.05f;
	float m_refFft = 0.02f;
	float m_pubLevel = 0.f;
	float m_pubBass = 0.f;
	float m_pubMid = 0.f;
	float m_pubTreble = 0.f;
	float m_pubPeak = 0.f;
};

} // namespace rigkit
