#include "fx/FxBuiltins.h"
#include "fx/ISendFx.h"

#include <map>
#include <vector>

namespace rigkit {
namespace audio {

namespace {

std::map<std::string, SendFxCreator>& creators() {
	static std::map<std::string, SendFxCreator> map;
	return map;
}

/// Lazily register the built-ins so callers in other TUs never race static init.
bool ensureBuiltins() {
	static const bool once = []() {
		registerSendFx("pass", makePassSendFx);
		registerSendFx("highpass", makeHighpassFx);
		registerSendFx("lowpass", makeLowpassFx);
		registerSendFx("schroeder", makeSchroederSendFx);
		registerSendFx("reverb", makeSchroederSendFx);
		registerSendFx("delay", makeDelaySendFx);
		registerSendFx("exciter", makeExciterSendFx);
		registerSendFx("drive", makeDriveSendFx);
		registerSendFx("phaser", makePhaserSendFx);
		registerSendFx("bitcrush", makeBitcrushSendFx);
		registerSendFx("ellipse", makeEllipseFx);
		registerSendFx("lowshelf", makeLowShelfFx);
		registerSendFx("highshelf", makeHighShelfFx);
		registerSendFx("bell", makeBellFx);
		registerSendFx("width", makeWidthFx);
		registerSendFx("limiter", makeLimiterFx);
		registerSendFx("ceiling", makeCeilingFx);
		registerSendFx("deesser", makeDeesserFx);
		registerSendFx("ringmod", makeRingModFx);
		return true;
	}();
	return once;
}

} // namespace

std::unique_ptr<ISendFx> createSendFx(const std::string& id) {
	ensureBuiltins();
	const auto it = creators().find(id);
	return it != creators().end() ? it->second() : nullptr;
}

void registerSendFx(const std::string& id, SendFxCreator creator) {
	creators()[id] = creator;
}

std::vector<std::string> sendFxIds() {
	ensureBuiltins();
	std::vector<std::string> ids;
	ids.reserve(creators().size());
	for (const auto& [id, fn] : creators()) {
		ids.push_back(id);
	}
	return ids;
}

} // namespace audio
} // namespace rigkit
