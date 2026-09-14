#pragma once

#include <memory>
#include <string>

#include "AudioFile.h"
#include "ISendFx.h"
#include "ISynth.h"

namespace rigkit {
namespace audio {

/**
 * @brief Stereo playback mixer - synths, sample voices, and send effects.
 * @details Owns the miniaudio playback device (handles never leave the pack).
 * Each block: registered synths render and sum, sample voices resample-read
 * their `AudioFile`, then every send effect independently reads the mix scaled
 * by its send level and returns wet scaled by its return level (parallel
 * DAW-style sends; chain serially inside one `ISendFx` when order matters).
 * All mutation goes through one lock the audio callback also takes - calls are
 * Update-thread cheap, block-boundary safe, and never allocate on the audio
 * thread.
 */
class Mixer {
  public:
	/// Largest block a synth or effect sees; device callbacks are chunked to it.
	static constexpr int kMaxBlockFrames = 512;

	/// Device + mix state shared with the audio callback (definition stays in the .cpp).
	struct Impl;

	Mixer();
	~Mixer();

	Mixer(const Mixer&) = delete;
	Mixer& operator=(const Mixer&) = delete;

	/** @brief Open the default playback device (native rate). False when none. */
	bool start();
	void stop();
	bool running() const;
	/** @brief Device rate in Hz (0 until started). */
	float sampleRate() const;

	/** @brief Add a synth to the mix; sets it up immediately when running. */
	void addSynth(std::shared_ptr<ISynth> synth);
	void removeSynth(const std::shared_ptr<ISynth>& synth);

	/**
	 * @brief File-frame window for one sample voice.
	 * @details `startFrame` is the read head (negative still means pre-roll).
	 * Silence until `gateFrame`. At `endFrame` (>= 0) the voice stops, or wraps
	 * back to the gate when `loop` is set. Equal-power fades are in file frames
	 * from the gate / to the end.
	 */
	struct VoiceWindow {
		double startFrame = 0.0;
		double endFrame = -1.0;
		double gateFrame = 0.0;
		double fadeInFrames = 0.0;
		double fadeOutFrames = 0.0;

		VoiceWindow() = default;
		VoiceWindow(double start) : startFrame(start) {}
	};

	/**
	 * @brief Start a one-shot / looping sample voice.
	 * @param file Decoded file; the voice keeps a reference while playing.
	 * @param gain Linear gain.
	 * @param pitch Playback speed multiplier (1 = native).
	 * @param loop Wrap at the window end back to the gate (or the file end
	 *        when no window) instead of stopping.
	 * @param startFrame File-frame read head. Negative means silence until 0
	 *        (sample-accurate delayed start for a later clip).
	 * @return Voice id for `stopVoice`, or -1 when `file` is empty.
	 */
	int play(std::shared_ptr<AudioFile> file, float gain = 1.f, float pitch = 1.f,
			 bool loop = false, double startFrame = 0.0);
	int play(std::shared_ptr<AudioFile> file, float gain, float pitch, bool loop,
			 const VoiceWindow& win);
	void stopVoice(int voiceId);
	void stopAllVoices();
	/** @brief Voices currently sounding. */
	int activeVoices() const;
	/** @brief File-frame read head of a voice, or -1 when it is not sounding. */
	double voicePosition(int voiceId) const;
	/** @brief Live gain change; no-op when the voice is gone. */
	void setVoiceGain(int voiceId, float gain);

	/**
	 * @brief Decaying peak of the master output (0..1). Lock-free.
	 * @details Updated on the audio thread; UI can read every frame.
	 */
	float masterLevel() const;
	/**
	 * @brief Decaying peak of one voice (0..1), or 0 when it is not sounding.
	 */
	float voiceLevel(int voiceId) const;

	/**
	 * @brief Append a registered send effect (see `createSendFx` ids).
	 * @return Borrowed pointer for parameter tweaks (owned by the Mixer), or
	 * null when the id is unknown.
	 */
	ISendFx* addSendFx(const std::string& id, float sendLevel = 1.f, float returnLevel = 1.f);
	void clearSendFx();

	void setMasterGain(float gain);
	float masterGain() const;

	/**
	 * @brief Request a device rate and period size; 0 = let the device pick.
	 * @details Applies on the next `start()` and restarts the device when it is
	 * already running (falls back to defaults if the request fails). Smaller
	 * periods lower latency; larger ones survive load - Pi installs prefer
	 * larger. The backend may adjust both; `sampleRate()` / `bufferFrames()`
	 * report what actually opened. User preference `rigAudio.playback`
	 * (Preferences > Audio > Playback).
	 * @param sampleRateHz Device rate in Hz (e.g. 48000). 0 = device native.
	 * @param bufferFrames Period size in frames (e.g. 256). 0 = backend default.
	 */
	void setDeviceConfig(int sampleRateHz, int bufferFrames);
	/** @brief Device period size in frames (0 until started). */
	int bufferFrames() const;

	/**
	 * @brief Anti-alias sample-voice resampling (default on).
	 * @details Downsampling (pitch or file rate above the device rate) folds
	 * source content above the output Nyquist back into band. On, each output
	 * sample box-averages the source frames it spans - a cheap pre-decimation
	 * lowpass that only costs when a voice actually downsamples. Off is the
	 * raw linear-interp read (brighter, aliased - the classic sampler crunch).
	 * User preference `rigAudio.playback` (Preferences > Audio > Playback).
	 */
	void setAntialias(bool on);
	bool antialias() const;

  private:
	std::unique_ptr<Impl> m_impl;
};

} // namespace audio
} // namespace rigkit
