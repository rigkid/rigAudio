#include "rigAudio.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

#include <spdlog/spdlog.h>

#include "core/RigKitEngine.h"
#include "core/pack/PackRegistry.h"
#include "core/util/MSettings.h"
#include "ecs/MEcs.h"

#include "AudioBus.h"
#include "CMusicClock.h"
#include "CMusicTransport.h"
#include "miniaudio.h"

namespace rigkit {

struct rigAudio::Capture {
	static constexpr int kRing = 4096;
	static constexpr int kCh = 2;

	ma_device device{};
	bool deviceInit = false;

	/// Shared context - device enumeration + device init on one backend.
	ma_context ctx{};
	bool ctxInit = false;
	/// IDs matching rigAudio::m_inputNames minus the leading "System Default".
	std::vector<ma_device_id> inputIds;

	// One-pole band-split state (audio thread only).
	float lpBass = 0.f;	 ///< ~200 Hz lowpass output
	float lpMid = 0.f;	 ///< ~2 kHz lowpass output
	float aBass = 0.02f; ///< coefficient set from the device sample rate
	float aMid = 0.2f;

	// Accumulators drained by update() on the main thread.
	mutable std::mutex mtx;
	double sumTotal = 0.0;
	double sumBass = 0.0;
	double sumMid = 0.0;
	double sumTreble = 0.0;
	double peak = 0.0;
	uint64_t frames = 0;

	/// Latest interleaved-as-planar PCM; written on the audio thread, read in update().
	float ring[kCh][kRing]{};
	uint32_t ringWrite = 0;
	uint32_t ringCount = 0;

	/// Opt-in record ring. Audio thread writes; update() drains (no alloc here).
	bool recording = false;
	bool recOverflow = false;
	int recChannels = 0;
	int recRate = 0;
	std::vector<float> recRing;
	uint32_t recW = 0;
	uint32_t recR = 0;
	uint32_t recCount = 0;

	/// CV capture: a second device on a DC-coupled interface (ES-8/9). Its
	/// callback runs on another thread, so it gets its own mutex + accumulators.
	ma_device cvDevice{};
	bool cvInit = false;
	mutable std::mutex cvMtx;
	double cvSum[rig::node::CvBusValues::kMaxChannels]{};
	uint64_t cvFrames = 0;
	int cvChannels = 0;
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

		const float left = in[f * channels];
		const float right = channels > 1 ? in[f * channels + 1] : left;
		const uint32_t w = cap->ringWrite;
		cap->ring[0][w] = left;
		cap->ring[1][w] = right;
		cap->ringWrite = (w + 1) % rigAudio::Capture::kRing;
		if (cap->ringCount < rigAudio::Capture::kRing) {
			++cap->ringCount;
		}
	}
	if (cap->recording && !cap->recRing.empty()) {
		const size_t n = static_cast<size_t>(frameCount) * static_cast<size_t>(channels);
		const size_t capLeft = cap->recRing.size() - static_cast<size_t>(cap->recCount);
		const size_t take = std::min(n, capLeft);
		if (take < n) {
			cap->recOverflow = true;
		}
		for (size_t i = 0; i < take; ++i) {
			cap->recRing[cap->recW] = in[i];
			cap->recW = (cap->recW + 1) % static_cast<uint32_t>(cap->recRing.size());
			++cap->recCount;
		}
	}
	cap->frames += frameCount;
}

/// CV callback: accumulate per-channel sums; update() turns them into block
/// means (= DC level, since CV moves slowly relative to a UI frame).
void cvDataCallback(ma_device* dev, void* /*output*/, const void* input, ma_uint32 frameCount) {
	auto* cap = static_cast<rigAudio::Capture*>(dev->pUserData);
	const auto* in = static_cast<const float*>(input);
	if (!cap || !in || frameCount == 0) {
		return;
	}
	const ma_uint32 stride = std::max<ma_uint32>(1, dev->capture.channels);
	const int channels =
		std::min<int>(static_cast<int>(stride), rig::node::CvBusValues::kMaxChannels);
	std::lock_guard<std::mutex> lock(cap->cvMtx);
	for (ma_uint32 f = 0; f < frameCount; ++f) {
		for (int c = 0; c < channels; ++c) {
			cap->cvSum[c] += in[f * stride + static_cast<ma_uint32>(c)];
		}
	}
	cap->cvFrames += frameCount;
	cap->cvChannels = channels;
}

