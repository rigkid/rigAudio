#include "rigAudio.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>

#include <spdlog/spdlog.h>

#include "AudioBus.h"
#include "miniaudio.h"

namespace rigkit {

struct rigAudio::Capture {
	ma_device device{};
	bool deviceInit = false;

	// One-pole band-split state (audio thread only).
	float lpBass = 0.f;	 ///< ~200 Hz lowpass output
	float lpMid = 0.f;	 ///< ~2 kHz lowpass output
	float aBass = 0.02f; ///< coefficient set from the device sample rate
	float aMid = 0.2f;

	// Accumulators drained by update() on the main thread.
	std::mutex mtx;
	double sumTotal = 0.0;
	double sumBass = 0.0;
	double sumMid = 0.0;
	double sumTreble = 0.0;
	double peak = 0.0;
	uint64_t frames = 0;
};

namespace {

void audioDataCallback(ma_device* dev, void* /*output*/, const void* input, ma_uint32 frameCount) {
	auto* cap = static_cast<rigAudio::Capture*>(dev->pUserData);
	const auto* in = static_cast<const float*>(input);
	if (!cap || !in || frameCount == 0) {
		return;
	}
	const ma_uint32 channels = std::max<ma_uint32>(1, dev->capture.channels);
	std::lock_guard<std::mutex> lock(cap->mtx);
	for (ma_uint32 f = 0; f < frameCount; ++f) {
		float mono = 0.f;
		for (ma_uint32 c = 0; c < channels; ++c) {
			mono += in[f * channels + c];
		}
		mono /= static_cast<float>(channels);

		cap->lpBass += cap->aBass * (mono - cap->lpBass);
		cap->lpMid += cap->aMid * (mono - cap->lpMid);
		const float bass = cap->lpBass;
		const float mid = cap->lpMid - cap->lpBass;
		const float treble = mono - cap->lpMid;

		cap->sumTotal += static_cast<double>(mono) * mono;
		cap->sumBass += static_cast<double>(bass) * bass;
		cap->sumMid += static_cast<double>(mid) * mid;
		cap->sumTreble += static_cast<double>(treble) * treble;
		cap->peak = std::max(cap->peak, static_cast<double>(std::fabs(mono)));
	}
	cap->frames += frameCount;
}

} // namespace

rigAudio::rigAudio() : IPack("rigAudio") {}

rigAudio::~rigAudio() = default;

bool rigAudio::init() {
	m_cap = std::make_unique<Capture>();
	return true;
}

void rigAudio::setup() {
	if (!startDevice()) {
		warning("audio capture unavailable - mod.audio nodes will output 0");
	}
}

bool rigAudio::setSource(Source src) {
	if (src == m_source) {
		return true;
	}
	m_source = src;
	if (!m_running) {
		// Not capturing yet (e.g. called before setup) - applied on the next start.
		return true;
	}
	stopDevice();
	return startDevice();
}

bool rigAudio::startDevice() {
	if (tryStartDevice(m_source)) {
		return true;
	}
	const Source other = m_source == Source::Microphone ? Source::Loopback : Source::Microphone;
	if (m_source == Source::Microphone) {
		warning("microphone unavailable (Windows Settings > Privacy > Microphone must allow "
				"desktop apps) - trying system-audio loopback instead");
	} else {
		warning("system-audio loopback unavailable (WASAPI only) - trying the microphone instead");
	}
	if (tryStartDevice(other)) {
		m_source = other;
		return true;
	}
	error("no usable audio capture device");
	m_running = false;
	return false;
}

bool rigAudio::tryStartDevice(Source src) {
	if (!m_cap) {
		m_cap = std::make_unique<Capture>();
	}
	const bool loopback = src == Source::Loopback;
	ma_device_config cfg =
		ma_device_config_init(loopback ? ma_device_type_loopback : ma_device_type_capture);
	cfg.capture.format = ma_format_f32;
	cfg.capture.channels = 0; // device native
	cfg.sampleRate = 0;		  // device native
	cfg.dataCallback = &audioDataCallback;
	cfg.pUserData = m_cap.get();

	if (ma_device_init(nullptr, &cfg, &m_cap->device) != MA_SUCCESS) {
		return false;
	}
	m_cap->deviceInit = true;

	// A "successful" init on the Null backend means every real backend refused the
	// device (typically mic privacy settings). That device only produces silence.
	if (m_cap->device.pContext->backend == ma_backend_null) {
		stopDevice();
		return false;
	}

	const float sr = std::max(8000.f, static_cast<float>(m_cap->device.sampleRate));
	const float tau = 6.2831853f;
	m_cap->aBass = 1.f - std::exp(-tau * 200.f / sr);
	m_cap->aMid = 1.f - std::exp(-tau * 2000.f / sr);

	if (ma_device_start(&m_cap->device) != MA_SUCCESS) {
		stopDevice();
		return false;
	}
	m_deviceName = m_cap->device.capture.name;
	m_running = true;
	log("capturing '" + m_deviceName + "' at " + std::to_string(m_cap->device.sampleRate) +
		" Hz (" + (loopback ? "system loopback" : "microphone") + ")");
	return true;
}

void rigAudio::stopDevice() {
	if (m_cap && m_cap->deviceInit) {
		ma_device_uninit(&m_cap->device);
		m_cap->deviceInit = false;
	}
	m_running = false;
}

void rigAudio::update(float deltaTime) {
	rig::node::AudioBusValues bus;
	if (m_running && m_cap) {
		double sumTotal = 0.0, sumBass = 0.0, sumMid = 0.0, sumTreble = 0.0, peak = 0.0;
		uint64_t frames = 0;
		{
			std::lock_guard<std::mutex> lock(m_cap->mtx);
			std::swap(sumTotal, m_cap->sumTotal);
			std::swap(sumBass, m_cap->sumBass);
			std::swap(sumMid, m_cap->sumMid);
			std::swap(sumTreble, m_cap->sumTreble);
			std::swap(peak, m_cap->peak);
			frames = m_cap->frames;
			m_cap->frames = 0;
		}
		if (frames > 0) {
			const float n = static_cast<float>(frames);
			const float rms = std::sqrt(static_cast<float>(sumTotal) / n);
			const float rmsBass = std::sqrt(static_cast<float>(sumBass) / n);
			const float rmsMid = std::sqrt(static_cast<float>(sumMid) / n);
			const float rmsTreble = std::sqrt(static_cast<float>(sumTreble) / n);

			// Auto-gain: reference decays over ~6 s toward a noise floor and jumps to
			// the loudest recent RMS, so both quiet and loud material span 0..1.
			const float dt = std::max(0.f, deltaTime);
			m_refLevel = std::max(m_refLevel * std::exp(-dt / 6.f), 0.04f);
			m_refLevel = std::max(m_refLevel, rms);
			const float inv = 1.f / m_refLevel;
			auto norm = [&](float v) { return std::clamp(v * inv, 0.f, 1.f); };

			m_pubLevel = norm(rms);
			m_pubBass = norm(rmsBass);
			m_pubMid = norm(rmsMid);
			m_pubTreble = norm(rmsTreble);
			m_pubPeak = norm(static_cast<float>(peak));
		}
		// frames == 0 (UI outpacing the audio callback): keep the last published values.
		bus.active = true;
		bus.level = m_pubLevel;
		bus.bass = m_pubBass;
		bus.mid = m_pubMid;
		bus.treble = m_pubTreble;
		bus.peak = m_pubPeak;
	}
	rig::node::setAudioBus(bus);
}

void rigAudio::cleanup() {
	stopDevice();
	rig::node::setAudioBus({});
	m_cap.reset();
}

} // namespace rigkit
