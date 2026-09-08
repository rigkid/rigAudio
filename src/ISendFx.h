#pragma once

#include <memory>
#include <string>
#include <vector>

namespace rigkit {
namespace audio {

/**
 * @brief One send/return effect - reads the send bus, produces a wet signal.
 * @details The Mixer feeds each effect a copy of the master (scaled by the send
 * level) and adds the wet output back (scaled by the return level). Effects in a
 * chain run in series: each step processes the previous step's wet. All calls
 * happen under the Mixer source lock; `process` runs on the audio thread.
 */
class ISendFx {
  public:
	virtual ~ISendFx() = default;

	/** @brief Prepare buffers. Called when added to a running Mixer and on device changes. */
	virtual void setup(float sampleRate, int maxBlockFrames) = 0;

	/** @brief Clear tails and internal state; keep parameters. */
	virtual void reset() = 0;

	/**
	 * @brief Produce the wet block from the send block (both stereo interleaved).
	 * @param send `frames * 2` floats of input; do not modify.
	 * @param wet `frames * 2` floats to overwrite.
	 * @param frames Frame count, never above `maxBlockFrames` from `setup`.
	 */
	virtual void process(const float* send, float* wet, int frames) = 0;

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

using SendFxCreator = std::unique_ptr<ISendFx> (*)();

/**
 * @brief Create a registered effect by id, or null when unknown.
 * @details Built-ins: `pass` (send copied to wet), `schroeder` (comb + allpass
 * reverb; params `time`, `level`), `bitcrush` (rate/depth crush into a resonant
 * lowpass; params `crush`, `cutoff`, `resonance`).
 */
std::unique_ptr<ISendFx> createSendFx(const std::string& id);

/** @brief Register an effect creator (packs add their ids here in setup). */
void registerSendFx(const std::string& id, SendFxCreator creator);

/** @brief Ids currently registered, sorted. */
std::vector<std::string> sendFxIds();

} // namespace audio
} // namespace rigkit