constexpr int kFftN = 1024;
constexpr int kFftBins = 512;
constexpr float kPi = 3.14159265f;

void copyRingWindow(const rigAudio::Capture& cap, float out[2][kFftN]) {
	const uint32_t n = std::min(cap.ringCount, static_cast<uint32_t>(kFftN));
	const uint32_t start =
		(cap.ringWrite + rigAudio::Capture::kRing - n) % rigAudio::Capture::kRing;
	for (int ch = 0; ch < 2; ++ch) {
		for (uint32_t i = 0; i < static_cast<uint32_t>(kFftN); ++i) {
			if (i < kFftN - n) {
				out[ch][i] = 0.f;
			} else {
				const uint32_t src = (start + (i - (kFftN - n))) % rigAudio::Capture::kRing;
				out[ch][i] = cap.ring[ch][src];
			}
		}
	}
}

void fftMagnitudes(const float* x, float* mag) {
	float re[kFftN];
	float im[kFftN];
	for (int i = 0; i < kFftN; ++i) {
		const float w =
			0.5f *
			(1.f - std::cos(2.f * kPi * static_cast<float>(i) / static_cast<float>(kFftN - 1)));
		re[i] = x[i] * w;
		im[i] = 0.f;
	}
	for (int i = 1, j = 0; i < kFftN; ++i) {
		int bit = kFftN >> 1;
		for (; j & bit; bit >>= 1) {
			j ^= bit;
		}
		j ^= bit;
		if (i < j) {
			std::swap(re[i], re[j]);
			std::swap(im[i], im[j]);
		}
	}
	for (int len = 2; len <= kFftN; len <<= 1) {
		const float ang = -2.f * kPi / static_cast<float>(len);
		const float wlenRe = std::cos(ang);
		const float wlenIm = std::sin(ang);
		for (int i = 0; i < kFftN; i += len) {
			float wr = 1.f;
			float wi = 0.f;
			for (int j = 0; j < len / 2; ++j) {
				const int u = i + j;
				const int v = i + j + len / 2;
				const float vr = re[v] * wr - im[v] * wi;
				const float vi = re[v] * wi + im[v] * wr;
				re[v] = re[u] - vr;
				im[v] = im[u] - vi;
				re[u] += vr;
				im[u] += vi;
				const float nwr = wr * wlenRe - wi * wlenIm;
				wi = wr * wlenIm + wi * wlenRe;
				wr = nwr;
			}
		}
	}
	const float inv = 2.f / static_cast<float>(kFftN);
	for (int i = 0; i < kFftBins; ++i) {
		mag[i] = std::sqrt(re[i] * re[i] + im[i] * im[i]) * inv;
	}
}

} // namespace

rigAudio::rigAudio() : IPack("rigAudio") {}

rigAudio::~rigAudio() = default;

bool rigAudio::init() {
	m_cap = std::make_unique<Capture>();
	if (ma_context_init(nullptr, 0, nullptr, &m_cap->ctx) == MA_SUCCESS) {
		m_cap->ctxInit = true;
	}
	enumerateInputs();
	return true;
}

void rigAudio::setup() {
	if (auto* engine = getEngine()) {
		if (auto* settings = engine->getSettingsManager()) {
			settings->registerPreferences(
				"rigAudio.capture", "Capture", &m_prefs, [this] { applyPrefs(); }, "Audio");
			settings->registerPreferences(
				"rigAudio.playback", "Playback", &m_playbackPrefs,
				[this] {
					m_mixer.setAntialias(m_playbackPrefs.antialias);
					m_mixer.setDeviceConfig(m_playbackPrefs.sampleRateHz(),
											m_playbackPrefs.bufferFrames());
				},
				"Audio");
		}
	}
	if (!startDevice()) {
		warning("audio capture unavailable - mod.audio nodes will output 0");
	}
}

