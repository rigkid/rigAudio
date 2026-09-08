#pragma once

#include <string>

namespace rigkit {
namespace audio {

/**
 * @brief One playable synth voice/engine the Mixer renders - plain float blocks.
 * @details Fulfillments live in their own packs (rigOpen303, rigDexed, ...) or in
 * app code; rigAudio only owns the seam. The Mixer calls every method under its
 * source lock, so implementations need no locking of their own: `render` runs on
 * the audio thread, note and param calls come from Update between blocks.
 */
class ISynth {
  public:
	virtual ~ISynth() = default;

	/**
	 * @brief Prepare for rendering. Called once when added to a running Mixer
	 * and again whenever the output device (sample rate) changes.
	 * @param sampleRate Output rate in Hz.
	 * @param maxBlockFrames Largest `frames` value `render` will see.
	 */
	virtual void setup(float sampleRate, int maxBlockFrames) = 0;

	/**
	 * @brief Fill one stereo block (interleaved L R), overwriting `out`.
	 * @param out `frames * 2` floats.
	 * @param frames Frame count, never above `maxBlockFrames` from `setup`.
	 */
	virtual void render(float* out, int frames) = 0;

	/** @brief Start a note (MIDI number, velocity 0..1). */
	virtual void noteOn(int note, float velocity) = 0;
	/** @brief Release a note. */
	virtual void noteOff(int note) = 0;
	/** @brief Release everything (panic). */
	virtual void allNotesOff() = 0;

	/** @brief Set a named parameter (0..1 unless documented). False if unknown. */
	virtual bool setParam(const std::string& id, float value) {
		(void)id;
		(void)value;
		return false;
	}
	/** @brief Read a named parameter. 0 if unknown. */
	virtual float getParam(const std::string& id) const {
		(void)id;
		return 0.f;
	}
};

} // namespace audio
} // namespace rigkit
