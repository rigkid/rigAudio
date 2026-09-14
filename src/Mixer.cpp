#include "Mixer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <vector>

#include <spdlog/spdlog.h>

#include "miniaudio.h"

namespace rigkit {
namespace audio {

namespace {

constexpr int kMeterSlots = 64;
constexpr float kMeterDecay = 0.88f;

/// One playing sample instance.
struct Voice {
	int id = 0;
	int meterSlot = -1;
	std::shared_ptr<AudioFile> file;
	double frame = 0.0; ///< read position in file frames (may be negative)
	double endFrame = -1.0;
	double gateFrame = 0.0;
	double fadeInFrames = 0.0;
	double fadeOutFrames = 0.0;
	float gain = 1.f;
	float pitch = 1.f;
	bool loop = false;
	bool done = false;
};

struct MeterSlot {
	std::atomic<int> id{-1};
	std::atomic<float> level{0.f};
};

/// One send effect with its bus levels.
struct FxStep {
	std::unique_ptr<ISendFx> fx;
	float sendLevel = 1.f;
	float returnLevel = 1.f;
};

/// Add one voice's next `frames` into `mix` (stereo interleaved), linear interp.
/// Negative `voice.frame` advances in silence until 0. Returns this-block peak.
/// `antialias` box-averages the source frames one output sample spans when the
/// voice downsamples (step > 1) - a cheap pre-decimation lowpass; without it
/// source content above the output Nyquist folds back into band.
float voiceEnvelope(const Voice& voice, double fileEnd) {
	float env = 1.f;
	if (voice.fadeInFrames > 0.0) {
		const double t = (voice.frame - voice.gateFrame) / voice.fadeInFrames;
		if (t < 1.0) {
			env *= std::sin(1.5707963267948966 * std::clamp(t, 0.0, 1.0));
		}
	}
	const double end = voice.endFrame >= 0.0 ? voice.endFrame : fileEnd;
	if (voice.fadeOutFrames > 0.0) {
		const double t = (end - voice.frame) / voice.fadeOutFrames;
		if (t < 1.0) {
			env *= std::sin(1.5707963267948966 * std::clamp(t, 0.0, 1.0));
		}
	}
	return env;
}

float mixVoice(Voice& voice, float* mix, int frames, float deviceRate, bool antialias) {
	const AudioFile& file = *voice.file;
	const auto totalFrames = static_cast<double>(file.frames());
	const int channels = file.channels();
	const float step =
		deviceRate > 0.f ? static_cast<float>(file.sampleRate()) / deviceRate * voice.pitch : 1.f;
	const int span = antialias && step > 1.f ? static_cast<int>(step) + 1 : 1;
	const float* data = file.data();
	float peak = 0.f;

	for (int f = 0; f < frames; ++f) {
		if (voice.frame < voice.gateFrame) {
			voice.frame += static_cast<double>(step);
			continue;
		}
		if (voice.endFrame >= 0.0 && voice.frame >= voice.endFrame) {
			const double span = voice.endFrame - voice.gateFrame;
			if (voice.loop && span > 0.0) {
				double rel = voice.frame - voice.gateFrame;
				rel -= span * std::floor(rel / span);
				voice.frame = voice.gateFrame + rel;
			} else {
				voice.done = true;
				return peak;
			}
		}
		if (voice.frame >= totalFrames) {
			if (!voice.loop || totalFrames <= 0.0) {
				voice.done = true;
				return peak;
			}
			voice.frame = std::fmod(voice.frame, totalFrames);
		}
		const auto i0 = static_cast<uint64_t>(voice.frame);
		float left;
		float right;
		if (span > 1) {
			float sumL = 0.f;
			float sumR = 0.f;
			for (int k = 0; k < span; ++k) {
				uint64_t idx = i0 + static_cast<uint64_t>(k);
				if (idx >= file.frames()) {
					idx = voice.loop ? idx % file.frames() : file.frames() - 1;
				}
				if (channels == 1) {
					sumL += data[idx];
					sumR += data[idx];
				} else {
					const size_t a = static_cast<size_t>(idx) * static_cast<size_t>(channels);
					sumL += data[a];
					sumR += data[a + 1];
				}
			}
			const float inv = 1.f / static_cast<float>(span);
			left = sumL * inv;
			right = sumR * inv;
		} else {
			const float frac = static_cast<float>(voice.frame - static_cast<double>(i0));
			const uint64_t i1 = i0 + 1 < file.frames() ? i0 + 1 : (voice.loop ? 0 : i0);
			if (channels == 1) {
				const float s = data[i0] + (data[i1] - data[i0]) * frac;
				left = s;
				right = s;
			} else {
				const size_t a = static_cast<size_t>(i0) * static_cast<size_t>(channels);
				const size_t b = static_cast<size_t>(i1) * static_cast<size_t>(channels);
				left = data[a] + (data[b] - data[a]) * frac;
				right = data[a + 1] + (data[b + 1] - data[a + 1]) * frac;
			}
		}
		const float env = voiceEnvelope(voice, totalFrames);
		left *= voice.gain * env;
		right *= voice.gain * env;
		mix[f * 2] += left;
		mix[f * 2 + 1] += right;
		peak = std::max(peak, std::max(std::abs(left), std::abs(right)));
		voice.frame += static_cast<double>(step);
	}
	return peak;
}

void publishMeter(std::atomic<float>& slot, float peak) {
	const float prev = slot.load(std::memory_order_relaxed);
	slot.store(std::max(peak, prev * kMeterDecay), std::memory_order_relaxed);
}

} // namespace

struct Mixer::Impl {
	ma_device device{};
	bool deviceInit = false;
	float deviceRate = 0.f;