void rigAudio::enumerateInputs() {
	m_inputNames.clear();
	m_inputNames.push_back("System Default");
	if (m_cap) {
		m_cap->inputIds.clear();
		if (m_cap->ctxInit) {
			ma_device_info* infos = nullptr;
			ma_uint32 count = 0;
			if (ma_context_get_devices(&m_cap->ctx, nullptr, nullptr, &infos, &count) ==
				MA_SUCCESS) {
				for (ma_uint32 i = 0; i < count; ++i) {
					m_inputNames.emplace_back(infos[i].name);
					m_cap->inputIds.push_back(infos[i].id);
				}
			}
		}
	}
	m_inputLabels.clear();
	m_inputLabels.reserve(m_inputNames.size());
	for (const auto& name : m_inputNames) {
		m_inputLabels.push_back(name.c_str());
	}
	m_prefs.inputNames = m_inputLabels.data();
	m_prefs.inputCount = static_cast<int>(m_inputLabels.size());

	// CV device combo: "Off" + the same capture devices (indices align with
	// inputIds shifted by one, exactly like inputNames).
	m_cvNames.clear();
	m_cvNames.push_back("Off");
	for (size_t i = 1; i < m_inputNames.size(); ++i) {
		m_cvNames.push_back(m_inputNames[i]);
	}
	m_cvLabels.clear();
	m_cvLabels.reserve(m_cvNames.size());
	for (const auto& name : m_cvNames) {
		m_cvLabels.push_back(name.c_str());
	}
	m_prefs.cvNames = m_cvLabels.data();
	m_prefs.cvCount = static_cast<int>(m_cvLabels.size());
}

void rigAudio::applyPrefs() {
	m_prefs.source = std::clamp(m_prefs.source, 0, 1);
	m_prefs.inputDevice = std::clamp(m_prefs.inputDevice, 0, std::max(0, m_prefs.inputCount - 1));
	m_source = m_prefs.source == 1 ? Source::Loopback : Source::Microphone;

	// CV device is independent of the analysis capture - handle it first so a
	// CV change applies even when the main device does not restart.
	m_prefs.cvDevice = std::clamp(m_prefs.cvDevice, 0, std::max(0, m_prefs.cvCount - 1));
	if (m_prefs.cvDevice != m_activeCvDevice) {
		if (m_prefs.cvDevice > 0) {
			if (!startCvDevice()) {
				warning("CV device unavailable - mod.cv nodes will output 0");
				m_activeCvDevice = m_prefs.cvDevice; // don't retry until it changes
			}
		} else {
			stopCvDevice();
			m_activeCvDevice = 0;
		}
	}

	if (!m_running) {
		// Not capturing yet (register-time apply) - used on the next start.
		return;
	}
	const int input = m_source == Source::Microphone ? m_prefs.inputDevice : 0;
	if (m_source == m_activeSource && input == m_activeInput) {
		return;
	}
	stopDevice();
	if (!startDevice()) {
		warning("audio capture unavailable - mod.audio nodes will output 0");
	}
}

bool rigAudio::setSource(Source src) {
	m_prefs.source = src == Source::Loopback ? 1 : 0;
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
	const int input = m_source == Source::Microphone ? m_prefs.inputDevice : 0;
	if (tryStartDevice(m_source, input)) {
		return true;
	}
	if (input != 0) {
		warning("selected input device unavailable - trying the system default");
		if (tryStartDevice(m_source, 0)) {
			return true;
		}
	}
	const Source other = m_source == Source::Microphone ? Source::Loopback : Source::Microphone;
	if (m_source == Source::Microphone) {
		warning("microphone unavailable (Windows Settings > Privacy > Microphone must allow "
				"desktop apps) - trying system-audio loopback instead");
	} else {
		warning("system-audio loopback unavailable (WASAPI only) - trying the microphone instead");
	}
	if (tryStartDevice(other, 0)) {
		m_source = other;
		return true;
	}
	error("no usable audio capture device");
	m_running = false;
	return false;
}

