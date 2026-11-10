#include "rigAudio.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <spdlog/spdlog.h>

#include "core/RigKitEngine.h"
#include "core/pack/PackRegistry.h"
#include "core/util/MSettings.h"
#include "ecs/MEcs.h"

#include "rendering/ScopeOutput.h"
#include "AudioBus.h"
#include "CMusicClock.h"
#include "CMusicTransport.h"
#include "MusicSerializers.h"
#include "analysis/AudioFeatures.h"
#include "miniaudio.h"
#include "mixer/XyScope.h"
#include "rigProject.h"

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
	/// IDs matching rigAudio::m_loopbackNames minus the leading "System Default".
	std::vector<ma_device_id> playbackIds;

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
	/// Total frames written into the ring (audio thread, under mtx).
	uint64_t ringSerial = 0;

	/// Opt-in record ring. Audio thread writes; update() drains (no alloc here).
	bool recording = false;
	bool recOverflow = false;
	int recChannels = 0;
	int recRate = 0;
	std::vector<float> recRing;
	uint32_t recW = 0;
	uint32_t recR = 0;
	uint32_t recCount = 0;

	/// Live-mic tap. Same shape as the record ring, independent of it.
	bool monitoring = false;
	bool monOverflow = false;
	std::vector<float> monRing;
	uint32_t monW = 0;
	uint32_t monR = 0;
	uint32_t monCount = 0;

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
		// Loudest channel, not an average: USB mixers often have 4–8 ch with
		// signal on one pair and silence on the rest. Averaging buries it.
		float mono = in[f * channels];
		for (ma_uint32 c = 1; c < channels; ++c) {
			const float s = in[f * channels + c];
			if (std::fabs(s) > std::fabs(mono)) {
				mono = s;
			}
		}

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
	cap->ringSerial += frameCount;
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
	if (cap->monitoring && !cap->monRing.empty()) {
		const size_t n = static_cast<size_t>(frameCount) * static_cast<size_t>(channels);
		const size_t left = cap->monRing.size() - static_cast<size_t>(cap->monCount);
		const size_t take = std::min(n, left);
		if (take < n) {
			cap->monOverflow = true;
		}
		for (size_t i = 0; i < take; ++i) {
			cap->monRing[cap->monW] = in[i];
			cap->monW = (cap->monW + 1) % static_cast<uint32_t>(cap->monRing.size());
			++cap->monCount;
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

std::string labeledDeviceName(ma_context* ctx, ma_device_type type, const ma_device_info& basic) {
	ma_uint32 ch = 0;
	if (ctx) {
		ma_device_info detailed{};
		if (ma_context_get_device_info(ctx, type, &basic.id, &detailed) == MA_SUCCESS) {
			for (ma_uint32 i = 0; i < detailed.nativeDataFormatCount; ++i) {
				ch = std::max(ch, detailed.nativeDataFormats[i].channels);
			}
		}
	}
	std::string name = basic.name;
	if (basic.isDefault) {
		name += " *";
	}
	if (ch > 0) {
		name += " (" + std::to_string(ch) + "ch)";
	}
	return name;
}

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

} // namespace

rigAudio::rigAudio() : IPack("rigAudio") {}

rigAudio::~rigAudio() = default;

bool rigAudio::init() {
	m_cap = std::make_unique<Capture>();
#ifdef _WIN32
	ma_backend backends[] = {ma_backend_wasapi};
	if (ma_context_init(backends, 1, nullptr, &m_cap->ctx) == MA_SUCCESS) {
		m_cap->ctxInit = true;
	}
#else
	if (ma_context_init(nullptr, 0, nullptr, &m_cap->ctx) == MA_SUCCESS) {
		m_cap->ctxInit = true;
	}
#endif
	enumerateInputs();
	return true;
}

void rigAudio::setup() {
	if (auto* doc = getPack<rigProject>("rigProject")) {
		music::registerProjectSerializers(doc->serializer().registry());
		spdlog::info("[rigAudio] filed music .rig codecs");
	} else {
		spdlog::warn("[rigAudio] rigProject not loaded - music .rig codecs skipped");
	}
	m_prefs.onRescan = [this] { refreshDevices(); };
	if (auto* engine = getEngine()) {
		if (auto* settings = engine->getSettingsManager()) {
			settings->registerPreferences(
				"rigAudio.capture", "Capture", &m_prefs, [this] { applyPrefs(); }, "Audio");
			settings->registerPreferences(
				"rigAudio.playback", "Playback", &m_playbackPrefs, [this] { applyPlayback(); },
				"Audio");
		}
	}
	m_captureEnabled = true;
	if (!startDevice()) {
		warning("audio capture unavailable - mod.audio nodes will output 0");
	}
}

void rigAudio::enumerateInputs() {
	m_inputNames.clear();
	m_inputNames.push_back("System Default");
	m_loopbackNames.clear();
	m_loopbackNames.push_back("System Default");
	if (m_cap) {
		m_cap->inputIds.clear();
		m_cap->playbackIds.clear();
		if (m_cap->ctxInit) {
			ma_device_info* playInfos = nullptr;
			ma_uint32 playCount = 0;
			ma_device_info* capInfos = nullptr;
			ma_uint32 capCount = 0;
			if (ma_context_get_devices(&m_cap->ctx, &playInfos, &playCount, &capInfos, &capCount) ==
				MA_SUCCESS) {
				for (ma_uint32 i = 0; i < capCount; ++i) {
					m_inputNames.push_back(
						labeledDeviceName(&m_cap->ctx, ma_device_type_capture, capInfos[i]));
					m_cap->inputIds.push_back(capInfos[i].id);
				}
				for (ma_uint32 i = 0; i < playCount; ++i) {
					m_loopbackNames.push_back(
						labeledDeviceName(&m_cap->ctx, ma_device_type_playback, playInfos[i]));
					m_cap->playbackIds.push_back(playInfos[i].id);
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
	m_loopbackLabels.clear();
	m_loopbackLabels.reserve(m_loopbackNames.size());
	for (const auto& name : m_loopbackNames) {
		m_loopbackLabels.push_back(name.c_str());
	}
	m_prefs.loopbackNames = m_loopbackLabels.data();
	m_prefs.loopbackCount = static_cast<int>(m_loopbackLabels.size());
	m_playbackPrefs.outputNames = m_loopbackLabels.data();
	m_playbackPrefs.outputCount = static_cast<int>(m_loopbackLabels.size());
	if (m_playbackPrefs.outputCount > 0) {
		m_playbackPrefs.outputDevice =
			std::clamp(m_playbackPrefs.outputDevice, 0, m_playbackPrefs.outputCount - 1);
	}
	m_scopeNames.clear();
	m_scopeNames.push_back("Same as output");
	m_scopeNames.insert(m_scopeNames.end(), m_loopbackNames.begin(), m_loopbackNames.end());
	m_scopeLabels.clear();
	m_scopeLabels.reserve(m_scopeNames.size());
	for (const auto& name : m_scopeNames) {
		m_scopeLabels.push_back(name.c_str());
	}
	m_playbackPrefs.scopeNames = m_scopeLabels.data();
	m_playbackPrefs.scopeCount = static_cast<int>(m_scopeLabels.size());
	if (m_playbackPrefs.scopeCount > 0) {
		m_playbackPrefs.scopeDevice =
			std::clamp(m_playbackPrefs.scopeDevice, 0, m_playbackPrefs.scopeCount - 1);
	}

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

void rigAudio::refreshDevices() {
	const int oldOut = m_playbackPrefs.outputDevice;
	const int oldScope = m_playbackPrefs.scopeDevice;
	const int oldIn = m_prefs.inputDevice;
	const int oldLoop = m_prefs.loopbackDevice;
	const int oldCv = m_prefs.cvDevice;

	auto nameAt = [](const std::vector<std::string>& names, int index) -> std::string {
		if (index < 0 || index >= static_cast<int>(names.size())) {
			return {};
		}
		return names[static_cast<size_t>(index)];
	};
	auto copyId = [](const std::vector<ma_device_id>& ids, int comboIndex, ma_device_id& out) {
		if (comboIndex <= 0) {
			return false;
		}
		const int i = comboIndex - 1;
		if (i < 0 || i >= static_cast<int>(ids.size())) {
			return false;
		}
		out = ids[static_cast<size_t>(i)];
		return true;
	};
	auto matchId = [](const std::vector<ma_device_id>& ids, bool haveId, const ma_device_id& id,
					  const std::vector<std::string>& names, const std::string& name) {
		if (haveId) {
			for (size_t i = 0; i < ids.size(); ++i) {
				if (std::memcmp(&ids[i], &id, sizeof(id)) == 0) {
					return static_cast<int>(i) + 1;
				}
			}
		}
		for (int i = 0; i < static_cast<int>(names.size()); ++i) {
			if (names[static_cast<size_t>(i)] == name) {
				return i;
			}
		}
		return 0;
	};

	ma_device_id outId{};
	ma_device_id scopeId{};
	ma_device_id inId{};
	ma_device_id loopId{};
	ma_device_id cvId{};
	const bool haveOut = m_cap && copyId(m_cap->playbackIds, oldOut, outId);
	const bool haveScope =
		m_cap && oldScope > 1 && copyId(m_cap->playbackIds, oldScope - 1, scopeId);
	const bool haveIn = m_cap && copyId(m_cap->inputIds, oldIn, inId);
	const bool haveLoop = m_cap && copyId(m_cap->playbackIds, oldLoop, loopId);
	const bool haveCv = m_cap && oldCv > 0 && copyId(m_cap->inputIds, oldCv, cvId);
	const std::string outName = nameAt(m_loopbackNames, oldOut);
	const std::string scopeName = nameAt(m_scopeNames, oldScope);
	const std::string inName = nameAt(m_inputNames, oldIn);
	const std::string loopName = nameAt(m_loopbackNames, oldLoop);
	const std::string cvName = nameAt(m_cvNames, oldCv);

	enumerateInputs();

	const int newOut =
		m_cap ? matchId(m_cap->playbackIds, haveOut, outId, m_loopbackNames, outName) : 0;
	int newScope = 0;
	if (oldScope <= 0) {
		newScope = 0;
	} else if (oldScope == 1) {
		newScope = 1;
	} else {
		const int play =
			m_cap ? matchId(m_cap->playbackIds, haveScope, scopeId, m_loopbackNames, scopeName) : 0;
		newScope = play > 0 ? play + 1 : 0;
		if (newScope >= m_playbackPrefs.scopeCount) {
			newScope = 0;
		}
	}
	const int newIn = m_cap ? matchId(m_cap->inputIds, haveIn, inId, m_inputNames, inName) : 0;
	const int newLoop =
		m_cap ? matchId(m_cap->playbackIds, haveLoop, loopId, m_loopbackNames, loopName) : 0;
	int newCv = 0;
	if (oldCv > 0) {
		newCv = m_cap ? matchId(m_cap->inputIds, haveCv, cvId, m_cvNames, cvName) : 0;
	}

	m_playbackPrefs.outputDevice = newOut;
	m_playbackPrefs.scopeDevice = newScope;
	m_prefs.inputDevice = newIn;
	m_prefs.loopbackDevice = newLoop;
	m_prefs.cvDevice = newCv;

	const bool playLost = (oldOut > 0 && newOut == 0) || (oldScope > 1 && newScope == 0);
	const bool capLost =
		(oldIn > 0 && newIn == 0) || (oldLoop > 0 && newLoop == 0) || (oldCv > 0 && newCv == 0);
	if (playLost) {
		applyPlayback();
	}
	if (capLost && m_captureEnabled) {
		applyPrefs();
	}
}

const void* rigAudio::playbackDeviceId(int comboIndex) const {
	if (!m_cap || comboIndex <= 0) {
		return nullptr;
	}
	const int index = comboIndex - 1;
	if (index >= static_cast<int>(m_cap->playbackIds.size())) {
		return nullptr;
	}
	return &m_cap->playbackIds[static_cast<size_t>(index)];
}

bool rigAudio::scopeSharesPlayback() const {
	if (m_playbackPrefs.scopeDevice <= 0) {
		return true;
	}
	return (m_playbackPrefs.scopeDevice - 1) == m_playbackPrefs.outputDevice;
}

bool rigAudio::routeXyScope() {
	if (!m_xyScope) {
		return false;
	}
	const bool share = scopeSharesPlayback();
	void* ctx = (m_cap && m_cap->ctxInit) ? static_cast<void*>(&m_cap->ctx) : nullptr;
	if (!share) {
		const int combo = std::max(0, m_playbackPrefs.scopeDevice - 1);
		m_scopeOut.setOutputTarget(ctx, playbackDeviceId(combo));
		m_scopeOut.setDeviceConfig(m_playbackPrefs.sampleRateHz(), m_playbackPrefs.bufferFrames());
		if (!m_scopeOut.running() && !m_scopeOut.start()) {
			warning("XY scope unavailable - " + m_scopeOut.lastError());
			m_mixer.removeSynth(m_xyScope);
			m_scopeOut.removeSynth(m_xyScope);
			if (!m_testTone && m_scopeStartedMixer) {
				m_mixer.stop();
				m_scopeStartedMixer = false;
			}
			m_scopeRoute = ScopeRoute::Off;
			return false;
		}
	} else if (!m_mixer.running()) {
		if (!m_mixer.start()) {
			warning("XY scope unavailable - " + m_mixer.lastError());
			m_mixer.removeSynth(m_xyScope);
			m_scopeOut.removeSynth(m_xyScope);
			m_scopeOut.stop();
			m_scopeStartedMixer = false;
			m_scopeRoute = ScopeRoute::Off;
			return false;
		}
		if (!m_testTone) {
			m_scopeStartedMixer = true;
		}
	}

	if (share) {
		if (m_scopeRoute != ScopeRoute::Main) {
			m_scopeOut.removeSynth(m_xyScope);
			m_scopeOut.stop();
			m_mixer.addSynth(m_xyScope);
			m_scopeRoute = ScopeRoute::Main;
		}
		applyScopeTap();
		return true;
	}
	if (m_scopeRoute != ScopeRoute::Own) {
		m_mixer.removeSynth(m_xyScope);
		if (!m_testTone && m_scopeStartedMixer) {
			m_mixer.stop();
			m_scopeStartedMixer = false;
		}
		m_scopeOut.addSynth(m_xyScope);
		m_scopeRoute = ScopeRoute::Own;
	}
	applyScopeTap();
	return true;
}

void rigAudio::setScopeDevice(int index) {
	if (m_playbackPrefs.scopeCount > 0) {
		index = std::clamp(index, 0, m_playbackPrefs.scopeCount - 1);
	} else {
		index = 0;
	}
	if (index == m_playbackPrefs.scopeDevice) {
		return;
	}
	m_playbackPrefs.scopeDevice = index;
	applyPlayback();
}

void rigAudio::applyPlayback() {
	m_playbackPrefs.outputDevice =
		std::clamp(m_playbackPrefs.outputDevice, 0, std::max(0, m_playbackPrefs.outputCount - 1));
	m_playbackPrefs.scopeDevice =
		std::clamp(m_playbackPrefs.scopeDevice, 0, std::max(0, m_playbackPrefs.scopeCount - 1));
	void* ctx = (m_cap && m_cap->ctxInit) ? static_cast<void*>(&m_cap->ctx) : nullptr;
	m_mixer.setOutputTarget(ctx, playbackDeviceId(m_playbackPrefs.outputDevice));
	m_mixer.setAntialias(m_playbackPrefs.antialias);
	m_mixer.setDeviceConfig(m_playbackPrefs.sampleRateHz(), m_playbackPrefs.bufferFrames());
	if (m_xyScope) {
		routeXyScope();
	}
	setXyScope(m_playbackPrefs.scope);
}

void rigAudio::applyPrefs() {
	m_prefs.source = std::clamp(m_prefs.source, 0, 1);
	m_prefs.inputDevice = std::clamp(m_prefs.inputDevice, 0, std::max(0, m_prefs.inputCount - 1));
	m_prefs.loopbackDevice =
		std::clamp(m_prefs.loopbackDevice, 0, std::max(0, m_prefs.loopbackCount - 1));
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

	if (!m_captureEnabled) {
		// Register-time apply loads saved prefs before setup() starts capture.
		return;
	}
	const int input = m_source == Source::Microphone ? m_prefs.inputDevice : m_prefs.loopbackDevice;
	if (m_running && m_source == m_activeSource && input == m_activeInput) {
		return;
	}
	stopDevice();
	if (!startDevice()) {
		warning("audio capture unavailable - mod.audio nodes will output 0");
	}
}

bool rigAudio::setSource(Source src) {
	m_prefs.source = src == Source::Loopback ? 1 : 0;
	m_source = src;
	if (!m_captureEnabled) {
		return true;
	}
	if (m_running && src == m_activeSource) {
		return true;
	}
	stopDevice();
	return startDevice();
}

bool rigAudio::startDevice() {
	const int input = m_source == Source::Microphone ? m_prefs.inputDevice : m_prefs.loopbackDevice;
	if (tryStartDevice(m_source, input)) {
		return true;
	}
	if (m_source == Source::Microphone) {
		if (m_lastError.find("Permission denied") != std::string::npos) {
			error("Windows blocked recording (" + m_lastError +
				  "). USB mixers are not mics, but Windows still lists them under "
				  "Settings > Privacy > Microphone — allow desktop apps there");
		} else if (!m_lastError.empty()) {
			error("couldn't open recording device: " + m_lastError);
		} else {
			error("couldn't open recording device");
		}
	} else {
		error("PC playback tap unavailable" +
			  (m_lastError.empty() ? std::string() : " (" + m_lastError + ")"));
	}
	m_running = false;
	return false;
}

bool rigAudio::tryStartDevice(Source src, int input) {
	if (!m_cap) {
		m_cap = std::make_unique<Capture>();
	}
	const bool loopback = src == Source::Loopback;
	const ma_device_id* id = nullptr;
	if (loopback) {
		if (input > 0 && input <= static_cast<int>(m_cap->playbackIds.size())) {
			id = &m_cap->playbackIds[input - 1];
		} else {
			input = 0;
		}
	} else if (input > 0 && input <= static_cast<int>(m_cap->inputIds.size())) {
		id = &m_cap->inputIds[input - 1];
	} else {
		input = 0;
	}

	if (m_cap->deviceInit) {
		ma_device_uninit(&m_cap->device);
		m_cap->deviceInit = false;
	}

	// USB mixers (NTS-4 is 24-bit/48 kHz stereo) often refuse a 10 ms low-latency
	// period. Native + conservative (100 ms) first, then 48 kHz stereo.
	struct Attempt {
		ma_uint32 periodMs;
		ma_uint32 channels;
		ma_uint32 rate;
	};
	const Attempt attempts[] = {
		{0, 0, 0}, {0, 2, 48000}, {20, 2, 48000}, {50, 2, 48000}, {100, 2, 48000},
	};

	ma_result last = MA_ERROR;
	for (const auto& a : attempts) {
		ma_device_config cfg =
			ma_device_config_init(loopback ? ma_device_type_loopback : ma_device_type_capture);
		cfg.capture.format = ma_format_f32;
		cfg.capture.channels = a.channels;
		cfg.sampleRate = a.rate;
		cfg.periodSizeInMilliseconds = a.periodMs;
		cfg.performanceProfile = ma_performance_profile_conservative;
		cfg.capture.shareMode = ma_share_mode_shared;
		cfg.playback.shareMode = ma_share_mode_shared;
		cfg.wasapi.noHardwareOffloading = MA_TRUE;
		cfg.dataCallback = &audioDataCallback;
		cfg.pUserData = m_cap.get();
		cfg.capture.pDeviceID = id;

		last = ma_device_init(m_cap->ctxInit ? &m_cap->ctx : nullptr, &cfg, &m_cap->device);
		if (last != MA_SUCCESS) {
			continue;
		}
		m_cap->deviceInit = true;
		if (m_cap->device.pContext->backend == ma_backend_null) {
			ma_device_uninit(&m_cap->device);
			m_cap->deviceInit = false;
			last = MA_NO_DEVICE;
			continue;
		}
		last = ma_device_start(&m_cap->device);
		if (last != MA_SUCCESS) {
			ma_device_uninit(&m_cap->device);
			m_cap->deviceInit = false;
			continue;
		}

		const float sr = std::max(8000.f, static_cast<float>(m_cap->device.sampleRate));
		const float tau = 6.2831853f;
		m_cap->aBass = 1.f - std::exp(-tau * 200.f / sr);
		m_cap->aMid = 1.f - std::exp(-tau * 2000.f / sr);
		m_deviceName = m_cap->device.capture.name;
		m_running = true;
		m_anaArmed = false;
		m_activeSource = src;
		m_activeInput = input;
		m_lastError.clear();
		log("capturing '" + m_deviceName + "' " + std::to_string(m_cap->device.capture.channels) +
			" ch at " + std::to_string(m_cap->device.sampleRate) + " Hz (" +
			(loopback ? "PC playback" : "USB/input") + ")");
		return true;
	}

	m_lastError = std::string(ma_result_description(last)) + " (" + std::to_string(last) + ")";
	warning(std::string("failed to open capture: ") + m_lastError);
	return false;
}

void rigAudio::stopDevice() {
	if (m_cap) {
		{
			std::lock_guard<std::mutex> lock(m_cap->mtx);
			m_cap->recording = false;
		}
		if (m_cap->deviceInit) {
			ma_device_uninit(&m_cap->device);
			m_cap->deviceInit = false;
		}
	}
	m_running = false;
	m_anaArmed = false;
	if (m_analyzer) {
		m_analyzer->reset();
	}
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

namespace {

const audio::XyContourSet& scopeTestCircleSet() {
	static const audio::XyContourSet set = [] {
		audio::XyContourSet circle;
		// Frame is 2x2 with the ring centered, so fit maps it to about ±0.92.
		circle.frameW = 2.f;
		circle.frameH = 2.f;
		std::vector<glm::vec2> ring;
		constexpr int kSteps = 64;
		ring.reserve(static_cast<size_t>(kSteps) + 1);
		for (int i = 0; i <= kSteps; ++i) {
			const float t = static_cast<float>(i) / static_cast<float>(kSteps) * 6.2831853f;
			ring.push_back({1.f + std::cos(t), 1.f + std::sin(t)});
		}
		circle.contours.push_back(std::move(ring));
		return circle;
	}();
	return set;
}

} // namespace

void rigAudio::update(float deltaTime) {
	m_devicePollSec += std::max(0.f, deltaTime);
	if (m_devicePollSec >= 5.f) {
		m_devicePollSec = 0.f;
		refreshDevices();
	}
	drainRecord();
	drainMonitor();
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
		// A dead interface stops its callback but leaves m_running set, so
		// without this the meters, FFT and beat tracker would republish the
		// last ring forever and look like a very steady signal. Restart
		// with backoff; a healthy device delivers frames every callback,
		// digital silence included, so this only fires on real loss.
		m_audioRetrySec = std::max(0.f, m_audioRetrySec - std::max(0.f, deltaTime));
		if (frames > 0) {
			m_audioStaleSec = 0.f;
		} else {
			m_audioStaleSec += std::max(0.f, deltaTime);
			if (m_audioStaleSec > 5.f && m_audioRetrySec <= 0.f) {
				m_audioStaleSec = 0.f;
				m_audioRetrySec = 10.f;
				warning("audio capture stale - restarting device");
				stopDevice();
				if (!startDevice()) {
					warning("audio capture unavailable - mod.audio nodes will output 0");
				}
			}
		}
		// Input gain lifts quiet mics for the meters and is applied to the
		// recording when the take is drained.
		const float g = std::clamp(m_prefs.gain, 0.1f, 100.f);
		if (frames > 0) {
			const float n = static_cast<float>(frames);
			const float rms = std::sqrt(static_cast<float>(sumTotal) / n) * g;
			const float rmsBass = std::sqrt(static_cast<float>(sumBass) / n) * g;
			const float rmsMid = std::sqrt(static_cast<float>(sumMid) / n) * g;
			const float rmsTreble = std::sqrt(static_cast<float>(sumTreble) / n) * g;

			m_inputPeak = std::clamp(static_cast<float>(peak), 0.f, 1.f);
			m_rawLevel = std::clamp(rms, 0.f, 1.f);
			m_rawPeak = std::clamp(m_inputPeak * g, 0.f, 1.f);

			// Auto-gain: reference decays over ~6 s toward a noise floor and jumps to
			// the loudest recent RMS, so both quiet and loud material span 0..1.
			const float dt = std::max(0.f, deltaTime);
			m_refLevel = std::max(m_refLevel * std::exp(-dt / 6.f), 0.008f);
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
			audio::magnitudeSpectrum(window[ch], mag[ch]);
			for (int i = 0; i < kFftBins; ++i) {
				peakFft = std::max(peakFft, mag[ch][i]);
			}
		}
		const float dt = std::max(0.f, deltaTime);
		m_refFft = std::max(m_refFft * std::exp(-dt / 4.f), 0.01f);
		m_refFft = std::max(m_refFft, peakFft);
		const float invFft = 1.f / m_refFft;
		const float waveGain = g / std::max(m_refLevel, 0.008f);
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
		int pending = 0;
		float hopMono[rigAudio::Capture::kRing];
		{
			std::lock_guard<std::mutex> lock(m_cap->mtx);
			const uint64_t serial = m_cap->ringSerial;
			if (!m_anaArmed) {
				m_anaSerial = serial;
				m_anaArmed = true;
			} else {
				uint64_t behind = serial - m_anaSerial;
				if (behind > static_cast<uint64_t>(rigAudio::Capture::kRing)) {
					behind = static_cast<uint64_t>(rigAudio::Capture::kRing);
				}
				pending = static_cast<int>(behind);
				const uint32_t start =
					(m_cap->ringWrite + rigAudio::Capture::kRing - static_cast<uint32_t>(pending)) %
					rigAudio::Capture::kRing;
				for (int i = 0; i < pending; ++i) {
					hopMono[i] = m_cap->ring[0][(start + static_cast<uint32_t>(i)) %
												rigAudio::Capture::kRing];
				}
				m_anaSerial = serial;
			}
		}
		if (!m_analyzer) {
			m_analyzer = std::make_unique<audio::AudioAnalyzer>();
		}
		const float sr = static_cast<float>(std::max<ma_uint32>(1, m_cap->device.sampleRate));
		const auto feat = m_analyzer->push(hopMono, pending, sr, m_pubBass, m_pubTreble);
		bus.centroid = feat.centroid;
		bus.spread = feat.spread;
		bus.rolloff = feat.rolloff;
		bus.flatness = feat.flatness;
		bus.flux = feat.flux;
		bus.hue = feat.hue;
		bus.warmth = feat.warmth;
		bus.temperature = feat.warmth;
		{
			const float h = feat.hue;
			const float energy = std::clamp(0.35f + 0.65f * m_pubLevel, 0.f, 1.f);
			bus.colorR = (1.f + (0.15f - 1.f) * h) * energy;
			bus.colorG = (0.40f + (0.45f - 0.40f) * h) * energy;
			bus.colorB = (0.10f + (1.f - 0.10f) * h) * energy;
			bus.colorA = 1.f;
		}
		bus.onset = feat.onset;
		bus.pitchHz = feat.pitchHz;
		bus.note = feat.midi;
		bus.chroma = feat.chroma;
		bus.pitchConf = feat.pitchConf;
		m_featLocked = feat.tempoLocked;
		m_featBpm = feat.bpm;
		m_featBeatConf = feat.beatConf;
		m_featBeat = feat.beat;
		rig::node::setAudioSpectrum(spec);
	} else {
		rig::node::setAudioSpectrum({});
		m_featLocked = false;
		m_featBpm = 0.f;
		m_featBeatConf = 0.f;
		m_featBeat = 0.0;
		if (m_analyzer) {
			m_analyzer->reset();
		}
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
	publishTempo();

	static uint64_t lastScopeSig = 0;
	static size_t lastScopeCount = static_cast<size_t>(-1);
	if (m_xyScope && m_scopeCal) {
		lastScopeSig = 0;
		lastScopeCount = static_cast<size_t>(-1);
		m_xyScope->setLayers({"cal"}, {scopeTestCircleSet()});
	} else if (m_xyScope) {
		const auto& layers = scopeLayers();
		uint64_t sig = 14695981039346656037ull;
		bool hashed = !layers.empty();
		for (const ScopeLayer& layer : layers) {
			if (layer.hash == 0) {
				hashed = false;
			}
			sig ^= layer.hash + static_cast<uint64_t>(layer.contours.size());
			sig *= 1099511628211ull;
		}
		if (hashed && sig == lastScopeSig && layers.size() == lastScopeCount) {
			return;
		}
		lastScopeSig = hashed ? sig : 0;
		lastScopeCount = layers.size();
		std::vector<std::string> ids;
		std::vector<audio::XyContourSet> sets;
		ids.reserve(layers.size());
		sets.reserve(layers.size());
		for (const ScopeLayer& layer : layers) {
			audio::XyContourSet set;
			set.frameW = layer.frameW;
			set.frameH = layer.frameH;
			set.contours.reserve(layer.contours.size());
			for (const ScopeContour& contour : layer.contours) {
				if (contour.pts.size() >= 2) {
					set.contours.push_back(contour.pts);
				}
			}
			if (set.contours.empty()) {
				continue;
			}
			ids.push_back(layer.id);
			sets.push_back(std::move(set));
		}
		m_xyScope->setLayers(ids, sets);
	}
}

void rigAudio::publishTempo() {
	rig::node::TempoBusValues tempo;
	tempo.bpm = m_beat.bpm();
	tempo.beatsPerBar = static_cast<float>(std::max(1, m_beat.beatsPerBar()));
	tempo.beat = m_beat.positionBeats();
	tempo.active = m_beat.playing();
	tempo.detected = m_featLocked;
	tempo.confidence = m_featBeatConf;
	if (m_featLocked && !tempo.active) {
		tempo.bpm = m_featBpm;
		tempo.beat = m_featBeat;
		tempo.active = true;
		m_beat.setBpm(m_featBpm);
		m_beat.start();
		m_beat.syncTo(m_featBeat, m_featBpm, true);
	}
	rig::node::setTempoBus(tempo);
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
	if (!m_captureEnabled) {
		return true;
	}
	stopDevice();
	return startDevice();
}

bool rigAudio::setLoopbackDevice(int index) {
	if (m_prefs.loopbackCount > 0) {
		index = std::clamp(index, 0, m_prefs.loopbackCount - 1);
	} else {
		index = 0;
	}
	m_prefs.loopbackDevice = index;
	m_prefs.source = 1;
	m_source = Source::Loopback;
	if (!m_captureEnabled) {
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
	const float g = std::clamp(m_prefs.gain, 0.1f, 100.f);
	if (!chunk.empty() && std::abs(g - 1.f) > 1e-4f) {
		for (float& s : chunk) {
			s = std::clamp(s * g, -1.f, 1.f);
		}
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

void rigAudio::drainMonitor() {
	if (!m_cap) {
		return;
	}
	std::vector<float> chunk;
	{
		std::lock_guard<std::mutex> lock(m_cap->mtx);
		if (m_cap->monCount == 0 || m_cap->monRing.empty()) {
			return;
		}
		chunk.resize(static_cast<size_t>(m_cap->monCount));
		const uint32_t n = static_cast<uint32_t>(m_cap->monRing.size());
		for (size_t i = 0; i < chunk.size(); ++i) {
			chunk[i] = m_cap->monRing[m_cap->monR];
			m_cap->monR = (m_cap->monR + 1) % n;
		}
		m_cap->monCount = 0;
	}
	const float g = std::clamp(m_prefs.gain, 0.1f, 100.f);
	if (!chunk.empty() && std::abs(g - 1.f) > 1e-4f) {
		for (float& s : chunk) {
			s = std::clamp(s * g, -1.f, 1.f);
		}
	}
	if (!chunk.empty()) {
		m_monitorChunk.insert(m_monitorChunk.end(), chunk.begin(), chunk.end());
	}
}

bool rigAudio::setMonitor(bool on) {
	if (!m_cap) {
		return false;
	}
	if (!on) {
		{
			std::lock_guard<std::mutex> lock(m_cap->mtx);
			m_cap->monitoring = false;
		}
		drainMonitor();
		return true;
	}
	if (monitor()) {
		return true;
	}
	if (!m_running && !startDevice()) {
		return false;
	}
	if (!m_cap->deviceInit) {
		return false;
	}
	const int ch = captureChannels();
	const int rate = captureSampleRate();
	if (ch <= 0 || rate <= 0) {
		return false;
	}
	constexpr int kRingSeconds = 16;
	std::vector<float> ring(static_cast<size_t>(rate) * static_cast<size_t>(ch) *
							static_cast<size_t>(kRingSeconds));
	{
		std::lock_guard<std::mutex> lock(m_cap->mtx);
		m_cap->monRing.swap(ring);
		m_cap->monW = 0;
		m_cap->monR = 0;
		m_cap->monCount = 0;
		m_cap->monOverflow = false;
		m_cap->monitoring = true;
	}
	m_monitorChunk.clear();
	return true;
}

bool rigAudio::monitor() const {
	if (!m_cap) {
		return false;
	}
	std::lock_guard<std::mutex> lock(m_cap->mtx);
	return m_cap->monitoring;
}

void rigAudio::takeMonitorChunk(std::vector<float>& out) {
	out.swap(m_monitorChunk);
	m_monitorChunk.clear();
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
			warning("test tone unavailable - " + m_mixer.lastError());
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
		if (m_scopeRoute != ScopeRoute::Main && (m_testStartedMixer || m_scopeStartedMixer)) {
			m_mixer.stop();
			m_testStartedMixer = false;
			m_scopeStartedMixer = false;
		}
	}
}

void rigAudio::setScopeTestCircle(bool on) {
	if (on == m_scopeCal) {
		return;
	}
	m_scopeCal = on;
	setScopeOutputCalibrating(on);
	if (on) {
		if (!m_xyScope) {
			m_calStartedScope = true;
			setXyScope(true);
			if (!m_xyScope) {
				m_scopeCal = false;
				m_calStartedScope = false;
				setScopeOutputCalibrating(false);
			}
		}
		if (m_xyScope) {
			m_xyScope->setLayers({"cal"}, {scopeTestCircleSet()});
		}
		return;
	}
	if (m_calStartedScope) {
		m_calStartedScope = false;
		setXyScope(false);
	}
}

void rigAudio::setXyScope(bool on) {
	if (!on) {
		m_scopeCal = false;
		m_calStartedScope = false;
		setScopeOutputCalibrating(false);
	}
	if (on == (m_xyScope != nullptr)) {
		m_playbackPrefs.scope = m_xyScope != nullptr;
		setScopeOutputEnabled(m_xyScope != nullptr);
		return;
	}
	if (on) {
		auto scope = std::make_shared<audio::XyScopeSynth>();
		scope->setTraceHz(m_scopeHz);
		scope->setGain(m_scopeGain);
		m_xyScope = scope;
		if (!routeXyScope()) {
			m_mixer.removeSynth(m_xyScope);
			m_scopeOut.removeSynth(m_xyScope);
			m_scopeOut.stop();
			m_xyScope.reset();
			m_scopeRoute = ScopeRoute::Off;
		}
	} else {
		m_mixer.removeSynth(m_xyScope);
		m_scopeOut.removeSynth(m_xyScope);
		m_scopeOut.stop();
		m_xyScope.reset();
		m_scopeRoute = ScopeRoute::Off;
		if (!m_testTone && m_scopeStartedMixer) {
			m_mixer.stop();
			m_scopeStartedMixer = false;
		}
	}
	m_playbackPrefs.scope = m_xyScope != nullptr;
	setScopeOutputEnabled(m_xyScope != nullptr);
	applyScopeTap();
}

std::string rigAudio::xyScopeDeviceName() const {
	if (!m_xyScope || m_scopeRoute == ScopeRoute::Off) {
		return {};
	}
	return (m_scopeRoute == ScopeRoute::Own ? m_scopeOut : m_mixer).deviceName();
}

std::string rigAudio::xyScopeDeviceError() const {
	if (!m_xyScope) {
		return {};
	}
	const bool own = m_scopeRoute == ScopeRoute::Own ||
					 (m_scopeRoute == ScopeRoute::Off && !scopeSharesPlayback());
	const audio::Mixer& device = own ? m_scopeOut : m_mixer;
	if (m_scopeRoute != ScopeRoute::Off && device.running()) {
		return {};
	}
	const std::string err = device.lastError();
	return err.empty() ? std::string("playback device did not open") : err;
}

audio::XyScopeSynth* rigAudio::xyScope() {
	return m_xyScope.get();
}

const audio::XyScopeSynth* rigAudio::xyScope() const {
	return m_xyScope.get();
}

void rigAudio::setXyScopeTraceHz(float hz) {
	const float sr = m_xyScope ? m_xyScope->sampleRate() : 48000.f;
	m_scopeHz =
		std::clamp(hz, audio::XyScopeSynth::kMinTraceHz, audio::XyScopeSynth::maxTraceHzFor(sr));
	if (m_xyScope) {
		m_xyScope->setTraceHz(m_scopeHz);
	}
}

void rigAudio::setXyScopeGain(float gain) {
	m_scopeGain = std::clamp(gain, 0.f, 1.f);
	if (m_xyScope) {
		m_xyScope->setGain(m_scopeGain);
	}
}

audio::Mixer& rigAudio::xyScopeMixer() {
	return m_scopeRoute == ScopeRoute::Own ? m_scopeOut : m_mixer;
}

const audio::Mixer& rigAudio::xyScopeMixer() const {
	return m_scopeRoute == ScopeRoute::Own ? m_scopeOut : m_mixer;
}

void rigAudio::applyScopeTap() {
	m_mixer.setOutputTap(false);
	m_scopeOut.setOutputTap(false);
	if (m_scopeTap && m_xyScope && m_scopeRoute != ScopeRoute::Off) {
		xyScopeMixer().setOutputTap(true);
	}
}

void rigAudio::setXyScopeTap(bool on) {
	if (m_scopeTap == on) {
		return;
	}
	m_scopeTap = on;
	applyScopeTap();
}

void rigAudio::takeXyScopeTap(std::vector<float>& out) {
	if (!m_scopeTap || !m_xyScope || m_scopeRoute == ScopeRoute::Off) {
		out.clear();
		return;
	}
	xyScopeMixer().takeOutputTap(out);
}

bool rigAudio::xyScopeTapOverflow() const {
	if (!m_scopeTap || !m_xyScope || m_scopeRoute == ScopeRoute::Off) {
		return false;
	}
	return xyScopeMixer().outputTapOverflow();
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
	setXyScope(false);
	if (auto* engine = getEngine()) {
		if (auto* settings = engine->getSettingsManager()) {
			settings->unregisterPreferences("rigAudio.capture");
			settings->unregisterPreferences("rigAudio.playback");
		}
	}
	m_scopeOut.stop();
	m_mixer.stop();
	m_captureEnabled = false;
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
