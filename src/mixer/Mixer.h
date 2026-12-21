#pragma once

#include <memory>
#include <string>
#include <vector>

#include "file/AudioFile.h"
#include "fx/ISendFx.h"
#include "mixer/GainEnv.h"
#include "mixer/ISynth.h"

namespace rigkit {
namespace audio {

/**
 * @brief Stereo balance from a pan knob.
 * @param pan -1 full left, 0 center, +1 full right.
 * @details Linear balance. Center leaves both channels at full gain.
 * Hard left or hard right mutes the other channel.
 */
inline void balanceFromPan(float pan, float& left, float& right) {
	const float p = pan < -1.f ? -1.f : (pan > 1.f ? 1.f : pan);
	left = p < 0.f ? 1.f : 1.f - p;
	right = p > 0.f ? 1.f : 1.f + p;
}

/**
 * @brief Stereo playback mixer - synths, sample voices, and send effects.
 * @details Owns the miniaudio playback device (handles never leave the pack).
 * Each block: registered synths render and sum, sample voices resample-read
 * their `AudioFile`, then every send effect independently reads the mix scaled
 * by its send level and returns wet scaled by its return level (parallel
 * DAW-style sends; chain serially inside one `ISendFx` when order matters).
 * Master inserts then wet/dry-replace the bus (`addInsertFx`).
 * Apps tap the post-fader stereo output with `setOutputTap` /
 * `takeOutputTap` (fixed ring; the callback only copies).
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

	/**
	 * @brief Open playback. False when no real device starts.
	 * @details Uses the output chosen by `setOutputTarget` (null id = system
	 * default). A null miniaudio backend counts as failure - it accepts writes
	 * and plays nothing.
	 */
	bool start();
	void stop();
	bool running() const;
	/** @brief Name of the open playback device, empty while stopped. */
	std::string deviceName() const;
	/** @brief Why the last `start` failed, empty after a successful open. */
	std::string lastError() const;

	/**
	 * @brief Playback context + device id from the same enumeration.
	 * @details Both null selects the system default on a private context.
	 * `deviceId` is copied. Restarts the device when it is already running.
	 * Pass the pack's miniaudio context so the id matches the device list.
	 */
	void setOutputTarget(void* context, const void* deviceId);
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
	 * from the gate / to the end. `pan` is a stereo balance on the voice
	 * (-1 full left, 0 both channels full, +1 full right).
	 */
	struct VoiceWindow {
		double startFrame = 0.0;
		double endFrame = -1.0;
		double gateFrame = 0.0;
		double fadeInFrames = 0.0;
		double fadeOutFrames = 0.0;
		float pan = 0.f;
		std::vector<GainCmd> envelope;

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
	/** @brief Live playback-speed change (1 = native); no-op when the voice is gone. */
	void setVoicePitch(int voiceId, float pitch);
	/**
	 * @brief Live stereo balance; no-op when the voice is gone.
	 * @param pan -1 full left, 0 center, +1 full right. Center leaves both
	 *        channels at full gain (`balanceFromPan`).
	 */
	void setVoicePan(int voiceId, float pan);

	/**
	 * @brief Decaying peak of the master output (0..1). Lock-free.
	 * @details Updated on the audio thread; UI can read every frame.
	 */
	float masterLevel() const;
	/**
	 * @brief Block correlation of the post-fader L/R pair (-1..+1). Lock-free.
	 * @details +1 is mono / in phase. -1 is opposite-phase. Silence holds
	 * the last value.
	 */
	float masterCorrelation() const;
	/**
	 * @brief Decaying level of the lowpassed side (~150 Hz). Lock-free.
	 * @details The number that tracks vertical groove motion. 0..1.
	 */
	float masterVertical() const;
	/**
	 * @brief Decaying peak after IEC RIAA emphasis (3180/318/75 us). Lock-free.
	 * @details The speakers hear the flat master; this is cutter headroom. 0..1.
	 */
	float masterRiaaPeak() const;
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
	/**
	 * @brief Append an already-built send effect (packs that own the instance).
	 * @details Same send/return scaling as `addSendFx`. Takes ownership. Null @p fx
	 * is ignored. Use when the effect is not in `createSendFx` (e.g. a VST leaf).
	 */
	ISendFx* addSendFxInstance(std::unique_ptr<ISendFx> fx, float sendLevel = 1.f,
							   float returnLevel = 1.f);
	void clearSendFx();

	/**
	 * @brief Append a master-bus insert (wet/dry replace after the send chain).
	 * @details `mix` 0 keeps the dry bus; 1 replaces it with the effect output.
	 */
	ISendFx* addInsertFx(const std::string& id, float mix = 0.f);
	/**
	 * @brief Append an already-built master insert (packs that own the instance).
	 * @details Same wet/dry `mix` as `addInsertFx`. Takes ownership. Null @p fx is
	 * ignored.
	 */
	ISendFx* addInsertFxInstance(std::unique_ptr<ISendFx> fx, float mix = 0.f);
	void setInsertMix(int index, float mix);
	float insertMix(int index) const;
	ISendFx* insertFx(int index);
	int insertCount() const;
	void removeInsertFx(int index);
	void moveInsertFx(int from, int to);
	void clearInsertFx();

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

	/**
	 * @brief Tap the post-fader stereo output for a live bounce.
	 * @details On: allocates a 65536-frame ring on this thread. The audio
	 * callback copies each clamped block into it (no alloc, no extra lock).
	 * Off: waits for the in-flight callback, then the caller drains the tail
	 * with `takeOutputTap`.
	 */
	void setOutputTap(bool on);
	bool outputTap() const;
	/**
	 * @brief Interleaved stereo samples written since the last call (UI thread).
	 */
	void takeOutputTap(std::vector<float>& out);
	/** @brief True when the UI stalled past the ring and a block was dropped. */
	bool outputTapOverflow() const;

	/**
	 * @brief Copy the latest post-fader stereo frames without draining the bounce tap.
	 * @details Always written while the mixer is running. @p frames is clamped to
	 * `kPeekFrames`. Empty when the mixer has not started. Interleaved L R, -1..1.
	 */
	void copyLatestOutput(std::vector<float>& out, int frames) const;
	static constexpr int kPeekFrames = 1024;

  private:
	std::unique_ptr<Impl> m_impl;
};

} // namespace audio
} // namespace rigkit