bool rigAudio::tryStartDevice(Source src, int input) {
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
	if (!loopback && input > 0 && input <= static_cast<int>(m_cap->inputIds.size())) {
		cfg.capture.pDeviceID = &m_cap->inputIds[input - 1];
	} else {
		input = 0; // system default
	}

	if (ma_device_init(m_cap->ctxInit ? &m_cap->ctx : nullptr, &cfg, &m_cap->device) !=
		MA_SUCCESS) {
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
	m_activeSource = src;
	m_activeInput = input;
	log("capturing '" + m_deviceName + "' at " + std::to_string(m_cap->device.sampleRate) +
		" Hz (" + (loopback ? "system loopback" : "microphone") + ")");
	return true;
}

void rigAudio::stopDevice() {
	if (m_cap) {
		std::lock_guard<std::mutex> lock(m_cap->mtx);
		m_cap->recording = false;
	}
	if (m_cap && m_cap->deviceInit) {
		ma_device_uninit(&m_cap->device);
		m_cap->deviceInit = false;
	}
	m_running = false;
}

bool rigAudio::startCvDevice() {
	stopCvDevice();
	const int sel = m_prefs.cvDevice;
	if (!m_cap || sel <= 0 || sel > static_cast<int>(m_cap->inputIds.size())) {
		return false;
	}
	ma_device_config cfg = ma_device_config_init(ma_device_type_capture);
	cfg.capture.format = ma_format_f32;
	cfg.capture.channels = 0; // device native - every DC-coupled input
	cfg.sampleRate = 0;		  // device native
	cfg.dataCallback = &cvDataCallback;
	cfg.pUserData = m_cap.get();
	cfg.capture.pDeviceID = &m_cap->inputIds[sel - 1];
	if (ma_device_init(m_cap->ctxInit ? &m_cap->ctx : nullptr, &cfg, &m_cap->cvDevice) !=
		MA_SUCCESS) {
		return false;
	}
	m_cap->cvInit = true;
	if (m_cap->cvDevice.pContext->backend == ma_backend_null) {
		stopCvDevice();
		return false;
	}
	{
		std::lock_guard<std::mutex> lock(m_cap->cvMtx);
		std::fill(std::begin(m_cap->cvSum), std::end(m_cap->cvSum), 0.0);
		m_cap->cvFrames = 0;
		m_cap->cvChannels = 0;
	}
	if (ma_device_start(&m_cap->cvDevice) != MA_SUCCESS) {
		stopCvDevice();
		return false;
	}
	m_cvDeviceName = m_cap->cvDevice.capture.name;
	m_cvRunning = true;
	m_activeCvDevice = sel;
	log("CV capture '" + m_cvDeviceName + "' " + std::to_string(m_cap->cvDevice.capture.channels) +
		" ch at " + std::to_string(m_cap->cvDevice.sampleRate) +
		" Hz (disable DC-blocking filters on CV inputs)");
	return true;
}

void rigAudio::stopCvDevice() {
	if (m_cap && m_cap->cvInit) {
		ma_device_uninit(&m_cap->cvDevice);
		m_cap->cvInit = false;
	}
	m_cvRunning = false;
	m_cvDeviceName.clear();
	std::fill(std::begin(m_cvLast), std::end(m_cvLast), 0.f);
}

int rigAudio::cvChannels() const {
	if (!m_cvRunning || !m_cap) {
		return 0;
	}
	std::lock_guard<std::mutex> lock(m_cap->cvMtx);
	return m_cap->cvChannels;
}

void rigAudio::update(float deltaTime) {
	drainRecord();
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
		// Analysis-only input gain (recordings stay raw): lifts quiet mics above
		// the auto-gain noise floor below, which would otherwise pin them near 0.
		const float g = std::clamp(m_prefs.gain, 0.1f, 100.f);
		if (frames > 0) {
			const float n = static_cast<float>(frames);
			const float rms = std::sqrt(static_cast<float>(sumTotal) / n) * g;
			const float rmsBass = std::sqrt(static_cast<float>(sumBass) / n) * g;
			const float rmsMid = std::sqrt(static_cast<float>(sumMid) / n) * g;
			const float rmsTreble = std::sqrt(static_cast<float>(sumTreble) / n) * g;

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
			m_pubPeak = norm(static_cast<float>(peak) * g);
		}
		// frames == 0 (UI outpacing the audio callback): keep the last published values.
		bus.active = true;
		bus.level = m_pubLevel;
		bus.bass = m_pubBass;
		bus.mid = m_pubMid;
		bus.treble = m_pubTreble;
		bus.peak = m_pubPeak;

		rig::node::AudioSpectrum spec;
		spec.active = true;
		spec.channels = 2;
		float window[2][kFftN];
		float mag[2][kFftBins];
		{
			std::lock_guard<std::mutex> lock(m_cap->mtx);
			copyRingWindow(*m_cap, window);
		}
		float peakFft = 0.f;
		for (int ch = 0; ch < 2; ++ch) {
			fftMagnitudes(window[ch], mag[ch]);
			for (int i = 0; i < kFftBins; ++i) {
				peakFft = std::max(peakFft, mag[ch][i]);
			}
		}
		const float dt = std::max(0.f, deltaTime);
		m_refFft = std::max(m_refFft * std::exp(-dt / 4.f), 0.01f);
		m_refFft = std::max(m_refFft, peakFft);
		const float invFft = 1.f / m_refFft;
		const float waveGain = g / std::max(m_refLevel, 0.04f);
		for (int ch = 0; ch < 2; ++ch) {
			for (int i = 0; i < rig::node::AudioSpectrum::kWave; ++i) {
				const int src = i * kFftN / rig::node::AudioSpectrum::kWave;
				spec.wave[ch][i] = 0.5f + 0.5f * std::clamp(window[ch][src] * waveGain, -1.f, 1.f);
			}
			for (int i = 0; i < rig::node::AudioSpectrum::kFft; ++i) {
				const int src = i * kFftBins / rig::node::AudioSpectrum::kFft;
				const float n = std::clamp(mag[ch][src] * invFft, 0.f, 1.f);
				spec.fft[ch][i] = std::log(1.f + 8.f * n) / std::log(9.f);
			}
		}
		rig::node::setAudioSpectrum(spec);
	} else {
		rig::node::setAudioSpectrum({});
	}
	rig::node::setAudioBus(bus);

	// CV: per-channel block means -> normalized -1..1 (interface full scale,
	// ±10V on an ES-8/9). Held at the last value when the UI outpaces audio.
	rig::node::CvBusValues cv;
	if (m_cvRunning && m_cap) {
		double sums[rig::node::CvBusValues::kMaxChannels];
		uint64_t frames = 0;
		int channels = 0;
		{
			std::lock_guard<std::mutex> lock(m_cap->cvMtx);
			for (int c = 0; c < rig::node::CvBusValues::kMaxChannels; ++c) {
				sums[c] = m_cap->cvSum[c];
				m_cap->cvSum[c] = 0.0;
			}
			frames = m_cap->cvFrames;
			m_cap->cvFrames = 0;
			channels = m_cap->cvChannels;
		}
		if (frames > 0) {
			const double inv = 1.0 / static_cast<double>(frames);
			for (int c = 0; c < channels; ++c) {
				m_cvLast[c] = std::clamp(static_cast<float>(sums[c] * inv), -1.f, 1.f);
			}
		}
		cv.active = true;
		cv.channels = channels;
		for (int c = 0; c < channels; ++c) {
			cv.value[c] = m_cvLast[c];
		}
	}
	rig::node::setCvBus(cv);

	driveBeat(deltaTime);
}

