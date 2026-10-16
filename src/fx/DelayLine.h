#pragma once

#include <algorithm>
#include <vector>

namespace rigkit {
namespace audio {

/// One delay line with feedback comb / allpass read-write helpers.
struct DelayLine {
	std::vector<float> buf;
	int pos = 0;

	void resize(int len) {
		buf.assign(static_cast<size_t>(std::max(1, len)), 0.f);
		pos = 0;
	}
	void clear() { std::fill(buf.begin(), buf.end(), 0.f); }
	float comb(float in, float feedback) {
		const float out = buf[pos];
		buf[pos] = in + out * feedback;
		if (++pos >= static_cast<int>(buf.size())) {
			pos = 0;
		}
		return out;
	}
	float allpass(float in, float gain) {
		const float delayed = buf[pos];
		const float out = delayed - gain * in;
		buf[pos] = in + gain * delayed;
		if (++pos >= static_cast<int>(buf.size())) {
			pos = 0;
		}
		return out;
	}
};

} // namespace audio
} // namespace rigkit
