#include "fx/FxBuiltins.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {

namespace {

/**
 * @brief Linked-stereo clip ceiling - a copy until the rail.
 * @details `ceiling` 0..1 maps -12 dBFS .. 0 dBFS (default 0 dB). Below the
 * line the sample is unchanged. Above it both channels scale by
 * ceiling/peak so the image does not wander. No envelope, no delay.
 */
class CeilingFx : public ISendFx {
  public:
	void setup(float, int) override {}
	void reset() override {}

	void process(const float* send, float* wet, int frames) override {
		const float ceilDb = -12.f + std::clamp(m_ceiling, 0.f, 1.f) * 12.f;
		const float ceil = std::pow(10.f, ceilDb / 20.f);
		for (int f = 0; f < frames; ++f) {
			const float left = send[f * 2];
			const float right = send[f * 2 + 1];
			const float peak = std::max(std::fabs(left), std::fabs(right));
			if (peak > ceil && peak > 1e-12f) {
				const float g = ceil / peak;
				wet[f * 2] = left * g;
				wet[f * 2 + 1] = right * g;
			} else {
				wet[f * 2] = left;
				wet[f * 2 + 1] = right;
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "ceiling") {
			m_ceiling = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "ceiling") {
			return m_ceiling;
		}
		return 0.f;
	}

  private:
	float m_ceiling = 1.f; ///< 0 dBFS
};

} // namespace

std::unique_ptr<ISendFx> makeCeilingFx() {
	return std::make_unique<CeilingFx>();
}

} // namespace audio
} // namespace rigkit