void rigAudio::driveBeat(float deltaTime) {
	auto* engine = getEngine();
	MEcs* ecs = engine ? engine->getECSManager() : nullptr;
	if (!ecs) {
		m_beat.advance(deltaTime);
		return;
	}

	// An external sync writer (rigAbletonLink) already advances the transport.
	bool externallySynced = false;
	for (auto e : ecs->view<ecs::CMusicClock>()) {
		if (ecs->getComponent<ecs::CMusicClock>(e).externalSync) {
			externallySynced = true;
			break;
		}
	}

	// First transport entity is the authority ("one per scene").
	for (auto e : ecs->view<ecs::CMusicTransport>()) {
		auto& tr = ecs->getComponent<ecs::CMusicTransport>(e);
		if (!externallySynced && tr.playing && deltaTime > 0.f) {
			tr.positionBeats += deltaTime * tr.bpm / 60.f;
			if (tr.loop && tr.loopEndBeats > tr.loopStartBeats &&
				tr.positionBeats >= tr.loopEndBeats) {
				tr.positionBeats =
					tr.loopStartBeats + std::fmod(tr.positionBeats - tr.loopStartBeats,
												  tr.loopEndBeats - tr.loopStartBeats);
			}
		}
		if (!externallySynced) {
			for (auto c : ecs->view<ecs::CMusicClock>()) {
				auto& clock = ecs->getComponent<ecs::CMusicClock>(c);
				clock.phaseTicks = tr.positionBeats * static_cast<float>(clock.ticksPerQuarter);
			}
		}
		m_beat.setBeatsPerBar(tr.timeSigNum);
		m_beat.syncTo(static_cast<double>(tr.positionBeats), tr.bpm, tr.playing);
		return;
	}

	m_beat.advance(deltaTime);
}

