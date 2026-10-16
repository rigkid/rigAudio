#include "beat/BeatClock.h"

#include <algorithm>
#include <cmath>

namespace rigkit {
namespace audio {

void BeatClock::start() {
	m_playing = true;
}

void BeatClock::stop() {
	m_playing = false;
	m_beatsThisFrame = 0;
	m_barThisFrame = false;
}

void BeatClock::reset() {
	m_positionBeats = 0.0;
	m_beatsThisFrame = 0;
	m_barThisFrame = false;
}

void BeatClock::setBpm(float bpm) {
	m_bpm = std::clamp(bpm, kMinBpm, kMaxBpm);
}

void BeatClock::setBeatsPerBar(int beats) {
	m_beatsPerBar = std::max(1, beats);
}

float BeatClock::phase01() const {
	return static_cast<float>(m_positionBeats - std::floor(m_positionBeats));
}

void BeatClock::advance(float deltaSeconds) {
	m_beatsThisFrame = 0;
	m_barThisFrame = false;
	if (!m_playing || deltaSeconds <= 0.f) {
		return;
	}
	const double previous = m_positionBeats;
	m_positionBeats += static_cast<double>(deltaSeconds) * static_cast<double>(m_bpm) / 60.0;
	detectEdges(previous);
}

void BeatClock::syncTo(double positionBeats, float bpm, bool playing) {
	m_bpm = std::clamp(bpm, kMinBpm, kMaxBpm);
	const double previous = m_positionBeats;
	const bool wasPlaying = m_playing;
	m_playing = playing;
	m_positionBeats = positionBeats;
	m_beatsThisFrame = 0;
	m_barThisFrame = false;
	// Backward jumps (loop wrap, rewind) restart edge tracking without firing.
	if (playing && wasPlaying && positionBeats > previous) {
		detectEdges(previous);
	}
}

void BeatClock::detectEdges(double previousBeats) {
	const auto prevWhole = static_cast<long long>(std::floor(previousBeats));
	const auto nowWhole = static_cast<long long>(std::floor(m_positionBeats));
	if (nowWhole > prevWhole) {
		m_beatsThisFrame = static_cast<int>(nowWhole - prevWhole);
		m_barThisFrame = nowWhole % m_beatsPerBar == 0;
	}
}

} // namespace audio
} // namespace rigkit
