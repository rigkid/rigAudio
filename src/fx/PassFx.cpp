#include "fx/FxBuiltins.h"

#include <cstring>

namespace rigkit {
namespace audio {

namespace {

class PassSendFx : public ISendFx {
  public:
	void setup(float, int) override {}
	void reset() override {}
	void process(const float* send, float* wet, int frames) override {
		std::memcpy(wet, send, static_cast<size_t>(frames) * 2 * sizeof(float));
	}
};

} // namespace

std::unique_ptr<ISendFx> makePassSendFx() {
	return std::make_unique<PassSendFx>();
}

} // namespace audio
} // namespace rigkit
