#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/pack/IPack.h"

#include "beat/BeatClock.h"
#include "capture/CaptureSettings.h"
#include "file/AudioWriter.h"
#include "mixer/Mixer.h"
#include "mixer/PlaybackSettings.h"
#include "mixer/TestTone.h"

namespace rigkit {
namespace audio {
class XyScopeSynth;
class AudioAnalyzer;
} // namespace audio
} // namespace rigkit

namespace rigkit {

/**
 * @brief Audio in and out - capture analysis, playback mixer, beat clock.
 * @details Three seams, all optional per app:
 *
 * Capture: opens a capture device (microphone) or, on Windows, a WASAPI loopback
 * of whatever the machine is playing. Source and input device are user preferences
 * (`rigAudio.capture`, Preferences > Audio > Capture); changing either restarts capture.
 * The audio thread runs cheap one-pole
 * band splits (~200 Hz / ~2 kHz) and keeps a short waveform ring; every UI frame
 * `update` turns those into normalized 0..1 levels (slow auto-gain so quiet and loud
 * material both land in range) and a Hann spectrum for the ISF image. New samples
 * are analyzed in 512-sample hops: spectral features (centroid / spread / rolloff /
 * flatness / flux / onset / pitch / chroma) and a predominant-local-pulse beat
 * track (tempo, phase, confidence).
 * Those publish to the node `AudioBus` (`mod.audio` / `mod.note` scalars + ISF
 * `audio` / `audioFFT` images). Detected tempo fills `TempoBus` when no
 * transport is playing so `mod.beat` can lock and fire early (`ahead` / `predict`).
 * `startRecord` / `takeRecord` streams capture to a WAV (apps pick the path;
 * the "Record Format" preference picks 16 / 24-bit PCM or 32-bit float).
 *
 * Playback: `mixer()` renders registered `ISynth` sources (rigOpen303, rigDexed,
 * app-local synths) and `AudioFile` sample voices through send effects
 * (`ISendFx`: pass / schroeder / bitcrush). Idle until `mixer().start()`.
 * Device sample rate, buffer size, and anti-alias resampling are user
 * preferences (`rigAudio.playback`, Preferences > Audio > Playback).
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
	/** @brief Last ma_device_init/start failure, empty while capturing. */
	const std::string& lastError() const { return m_lastError; }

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

	/// Live user preferences (`rigAudio.capture` section, Preferences > Audio > Capture).
	CaptureSettings& captureSettings() { return m_prefs; }
	const CaptureSettings& captureSettings() const { return m_prefs; }

	/// Live user preferences (`rigAudio.playback` section, Preferences > Audio > Playback).
	PlaybackSettings& playbackSettings() { return m_playbackPrefs; }
	const PlaybackSettings& playbackSettings() const { return m_playbackPrefs; }
	/**
	 * @brief Card the XY beam plays on (`scopeDevice` in playback prefs).
	 * @details 0 = same as the main output. Any other index is that playback
	 * device. Routes a live scope immediately.
	 */
	void setScopeDevice(int index);
	int scopeDevice() const { return m_playbackPrefs.scopeDevice; }
	/**
	 * @brief Rebuild the capture and playback combo lists.
	 * @details Keeps the current selection when that card is still there.
	 * Headphones and Bluetooth endpoints appear after they connect. Does not
	 * restart a device that is still in the list.
	 */
	void refreshDevices();

	/** @brief Playback mixer (synths, sample voices, send fx). Idle until started. */
	audio::Mixer& mixer() { return m_mixer; }

	/**
	 * @brief Pipeline test tone (Pure Data-style "Test Audio").
	 * @details On: starts the playback Mixer when idle and registers a sine
	 * synth. Off: removes it and stops the Mixer again if the test started it and
	 * the XY scope is not on that device.
	 * Apps put the controls in Preferences (see KidVJ's "Audio Test" page).
	 */
	void setTestTone(bool on);
	bool testTone() const { return m_testTone != nullptr; }
	void setTestToneFreq(float hz);
	float testToneFreq() const { return m_testFreq; }
	void setTestToneLevel(float level01);
	float testToneLevel() const { return m_testLevel; }
	/** @brief Speaker routing: 0 = both, 1 = left, 2 = right. */
	void setTestToneChannel(int channel);
	int testToneChannel() const { return m_testChannel; }