	std::mutex mtx;
	std::vector<std::shared_ptr<ISynth>> synths;
	std::vector<Voice> voices;
	std::vector<FxStep> fxSteps;
	float masterGain = 1.f;
	bool antialias = true;
	int nextVoiceId = 1;
	int wantRate = 0;	///< Requested device rate in Hz (0 = device native).
	int wantPeriod = 0; ///< Requested period size in frames (0 = backend default).
	std::array<MeterSlot, kMeterSlots> voiceMeters;
	std::atomic<float> masterMeter{0.f};

	int allocMeter(int voiceId) {
		for (int i = 0; i < kMeterSlots; ++i) {
			int expected = -1;
			if (voiceMeters[static_cast<size_t>(i)].id.compare_exchange_strong(
					expected, voiceId, std::memory_order_relaxed)) {
				voiceMeters[static_cast<size_t>(i)].level.store(0.f, std::memory_order_relaxed);
				return i;
			}
		}
		return -1;
	}

	void releaseMeter(int slot) {
		if (slot < 0 || slot >= kMeterSlots) {
			return;
		}
		voiceMeters[static_cast<size_t>(slot)].level.store(0.f, std::memory_order_relaxed);
		voiceMeters[static_cast<size_t>(slot)].id.store(-1, std::memory_order_relaxed);
	}

	// Audio-thread scratch, sized once in start().
	std::vector<float> mix;
	std::vector<float> scratch;
	std::vector<float> send;
	std::vector<float> wet;

