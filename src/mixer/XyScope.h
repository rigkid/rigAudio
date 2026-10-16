#pragma once

/**
 * @file
 * @brief Stereo XY oscilloscope trace - left is X, right is Y.
 * @details An `ISynth` the Mixer plays on the rigAudio playback device. Callers
 * hand over polylines (mask paths, region strokes, any flattened path). The
 * audio thread only walks a finished buffer. A later DAC can play that same
 * stream; this class does not talk to one.
 */

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <glm/vec2.hpp>

#include "mixer/ISynth.h"

namespace rigkit {
namespace audio {

/**
 * @brief One drawing's polylines in a shared pixel frame.
 * @details `frameW` / `frameH` are the canvas the points were authored in
 * (Y down). Zero fits the points' own bounds.
 */
struct XyContourSet {
	std::vector<std::vector<glm::vec2>> contours;
	float frameW = 0.f;
	float frameH = 0.f;
};

/**
 * @brief Center and span that map a drawing into the scope square.
 * @details Frame size is the floor. Points past the frame grow the span so
 * they land inside the 0.92 margin instead of clamping onto the sides.
 */
struct XyScopeFit {
	float cx = 0.f;
	float cy = 0.f;
	float span = 1.f;
};

/**
 * @brief Fit that keeps in-frame drawings put and scales overflow in.
 */
XyScopeFit xyScopeFit(float frameW, float frameH,
					  const std::vector<std::vector<glm::vec2>>& contours);

/** @brief Map a canvas-pixel point into scope units (-1..1). */
glm::vec2 xyScopeFitPoint(glm::vec2 p, const XyScopeFit& fit, bool flipY);

/**
 * @brief Loop polylines as a constant-speed stereo trace.
 * @details Each set is fitted into the same square (aspect kept, Y flipped so
 * a screen-down canvas is scope-up) and concatenated. Jumps between contours,
 * and the wrap from the last point back to the first, stay a fraction of the
 * pass, so the beam moves fast and the join stays dim.
 * `traceHz` is how many times a second the whole drawing completes, blanks
 * included. A dense picture still finishes at that rate.
 *
 * `setContourSets` runs on the Update thread and may allocate. `render` does not.
 */
class XyScopeSynth : public ISynth {
  public:
	void setup(float sampleRate, int maxBlockFrames) override;
	void render(float* out, int frames) override;
	void noteOn(int note, float velocity) override;
	void noteOff(int note) override;
	void allNotesOff() override;

	/**
	 * @brief Replace the drawing. Empty clears the beam to center.
	 * @details Skips the rebuild when the points, frame, rate, and trace rate
	 * match the buffer already playing.
	 */
	void setContourSets(const std::vector<XyContourSet>& sets);

	/**
	 * @brief Replace every named layer and rebuild the trace when it changed.
	 * @details Ids line up with @p sets. A missing id is stored empty. This is
	 * the scope output: each id is one picture (chrome, text, plot).
	 */
	void setLayers(const std::vector<std::string>& ids, const std::vector<XyContourSet>& sets);

	/**
	 * @brief How many times a second the figure completes.
	 * @details Clamped to @c kMinTraceHz .. maxTraceHz(). The top is the sound
	 * card (about one point per 48 samples). The pass is that long, so the
	 * rate on the slider is the rate on the tube.
	 */
	void setTraceHz(float hz);
	float traceHz() const { return m_traceHz; }

	/** @brief Fastest figure rate @p sampleRate can still draw. */
	static float maxTraceHzFor(float sampleRate);
	float maxTraceHz() const { return maxTraceHzFor(m_sr); }
	float sampleRate() const { return m_sr; }

	static constexpr float kMinTraceHz = 5.f;
	/// DAC ceiling. Above this a figure has too few samples to hold a shape.
	static constexpr float kMaxTraceHz = 2000.f;

	/** @brief Linear output gain. */
	void setGain(float gain);
	float gain() const { return m_gain.load(std::memory_order_relaxed); }

	/**
	 * @brief Negate Y while fitting.
	 * @details On for canvas pixels (Y down). Off when points are already scope-up.
	 */
	void setFlipY(bool flip);
	bool flipY() const { return m_flipY; }

	/** @brief Frames in the loop currently playing. 0 = silence (no strokes). */
	int traceFrames() const;

  private:
	void rebuild();
	uint64_t signature() const;

	mutable std::mutex m_mtx;
	std::vector<float> m_buffer; ///< Interleaved L R, audio thread reads under m_mtx.
	int m_count = 0;			 ///< Frames in m_buffer.
	int m_cursor = 0;
	uint64_t m_sig = 0;

	std::vector<std::string> m_ids;
	std::vector<XyContourSet> m_sets;
	float m_sr = 48000.f;
	float m_traceHz = 60.f;
	std::atomic<float> m_gain{0.85f};
	bool m_flipY = true;
};

} // namespace audio
} // namespace rigkit
