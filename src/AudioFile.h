#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rigkit {
namespace audio {

/**
 * @brief One decoded audio file - interleaved float samples in memory.
 * @details Decodes WAV, FLAC and MP3 through miniaudio at the file's native
 * channel count and sample rate; the Mixer resamples on playback. Load in
 * Setup, not on the hot path - a long file allocates its full float buffer.
 */
class AudioFile {
  public:
	/** @brief Decode `filePath` into memory. Replaces any previous content. */
	bool load(const std::string& filePath);

	/**
	 * @brief Replace content with an in-memory buffer.
	 * @details `samples.size()` must be `frames * channels`. Keeps `path()`.
	 * Empty `samples` is a valid silent document. False when layout is bad.
	 */
	bool assign(std::vector<float> samples, int channels, int sampleRate);

	/**
	 * @brief Grow an existing buffer (live record). False when layout is unset
	 *        or `frames * channels` does not match.
	 * @details Reserves in multi-second chunks so a long take does not realloc
	 *        every UI frame.
	 */
	bool append(const float* samples, uint64_t frames);

	/** @brief Drop the sample buffer. */
	void unload();

	bool loaded() const { return !m_samples.empty(); }
	const std::string& path() const { return m_path; }
	/** @brief Document name for a buffer that did not come from `load`. */
	void setPath(const std::string& path) { m_path = path; }

	/** @brief Interleaved samples, `frames() * channels()` floats. */
	const float* data() const { return m_samples.data(); }
	/** @brief Mutable samples - stop mixer voices before writing. */
	float* data() { return m_samples.data(); }
	uint64_t frames() const { return m_frames; }
	int channels() const { return m_channels; }
	int sampleRate() const { return m_sampleRate; }
	float seconds() const;

	/** @brief One sample, clamped to the valid range (0 when not loaded). */
	float sample(uint64_t frame, int channel) const;

  private:
	std::vector<float> m_samples;
	std::string m_path;
	uint64_t m_frames = 0;
	int m_channels = 0;
	int m_sampleRate = 0;
};

} // namespace audio
} // namespace rigkit