	void render(float* out, ma_uint32 frameCount);
};

namespace {

void playbackCallback(ma_device* dev, void* output, const void* /*input*/, ma_uint32 frameCount) {
	auto* impl = static_cast<Mixer::Impl*>(dev->pUserData);
	auto* out = static_cast<float*>(output);
	if (!impl || !out || frameCount == 0) {
		return;
	}
	impl->render(out, frameCount);
}

} // namespace

void Mixer::Impl::render(float* out, ma_uint32 frameCount) {
	std::lock_guard<std::mutex> lock(mtx);
	ma_uint32 offset = 0;
	while (offset < frameCount) {
		const int block =
			static_cast<int>(std::min<ma_uint32>(kMaxBlockFrames, frameCount - offset));
		float* mixPtr = mix.data();
		std::fill(mixPtr, mixPtr + static_cast<size_t>(block) * 2, 0.f);

		for (const auto& synth : synths) {
			synth->render(scratch.data(), block);
			for (int i = 0; i < block * 2; ++i) {
				mixPtr[i] += scratch[static_cast<size_t>(i)];
			}
		}

		for (auto& voice : voices) {
			if (voice.done) {
				continue;
			}
			const float peak = mixVoice(voice, mixPtr, block, deviceRate, antialias);
			if (voice.meterSlot >= 0) {
				publishMeter(voiceMeters[static_cast<size_t>(voice.meterSlot)].level, peak);
			}
		}
		for (auto& voice : voices) {
			if (voice.done) {
				releaseMeter(voice.meterSlot);
				voice.meterSlot = -1;
			}
		}
		voices.erase(
			std::remove_if(voices.begin(), voices.end(), [](const Voice& v) { return v.done; }),
			voices.end());

		for (auto& step : fxSteps) {
			for (int i = 0; i < block * 2; ++i) {
				send[static_cast<size_t>(i)] = mixPtr[i] * step.sendLevel;
			}
			step.fx->process(send.data(), wet.data(), block);
			for (int i = 0; i < block * 2; ++i) {
				mixPtr[i] += wet[static_cast<size_t>(i)] * step.returnLevel;
			}
		}

		float masterPeak = 0.f;
		for (int i = 0; i < block * 2; ++i) {
			const float s = std::clamp(mixPtr[i] * masterGain, -1.f, 1.f);
			out[(offset * 2) + static_cast<ma_uint32>(i)] = s;
			masterPeak = std::max(masterPeak, std::abs(s));
		}
		publishMeter(masterMeter, masterPeak);
		offset += static_cast<ma_uint32>(block);
	}
}

Mixer::Mixer() : m_impl(std::make_unique<Impl>()) {}

Mixer::~Mixer() {
	stop();
}

bool Mixer::start() {
	if (m_impl->deviceInit) {
		return true;
	}
	ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
	cfg.playback.format = ma_format_f32;
	cfg.playback.channels = 2;
	cfg.sampleRate = static_cast<ma_uint32>(m_impl->wantRate);			 // 0 = device native
	cfg.periodSizeInFrames = static_cast<ma_uint32>(m_impl->wantPeriod); // 0 = backend default
	cfg.dataCallback = &playbackCallback;
	cfg.pUserData = m_impl.get();
	if (ma_device_init(nullptr, &cfg, &m_impl->device) != MA_SUCCESS) {
		spdlog::warn("[rigAudio] no playback device - Mixer stays silent");
		return false;
	}
	m_impl->deviceInit = true;
	m_impl->deviceRate = static_cast<float>(m_impl->device.sampleRate);

	const size_t blockFloats = static_cast<size_t>(kMaxBlockFrames) * 2;
	m_impl->mix.assign(blockFloats, 0.f);
	m_impl->scratch.assign(blockFloats, 0.f);
	m_impl->send.assign(blockFloats, 0.f);
	m_impl->wet.assign(blockFloats, 0.f);

	{
		std::lock_guard<std::mutex> lock(m_impl->mtx);
		for (const auto& synth : m_impl->synths) {
			synth->setup(m_impl->deviceRate, kMaxBlockFrames);
		}
		for (const auto& step : m_impl->fxSteps) {
			step.fx->setup(m_impl->deviceRate, kMaxBlockFrames);
		}
	}

	if (ma_device_start(&m_impl->device) != MA_SUCCESS) {
		ma_device_uninit(&m_impl->device);
		m_impl->deviceInit = false;
		spdlog::warn("[rigAudio] playback device failed to start");
		return false;
	}
	spdlog::info("[rigAudio] mixer playing on '{}' at {} Hz, {} frame period",
				 m_impl->device.playback.name, m_impl->device.sampleRate,
				 m_impl->device.playback.internalPeriodSizeInFrames);
	return true;
}

void Mixer::stop() {
	if (m_impl->deviceInit) {
		ma_device_uninit(&m_impl->device);
		m_impl->deviceInit = false;
	}
}

bool Mixer::running() const {
	return m_impl->deviceInit;
}

float Mixer::sampleRate() const {
	return m_impl->deviceRate;
}

void Mixer::addSynth(std::shared_ptr<ISynth> synth) {
	if (!synth) {
		return;
	}
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	if (m_impl->deviceInit) {
		synth->setup(m_impl->deviceRate, kMaxBlockFrames);
	}
	m_impl->synths.push_back(std::move(synth));
}

void Mixer::removeSynth(const std::shared_ptr<ISynth>& synth) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	m_impl->synths.erase(std::remove(m_impl->synths.begin(), m_impl->synths.end(), synth),
						 m_impl->synths.end());
}

int Mixer::play(std::shared_ptr<AudioFile> file, float gain, float pitch, bool loop,
				double startFrame) {
	return play(std::move(file), gain, pitch, loop, VoiceWindow{startFrame});
}

int Mixer::play(std::shared_ptr<AudioFile> file, float gain, float pitch, bool loop,
				const VoiceWindow& win) {
	if (!file || !file->loaded()) {
		return -1;
	}
	Voice voice;
	voice.file = std::move(file);
	voice.gain = gain;
	voice.pitch = std::max(0.01f, pitch);
	voice.loop = loop;
	voice.frame = win.startFrame;
	voice.endFrame = win.endFrame;
	voice.gateFrame = win.gateFrame;
	voice.fadeInFrames = std::max(0.0, win.fadeInFrames);
	voice.fadeOutFrames = std::max(0.0, win.fadeOutFrames);
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	voice.id = m_impl->nextVoiceId++;
	voice.meterSlot = m_impl->allocMeter(voice.id);
	m_impl->voices.push_back(std::move(voice));
	return m_impl->voices.back().id;
}

void Mixer::stopVoice(int voiceId) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	for (auto& voice : m_impl->voices) {
		if (voice.id == voiceId) {
			voice.done = true;
			m_impl->releaseMeter(voice.meterSlot);
			voice.meterSlot = -1;
		}
	}
}