	/**
	 * @brief XY oscilloscope trace (left = X, right = Y).
	 * @details On: registers `XyScopeSynth` on the playback Mixer, or on a
	 * second device when Scope Device (Preferences > Audio > Playback) names
	 * another card. Off: removes it, and stops a device this opened when
	 * nothing else is using that device. While on, Update copies published
	 * scope layers (`publishScopeLayer`) into the trace. Screen cast is a
	 * pixel receiver; this is stereo playback. Preferences > Audio > Playback
	 * > XY Scope calls this.
	 */
	void setXyScope(bool on);
	bool xyScopeOn() const { return m_xyScope != nullptr; }
	/** @brief Live synth, or null while off. */
	audio::XyScopeSynth* xyScope();
	const audio::XyScopeSynth* xyScope() const;
	/** @brief Name of the card the trace opened, empty while off or failed. */
	std::string xyScopeDeviceName() const;
	/** @brief Why the scope card failed to open, empty while it is playing. */
	std::string xyScopeDeviceError() const;
	/**
	 * @brief How many times a second the figure completes.
	 * @details 5 Hz up to the sound card (2000 Hz at 96 kHz, 1000 Hz at 48 kHz).
	 * Match one pass to the scope timebase so the figure fills the screen.
	 */
	void setXyScopeTraceHz(float hz);
	float xyScopeTraceHz() const { return m_scopeHz; }
	void setXyScopeGain(float gain);
	float xyScopeGain() const { return m_scopeGain; }

	/**
	 * @brief Tap the post-fader scope mixer (the same stereo the tube hears).
	 * @details Left is X, right is Y. Off when the scope is off. KidVJ casts
	 * this stream through rigCast; WaveTape records it.
	 */
	void setXyScopeTap(bool on);
	void takeXyScopeTap(std::vector<float>& out);
	bool xyScopeTapOverflow() const;

	/**
	 * @brief Full-scale circle on the XY scope, for lining up X and Y.
	 * @details Same role as the test tone. On replaces the trace with a circle
	 * and opens the scope when it was off. Off restores published layers, and
	 * closes the scope when this call was what opened it.
	 */
	void setScopeTestCircle(bool on);
	bool scopeTestCircle() const { return m_scopeCal; }

	/** @brief Polled beat clock; follows the scene `CMusicTransport` when present. */
	audio::BeatClock& beat() { return m_beat; }
	const audio::BeatClock& beat() const { return m_beat; }

	/// Last published normalized values (for UI meters).
	float level() const { return m_pubLevel; }
	float bass() const { return m_pubBass; }
	float mid() const { return m_pubMid; }
	float treble() const { return m_pubTreble; }
	float peak() const { return m_pubPeak; }
	/** @brief Pre-normalizer RMS / peak after input gain (0..1). Mix meters use these. */
	float rawLevel() const { return m_rawLevel; }
	float rawPeak() const { return m_rawPeak; }
	/** @brief Device peak this block before the record multiplier (0..1). */
	float inputPeak() const { return m_inputPeak; }

	/** @brief Capture device rate in Hz (0 until a device is open). */
	int captureSampleRate() const;
	/** @brief Capture channel count (0 until a device is open). */
	int captureChannels() const;
	/** @brief Pick a capture input (0 = system default) and restart the device. */
	bool setInputDevice(int index);
	/** @brief Pick a playback device to loop back (0 = system default) and restart. */
	bool setLoopbackDevice(int index);

	/**
	 * @brief Start streaming capture to a WAV at `path`.
	 * @details Sample storage follows the "Record Format" preference (16 /
	 * 24-bit PCM or 32-bit float; 16-bit default). No time cap. The audio
	 * callback writes a short ring; `update` drains it to disk (never on the
	 * audio thread). Classic RIFF tops out around 4 GiB (~6 hours stereo
	 * 48 kHz at 16-bit, ~3 at float). `recordIoError` is set if a write
	 * fails; recording keeps going and those samples are dropped.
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

	/**
	 * @brief Interleaved samples written since the last call (UI thread).
	 * @details Filled when `update` drains the record ring. Empty when idle.
	 * WaveTape uses this to grow a live clip without waiting for Stop.
	 */
	void takeRecordChunk(std::vector<float>& out);

	/**
	 * @brief Tap the open capture input without writing a take.
	 * @details While on, the capture callback copies samples into a ring.
	 * `takeMonitorChunk` returns what arrived since the last call, with the
	 * capture input gain applied. Off stops the tap.
	 * @return False when the capture device cannot be opened.
	 */
	bool setMonitor(bool on);
	bool monitor() const;
	/** @brief Interleaved samples captured since the last call (UI thread). */
	void takeMonitorChunk(std::vector<float>& out);

	/// Last capture-frame pulse. Updated in `update`, so a host reading it
	/// during its own update sees the previous frame.
	bool tempoLocked() const { return m_featLocked; }
	float detectedBpm() const { return m_featBpm; }
	float detectedBeatConfidence() const { return m_featBeatConf; }
	double detectedBeat() const { return m_featBeat; }

