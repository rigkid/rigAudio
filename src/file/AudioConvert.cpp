#include "file/AudioConvert.h"

#include <algorithm>
#include <cstring>

#include "miniaudio.h"

namespace rigkit {
namespace audio {

bool convertAudio(const float* in, uint64_t inFrames, int inCh, int inRate, std::vector<float>& out,
				  int outCh, int outRate) {
	out.clear();
	if (!in || inFrames == 0 || inCh <= 0 || inRate <= 0 || outCh <= 0 || outRate <= 0) {
		return false;
	}
	if (inCh == outCh && inRate == outRate) {
		out.assign(in, in + static_cast<size_t>(inFrames) * static_cast<size_t>(inCh));
		return true;
	}

	ma_data_converter_config cfg = ma_data_converter_config_init(
		ma_format_f32, ma_format_f32, static_cast<ma_uint32>(inCh), static_cast<ma_uint32>(outCh),
		static_cast<ma_uint32>(inRate), static_cast<ma_uint32>(outRate));
	ma_data_converter conv;
	if (ma_data_converter_init(&cfg, nullptr, &conv) != MA_SUCCESS) {
		return false;
	}

	ma_uint64 cap = 0;
	ma_data_converter_get_expected_output_frame_count(&conv, inFrames, &cap);
	if (cap == 0) {
		cap = inFrames;
	}
	out.resize(static_cast<size_t>(cap) * static_cast<size_t>(outCh), 0.f);
	ma_uint64 inLeft = inFrames;
	ma_uint64 outCap = cap;
	const ma_result ok =
		ma_data_converter_process_pcm_frames(&conv, in, &inLeft, out.data(), &outCap);
	ma_data_converter_uninit(&conv, nullptr);
	if (ok != MA_SUCCESS) {
		out.clear();
		return false;
	}
	out.resize(static_cast<size_t>(outCap) * static_cast<size_t>(outCh));
	return outCap > 0;
}

} // namespace audio
} // namespace rigkit