int rigAudio::captureSampleRate() const {
	if (!m_cap || !m_cap->deviceInit) {
		return 0;
	}
	return static_cast<int>(m_cap->device.sampleRate);
}

int rigAudio::captureChannels() const {
	if (!m_cap || !m_cap->deviceInit) {
		return 0;
	}
	return static_cast<int>(std::max<ma_uint32>(1, m_cap->device.capture.channels));
}

bool rigAudio::setInputDevice(int index) {
	if (m_prefs.inputCount > 0) {
		index = std::clamp(index, 0, m_prefs.inputCount - 1);
	} else {
		index = 0;
	}
	m_prefs.inputDevice = index;
	m_prefs.source = 0;
	m_source = Source::Microphone;
	if (!m_running) {
		return true;
	}
	stopDevice();
	return startDevice();
}

bool rigAudio::startRecord(const std::string& path) {
	if (recording()) {
		return false;
	}
	if (!m_running && !startDevice()) {
		return false;
	}
	if (!m_cap || !m_cap->deviceInit) {
		return false;
	}
	const int ch = captureChannels();
	const int rate = captureSampleRate();
	if (ch <= 0 || rate <= 0) {
		return false;
	}
	const auto format = static_cast<audio::WavFormat>(std::clamp(m_prefs.recordFormat, 0, 2));
	if (!m_wav.open(path, ch, rate, format)) {
		return false;
	}
	constexpr int kRingSeconds = 16;
	std::vector<float> ring(static_cast<size_t>(rate) * static_cast<size_t>(ch) *
							static_cast<size_t>(kRingSeconds));
	std::lock_guard<std::mutex> lock(m_cap->mtx);
	m_cap->recRing.swap(ring);
	m_cap->recW = 0;
	m_cap->recR = 0;
	m_cap->recCount = 0;
	m_cap->recChannels = ch;
	m_cap->recRate = rate;
	m_cap->recOverflow = false;
	m_cap->recording = true;
	m_recordChunk.clear();
	return true;
}

bool rigAudio::recording() const {
	if (!m_cap) {
		return false;
	}
	std::lock_guard<std::mutex> lock(m_cap->mtx);
	return m_cap->recording;
}

float rigAudio::recordSeconds() const {
	if (m_wav.channels() <= 0 || m_wav.sampleRate() <= 0) {
		return 0.f;
	}
	size_t pending = 0;
	if (m_cap) {
		std::lock_guard<std::mutex> lock(m_cap->mtx);
		pending = static_cast<size_t>(m_cap->recCount);
	}
	const auto frames = m_wav.frames() + pending / static_cast<size_t>(m_wav.channels());
	return static_cast<float>(frames) / static_cast<float>(m_wav.sampleRate());
}

bool rigAudio::recordOverflow() const {
	if (!m_cap) {
		return false;
	}
	std::lock_guard<std::mutex> lock(m_cap->mtx);
	return m_cap->recOverflow;
}

bool rigAudio::recordIoError() const {
	return m_wav.failed();
}

