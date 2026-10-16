/**
 * @file
 * @brief Write decoded float buffers to WAV (PCM or float), and downmix to mono.
 */
#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace rigkit {
namespace audio {

/**
 * @brief Sample storage for written WAVs.
 * @details How each float sample lands in the file: 16-bit PCM is the small
 * universal default, 24-bit PCM keeps more headroom, 32-bit float stores the
 * mixer's native samples losslessly (twice the disk of 16-bit). Every common
 * decoder (including this pack's `AudioFile::load`) reads all three.
 */
enum class WavFormat { Pcm16 = 0, Pcm24 = 1, Float32 = 2 };

/**
 * @brief Growing WAV - write while recording, patch sizes on close.
 * @details Classic RIFF (data chunk must fit 32-bit sizes, ~4 GiB - about 6
 * hours stereo 48 kHz at 16-bit, 3 at float). The audio thread must not call
 * this; Update drains a ring and writes here.
 */
class WavStream {
  public:
	WavStream() = default;
	~WavStream();
	WavStream(const WavStream&) = delete;
	WavStream& operator=(const WavStream&) = delete;

	/** @brief Create/overwrite `path`. False on bad layout or open failure. */
	bool open(const std::string& path, int channels, int sampleRate,
			  WavFormat format = WavFormat::Pcm16);
	/**
	 * @brief Append interleaved floats, converted to the open format.
	 * @param count Sample count (`frames * channels`).
	 */
	bool write(const float* samples, uint64_t count);
	/** @brief Patch RIFF sizes and close. True when the file is a complete WAV. */
	bool close();

	bool isOpen() const { return m_out.is_open(); }
	const std::string& path() const { return m_path; }
	int channels() const { return m_channels; }
	int sampleRate() const { return m_sampleRate; }
	WavFormat format() const { return m_format; }
	uint64_t frames() const { return m_frames; }
	bool failed() const { return m_failed; }

  private:
	bool patchSizes();

	std::ofstream m_out;
	std::string m_path;
	std::vector<unsigned char> m_scratch;
	int m_channels = 0;
	int m_sampleRate = 0;
	WavFormat m_format = WavFormat::Pcm16;
	uint64_t m_frames = 0;
	uint64_t m_dataBytes = 0;
	uint64_t m_lastPatch = 0;
	uint64_t m_riffBase = 0;	///< RIFF size minus the data payload (header layout).
	uint64_t m_dataSizeOfs = 0; ///< File offset of the data chunk size field.
	uint64_t m_factOfs = 0;		///< File offset of the fact frame count (float only; 0 = none).
	bool m_failed = false;
};

/**
 * @brief Write interleaved float samples as a classic WAV.
 * @details PCM formats clamp to [-1, 1] and convert in chunks. Does not use
 * miniaudio encoding (that stays compiled out). Fails when the data chunk
 * would not fit a 32-bit RIFF size.
 * @return False on empty input, bad layout, or write failure.
 */
bool saveWav(const std::string& path, const float* samples, uint64_t frames, int channels,
			 int sampleRate, WavFormat format = WavFormat::Pcm16);

/** @brief Write 16-bit FLAC. `level` is reserved (verbatim frames). */
bool saveFlac(const std::string& path, const float* samples, uint64_t frames, int channels,
			  int sampleRate, int level = 5);

/**
 * @brief Write CBR MP3 (16-bit, 1-2 ch). `bitrateKbps` is 128/160/192/256/320.
 * @details `vbr` + `quality` reserved for a later VBR path; CBR is used now.
 */
bool saveMp3(const std::string& path, const float* samples, uint64_t frames, int channels,
			 int sampleRate, int bitrateKbps = 192, bool vbr = false, int quality = 4);

/**
 * @brief Average interleaved channels into one mono buffer of `frames` samples.
 * @details Already-mono input copies through. `out` must hold `frames` floats.
 */
void downmixToMono(const float* samples, uint64_t frames, int channels, float* out);

/** @brief Allocate a mono buffer and downmix into it. */
std::vector<float> downmixToMono(const float* samples, uint64_t frames, int channels);

} // namespace audio
} // namespace rigkit