  private:
	bool startDevice();
	bool tryStartDevice(Source src, int input);
	void stopDevice();
	bool startCvDevice();
	void stopCvDevice();
	void enumerateInputs();
	void applyPrefs();
	void applyPlayback();
	/** @brief Device id for a playback combo index; null is the system default. */
	const void* playbackDeviceId(int comboIndex) const;
	/** @brief True when the scope trace belongs on the main playback device. */
	bool scopeSharesPlayback() const;
	/** @brief Move the live scope synth onto the card Scope Device names. */
	bool routeXyScope();
	void applyScopeTap();
	audio::Mixer& xyScopeMixer();
	const audio::Mixer& xyScopeMixer() const;
	void driveBeat(float deltaTime);
	void publishTempo();
	void drainRecord();
	void drainMonitor();

	audio::Mixer m_mixer;
	/// Second card for the XY trace. Idle while the scope shares `m_mixer`.
	audio::Mixer m_scopeOut;
	audio::BeatClock m_beat;
	std::unique_ptr<Capture> m_cap;
	audio::WavStream m_wav;			   ///< Take file; written only on the UI thread.
	std::vector<float> m_recordChunk;  ///< Samples drained since takeRecordChunk.
	std::vector<float> m_monitorChunk; ///< Samples drained since takeMonitorChunk.
	Source m_source = Source::Microphone;
	bool m_running = false;
	/// True after setup() wants a capture stream. Device pickers must retry
	/// even when the last open failed (`m_running` is false).
	bool m_captureEnabled = false;
	float m_audioStaleSec = 0.f; ///< Seconds since the callback last delivered frames.
	float m_audioRetrySec = 0.f; ///< Backoff before the next stale-device restart.
	float m_devicePollSec = 0.f; ///< Seconds since the last device-list refresh.
	std::string m_deviceName;
	std::string m_lastError;

	CaptureSettings m_prefs;
	PlaybackSettings m_playbackPrefs; ///< `rigAudio.playback`; pushed into the Mixer on change.
	std::vector<std::string> m_inputNames;		///< "System Default" + capture devices.
	std::vector<const char*> m_inputLabels;		///< Stable pointers for the prefs combo.
	std::vector<std::string> m_loopbackNames;	///< "System Default" + playback devices.
	std::vector<const char*> m_loopbackLabels;	///< Stable pointers for the prefs combo.
	std::vector<std::string> m_scopeNames;		///< "Same as output" + playback devices.
	std::vector<const char*> m_scopeLabels;		///< Stable pointers for the scope combo.
	std::vector<std::string> m_cvNames;			///< "Off" + capture devices.
	std::vector<const char*> m_cvLabels;		///< Stable pointers for the prefs combo.
	Source m_activeSource = Source::Microphone; ///< What the running device opened.
	int m_activeInput = 0;

	bool m_cvRunning = false;
	std::string m_cvDeviceName;
	int m_activeCvDevice = 0; ///< cvNames index the running CV device opened (0 = off).
	/// Last published per-channel CV levels (held when the UI outpaces audio).
	float m_cvLast[16] = {};

	/// Test tone (Preferences pipeline check).
	std::shared_ptr<audio::TestToneSynth> m_testTone;
	bool m_testStartedMixer = false;
	float m_testFreq = 440.f;
	float m_testLevel = 0.25f;
	int m_testChannel = 0;

	/// XY scope trace. On `m_mixer` or `m_scopeOut`, following Scope Device.
	std::shared_ptr<audio::XyScopeSynth> m_xyScope;
	enum class ScopeRoute { Off, Main, Own };
	ScopeRoute m_scopeRoute = ScopeRoute::Off;
	bool m_scopeStartedMixer = false;
	float m_scopeHz = 60.f;
	float m_scopeGain = 0.85f;
	bool m_scopeCal = false;
	/// Scope was off until the test circle opened it, so turning the circle off closes it.
	bool m_calStartedScope = false;
	bool m_scopeTap = false;

	/// Slow auto-gain reference: tracks the loudest recent RMS, decays slowly,
	/// floored so room noise does not get amplified into a full-scale signal.
	float m_refLevel = 0.05f;
	float m_refFft = 0.02f;
	float m_pubLevel = 0.f;
	float m_pubBass = 0.f;
	float m_pubMid = 0.f;
	float m_pubTreble = 0.f;
	float m_pubPeak = 0.f;
	float m_rawLevel = 0.f;
	float m_rawPeak = 0.f;
	float m_inputPeak = 0.f;

	std::unique_ptr<audio::AudioAnalyzer> m_analyzer;
	/// Samples of the capture ring already fed to the hop analyzer.
	uint64_t m_anaSerial = 0;
	bool m_anaArmed = false;
	bool m_featLocked = false;
	float m_featBpm = 0.f;
	float m_featBeatConf = 0.f;
	double m_featBeat = 0.0;
};

} // namespace rigkit