void Mixer::stopAllVoices() {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	for (auto& voice : m_impl->voices) {
		voice.done = true;
		m_impl->releaseMeter(voice.meterSlot);
		voice.meterSlot = -1;
	}
}

int Mixer::activeVoices() const {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	return static_cast<int>(m_impl->voices.size());
}

double Mixer::voicePosition(int voiceId) const {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	for (const auto& voice : m_impl->voices) {
		if (voice.id == voiceId && !voice.done) {
			return voice.frame;
		}
	}
	return -1.0;
}

void Mixer::setVoiceGain(int voiceId, float gain) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	for (auto& voice : m_impl->voices) {
		if (voice.id == voiceId && !voice.done) {
			voice.gain = std::max(0.f, gain);
			return;
		}
	}
}

float Mixer::masterLevel() const {
	return m_impl->masterMeter.load(std::memory_order_relaxed);
}

float Mixer::voiceLevel(int voiceId) const {
	if (voiceId < 0) {
		return 0.f;
	}
	for (auto& slot : m_impl->voiceMeters) {
		if (slot.id.load(std::memory_order_relaxed) == voiceId) {
			return slot.level.load(std::memory_order_relaxed);
		}
	}
	return 0.f;
}

ISendFx* Mixer::addSendFx(const std::string& id, float sendLevel, float returnLevel) {
	auto fx = createSendFx(id);
	if (!fx) {
		spdlog::warn("[rigAudio] unknown send fx '{}'", id);
		return nullptr;
	}
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	if (m_impl->deviceInit) {
		fx->setup(m_impl->deviceRate, kMaxBlockFrames);
	}
	m_impl->fxSteps.push_back({std::move(fx), sendLevel, returnLevel});
	return m_impl->fxSteps.back().fx.get();
}

void Mixer::clearSendFx() {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	m_impl->fxSteps.clear();
}

void Mixer::setMasterGain(float gain) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	m_impl->masterGain = std::max(0.f, gain);
}

float Mixer::masterGain() const {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	return m_impl->masterGain;
}

void Mixer::setDeviceConfig(int sampleRateHz, int bufferFrames) {
	sampleRateHz = std::max(0, sampleRateHz);
	bufferFrames = std::max(0, bufferFrames);
	if (sampleRateHz == m_impl->wantRate && bufferFrames == m_impl->wantPeriod) {
		return;
	}
	m_impl->wantRate = sampleRateHz;
	m_impl->wantPeriod = bufferFrames;
	if (m_impl->deviceInit) {
		stop();
		if (!start()) {
			spdlog::warn("[rigAudio] device config {} Hz / {} frames failed - trying defaults",
						 sampleRateHz, bufferFrames);
			m_impl->wantRate = 0;
			m_impl->wantPeriod = 0;
			start();
		}
	}
}

int Mixer::bufferFrames() const {
	if (!m_impl->deviceInit) {
		return 0;
	}
	return static_cast<int>(m_impl->device.playback.internalPeriodSizeInFrames);
}

void Mixer::setAntialias(bool on) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	m_impl->antialias = on;
}

bool Mixer::antialias() const {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	return m_impl->antialias;
}

} // namespace audio
} // namespace rigkit
