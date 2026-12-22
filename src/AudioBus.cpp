#include "AudioBus.h"

namespace rigkit {
namespace audio {
namespace {

AudioLiveBus& defaultBus() {
	static AudioLiveBus g;
	return g;
}

AudioLiveBus* g_active = nullptr;

AudioLiveBus& active() {
	return g_active ? *g_active : defaultBus();
}

} // namespace

void bindAudioLiveBus(AudioLiveBus* bus) {
	g_active = bus;
}

void setAudioBus(const AudioBusValues& v) {
	active().setAudio(v);
}

void setAudioSpectrum(const AudioSpectrum& s) {
	active().setSpectrum(s);
}

void setCvBus(const CvBusValues& v) {
	active().setCv(v);
}

void setAudioTempo(const AudioTempoSnapshot& v) {
	active().setTempo(v);
}

AudioBusValues getAudioBus() {
	return active().audio();
}

const AudioSpectrum& getAudioSpectrum() {
	return active().spectrum();
}

CvBusValues getCvBus() {
	return active().cv();
}

AudioTempoSnapshot getAudioTempo() {
	return active().tempo();
}

} // namespace audio
} // namespace rigkit
