#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {

namespace {

/**
 * @brief Stereo width - scale the side channel.
 * @details Encodes mid/side, multiplies the side, then decodes. `width` 0..1
 * maps 0 (mono) .. 2x side (1). 0.5 is unity.
 */
class WidthFx : public ISendFx {
  public:
	void setup(float, int) override {}
	void reset() override {}

	void process(const float* send, float* wet, int frames) override {
		const float scale = std::clamp(m_width, 0.f, 1.f) * 2.f;
		for (int f = 0; f < frames; ++f) {
			const float left = send[f * 2];
			const float right = send[f * 2 + 1];
			const float mid = 0.5f * (left + right);
			const float side = 0.5f * (left - right) * scale;
			wet[f * 2] = mid + side;
			wet[f * 2 + 1] = mid - side;
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "width") {
			m_width = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "width") {
			return m_width;
		}
		return 0.f;
	}

  private:
	float m_width = 0.5f;
};

} // namespace

std::unique_ptr<ISendFx> makeWidthFx() {
	return std::make_unique<WidthFx>();
}

} // namespace audio
} // namespace rigkit
