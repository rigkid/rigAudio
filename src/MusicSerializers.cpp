#include "MusicSerializers.h"

#include "ecs/AddSerializer.h"
#include "CMusicClock.h"
#include "CMusicTransport.h"

namespace rigkit {
namespace {
using project::ordered_json;

bool serializeMusicClock(entt::registry& reg, entt::entity e, ordered_json& j) {
	if (!reg.all_of<ecs::CMusicClock>(e)) {
		return false;
	}
	const auto& c = reg.get<ecs::CMusicClock>(e);
	j["ticksPerQuarter"] = c.ticksPerQuarter;
	j["phaseTicks"] = c.phaseTicks;
	j["swingAmount"] = c.swingAmount;
	j["swingSubdiv"] = c.swingSubdiv;
	j["externalSync"] = c.externalSync;
	if (c.externalSync) {
		j["syncBeat"] = c.syncBeat;
		j["syncPhase"] = c.syncPhase;
	}
	if (c.syncPeriodBars > 0.f) {
		j["syncPeriodBars"] = c.syncPeriodBars;
	}
	return true;
}

bool deserializeMusicClock(entt::registry& reg, entt::entity e, const ordered_json& j) {
	ecs::CMusicClock c;
	c.ticksPerQuarter = j.value("ticksPerQuarter", c.ticksPerQuarter);
	c.phaseTicks = j.value("phaseTicks", c.phaseTicks);
	c.swingAmount = j.value("swingAmount", c.swingAmount);
	c.swingSubdiv = j.value("swingSubdiv", c.swingSubdiv);
	c.externalSync = j.value("externalSync", c.externalSync);
	c.syncBeat = j.value("syncBeat", c.syncBeat);
	c.syncPhase = j.value("syncPhase", c.syncPhase);
	c.syncPeriodBars = j.value("syncPeriodBars", c.syncPeriodBars);
	reg.emplace_or_replace<ecs::CMusicClock>(e, c);
	return true;
}

bool serializeMusicTransport(entt::registry& reg, entt::entity e, ordered_json& j) {
	if (!reg.all_of<ecs::CMusicTransport>(e)) {
		return false;
	}
	const auto& t = reg.get<ecs::CMusicTransport>(e);
	j["playing"] = t.playing;
	j["bpm"] = t.bpm;
	j["timeSigNum"] = t.timeSigNum;
	j["timeSigDen"] = t.timeSigDen;
	j["positionBeats"] = t.positionBeats;
	j["loop"] = t.loop;
	if (t.loop) {
		j["loopStartBeats"] = t.loopStartBeats;
		j["loopEndBeats"] = t.loopEndBeats;
	}
	return true;
}

bool deserializeMusicTransport(entt::registry& reg, entt::entity e, const ordered_json& j) {
	ecs::CMusicTransport t;
	t.playing = j.value("playing", t.playing);
	t.bpm = j.value("bpm", t.bpm);
	t.timeSigNum = j.value("timeSigNum", t.timeSigNum);
	t.timeSigDen = j.value("timeSigDen", t.timeSigDen);
	t.positionBeats = j.value("positionBeats", t.positionBeats);
	t.loop = j.value("loop", t.loop);
	t.loopStartBeats = j.value("loopStartBeats", t.loopStartBeats);
	t.loopEndBeats = j.value("loopEndBeats", t.loopEndBeats);
	reg.emplace_or_replace<ecs::CMusicTransport>(e, t);
	return true;
}

} // namespace

namespace music {

void registerProjectSerializers(project::ComponentSerializerRegistry& registry) {
	project::addSerializer<ecs::CMusicClock>(registry, "MusicClock", "rig.music.clock",
											 serializeMusicClock, deserializeMusicClock);
	project::addSerializer<ecs::CMusicTransport>(registry, "MusicTransport", "rig.music.transport",
												 serializeMusicTransport,
												 deserializeMusicTransport);
}

} // namespace music
} // namespace rigkit