void rigAudio::drainRecord() {
	if (!m_cap) {
		return;
	}
	std::vector<float> chunk;
	{
		std::lock_guard<std::mutex> lock(m_cap->mtx);
		if (m_cap->recCount == 0 || m_cap->recRing.empty()) {
			return;
		}
		chunk.resize(static_cast<size_t>(m_cap->recCount));
		const uint32_t n = static_cast<uint32_t>(m_cap->recRing.size());
		for (size_t i = 0; i < chunk.size(); ++i) {
			chunk[i] = m_cap->recRing[m_cap->recR];
			m_cap->recR = (m_cap->recR + 1) % n;
		}
		m_cap->recCount = 0;
	}
	if (!chunk.empty() && !m_wav.write(chunk.data(), chunk.size()) && m_wav.isOpen()) {
		spdlog::warn("rigAudio: record write failed ({})", m_wav.path());
	}
	if (!chunk.empty()) {
		m_recordChunk.insert(m_recordChunk.end(), chunk.begin(), chunk.end());
	}
}

void rigAudio::takeRecordChunk(std::vector<float>& out) {
	out.swap(m_recordChunk);
	m_recordChunk.clear();
}

bool rigAudio::takeRecord(std::string& path, int& channels, int& sampleRate) {
	path.clear();
	channels = 0;
	sampleRate = 0;
	if (m_cap) {
		std::lock_guard<std::mutex> lock(m_cap->mtx);
		m_cap->recording = false;
	}
	drainRecord();
	path = m_wav.path();
	channels = m_wav.channels();
	sampleRate = m_wav.sampleRate();
	const uint64_t frames = m_wav.frames();
	m_wav.close();
	return frames > 0 && !path.empty();
}

void rigAudio::setTestTone(bool on) {
	if (on == (m_testTone != nullptr)) {
		return;
	}
	if (on) {
		m_testStartedMixer = !m_mixer.running();
		if (m_testStartedMixer && !m_mixer.start()) {
			warning("test tone unavailable - no playback device");
			m_testStartedMixer = false;
			return;
		}
		auto tone = std::make_shared<audio::TestToneSynth>();
		tone->freq = m_testFreq;
		tone->level = m_testLevel;
		tone->channel = m_testChannel;
		m_testTone = tone;
		m_mixer.addSynth(m_testTone);
	} else {
		m_mixer.removeSynth(m_testTone);
		m_testTone.reset();
		if (m_testStartedMixer) {
			m_mixer.stop();
			m_testStartedMixer = false;
		}
	}
}

void rigAudio::setTestToneFreq(float hz) {
	m_testFreq = std::clamp(hz, 20.f, 20000.f);
	if (m_testTone) {
		m_testTone->freq = m_testFreq;
	}
}

void rigAudio::setTestToneLevel(float level01) {
	m_testLevel = std::clamp(level01, 0.f, 1.f);
	if (m_testTone) {
		m_testTone->level = m_testLevel;
	}
}

void rigAudio::setTestToneChannel(int channel) {
	m_testChannel = std::clamp(channel, 0, 2);
	if (m_testTone) {
		m_testTone->channel = m_testChannel;
	}
}

void rigAudio::cleanup() {
	setTestTone(false);
	if (auto* engine = getEngine()) {
		if (auto* settings = engine->getSettingsManager()) {
			settings->unregisterPreferences("rigAudio.capture");
			settings->unregisterPreferences("rigAudio.playback");
		}
	}
	m_mixer.stop();
	if (m_wav.isOpen()) {
		if (m_cap) {
			std::lock_guard<std::mutex> lock(m_cap->mtx);
			m_cap->recording = false;
		}
		drainRecord();
		m_wav.close();
	}
	stopDevice();
	stopCvDevice();
	if (m_cap && m_cap->ctxInit) {
		ma_context_uninit(&m_cap->ctx);
		m_cap->ctxInit = false;
	}
	rig::node::setAudioBus({});
	rig::node::setAudioSpectrum({});
	rig::node::setCvBus({});
	m_cap.reset();
}

} // namespace rigkit

namespace {
struct rigAudioRegistrar {
	rigAudioRegistrar() {
		rigkit::PackRegistry::instance().addFactory("rigAudio", []() {
			return std::shared_ptr<rigkit::IPack>(std::make_shared<rigkit::rigAudio>());
		});
	}
};
static rigAudioRegistrar rigAudio_auto_reg;
} // namespace
