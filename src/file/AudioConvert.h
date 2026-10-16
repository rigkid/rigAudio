/**
 * @file
 * @brief Resample and remix interleaved float buffers.
 */
#pragma once

#include <cstdint>
#include <vector>

namespace rigkit {
namespace audio {

/**
 * @brief Convert `in` to `outCh` / `outRate`. False on empty input or failure.
 * @details Uses miniaudio's data converter (linear resample + simple remix).
 */
bool convertAudio(const float* in, uint64_t inFrames, int inCh, int inRate, std::vector<float>& out,
				  int outCh, int outRate);

} // namespace audio
} // namespace rigkit
