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
	 * @brief Start a one-shot / looping sample voice.
	 * @param file Decoded file; the voice keeps a reference while playing.
	 * @param gain Linear gain.
	 * @param pitch Playback speed multiplier (1 = native).
	 * @param loop Wrap at the end instead of stopping.
	 * @return Voice id for `stopVoice`, or -1 when `file` is empty.
	 */
	int play(std::shared_ptr<AudioFile> file, float gain = 1.f, float pitch = 1.f,
			 bool loop = false);
	void stopVoice(int voiceId);
	void stopAllVoices();
	/** @brief Voices currently sounding. */
	int activeVoices() const;

	/**
	 * @brief Append a registered send effect (see `createSendFx` ids).
	 * @return Borrowed pointer for parameter tweaks (owned by the Mixer), or
	 * null when the id is unknown.
	 */
	ISendFx* addSendFx(const std::string& id, float sendLevel = 1.f, float returnLevel = 1.f);
	void clearSendFx();

	void setMasterGain(float gain);
	float masterGain() const;

  private:
	std::unique_ptr<Impl> m_impl;
};

} // namespace audio
} // namespace rigkit
