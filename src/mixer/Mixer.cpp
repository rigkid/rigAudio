#include "mixer/Mixer.h"

#include "mixer/GainEnv.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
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
	std::vector<GainCmd> envelope;
	float gain = 1.f;
	float pan = 0.f;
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

/// Master insert: wet/dry replace (`mix` 0 = dry, 1 = wet).
struct InsertStep {
	std::unique_ptr<ISendFx> fx;
	float mix = 0.f;
};

/// Add one voice's next `frames` into `mix` (stereo interleaved), linear interp.
/// Negative `voice.frame` advances in silence until 0. Returns this-block peak.
/// `antialias` box-averages the source frames one output sample spans when the
/// voice downsamples (step > 1) - a cheap pre-decimation lowpass; without it
/// source content above the output Nyquist folds back into band.
float voiceEnvelope(const Voice& voice, double fileEnd) {
	if (voice.envelope.size() >= 2) {
		return gainEnvAt(voice.envelope, voice.frame);
	}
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
	float panL = 1.f;
	float panR = 1.f;
	balanceFromPan(voice.pan, panL, panR);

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
		left *= voice.gain * env * panL;
		right *= voice.gain * env * panR;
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
	std::vector<InsertStep> inserts;
	float masterGain = 1.f;
	bool antialias = true;
	int nextVoiceId = 1;
	int wantRate = 0;			  ///< Requested device rate in Hz (0 = device native).
	int wantPeriod = 0;			  ///< Requested period size in frames (0 = backend default).
	ma_context* outCtx = nullptr; ///< Enumeration context; null = private context.
	bool hasOutId = false;
	ma_device_id outId{};
	std::string deviceName;
	std::string lastError;
	std::array<MeterSlot, kMeterSlots> voiceMeters;
	std::atomic<float> masterMeter{0.f};
	std::atomic<float> corrMeter{1.f};
	std::atomic<float> verticalMeter{0.f};
	std::atomic<float> riaaMeter{0.f};

	float cutRate = 0.f;
	float vertCoeff = 0.f;
	float vertLp = 0.f;
	float riaaScale = 1.f;
	float riaaB0[2] = {1.f, 1.f};
	float riaaB1[2] = {0.f, 0.f};
	float riaaA1[2] = {0.f, 0.f};
	float riaaX1[2][2] = {};
	float riaaY1[2][2] = {};

	void setupCutMeters(float sampleRate);
	void publishCutMeters(const float* dest, int frames);

	static constexpr uint32_t kTapFrames = 65536;
	std::atomic<bool> tapOn{false};
	std::atomic<bool> tapOverflow{false};
	std::atomic<uint32_t> tapWrite{0};
	std::atomic<uint32_t> tapRead{0};
	std::vector<float> tapRing;

	void pushTap(const float* samples, int frames);

	static constexpr uint32_t kPeekFrames = 1024;
	std::vector<float> peekRing = std::vector<float>(kPeekFrames * 2, 0.f);
	std::atomic<uint32_t> peekWrite{0};
	void pushPeek(const float* samples, int frames);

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

		for (auto& step : inserts) {
			const float m = std::clamp(step.mix, 0.f, 1.f);
			if (m <= 0.f) {
				continue;
			}
			step.fx->process(mixPtr, wet.data(), block);
			const float d = 1.f - m;
			for (int i = 0; i < block * 2; ++i) {
				float w = wet[static_cast<size_t>(i)];
				if (!std::isfinite(w)) {
					w = 0.f;
				}
				mixPtr[i] = m >= 1.f ? w : mixPtr[i] * d + w * m;
			}
		}

		float masterPeak = 0.f;
		float* dest = out + static_cast<size_t>(offset) * 2;
		for (int i = 0; i < block * 2; ++i) {
			const float s = std::clamp(mixPtr[i] * masterGain, -1.f, 1.f);
			dest[i] = s;
			masterPeak = std::max(masterPeak, std::abs(s));
		}
		publishMeter(masterMeter, masterPeak);
		publishCutMeters(dest, block);
		pushTap(dest, block);
		pushPeek(dest, block);
		offset += static_cast<ma_uint32>(block);
	}
}

void Mixer::Impl::pushTap(const float* samples, int frames) {
	if (!tapOn.load(std::memory_order_relaxed) || tapRing.empty() || frames <= 0) {
		return;
	}
	const uint32_t cap = static_cast<uint32_t>(tapRing.size() / 2);
	uint32_t w = tapWrite.load(std::memory_order_relaxed);
	const uint32_t r = tapRead.load(std::memory_order_acquire);
	const uint32_t used = (w + cap - r) % cap;
	const uint32_t free = cap - 1 - used;
	if (static_cast<uint32_t>(frames) > free) {
		tapOverflow.store(true, std::memory_order_relaxed);
		return;
	}
	for (int i = 0; i < frames; ++i) {
		const uint32_t idx = (w + static_cast<uint32_t>(i)) % cap;
		tapRing[static_cast<size_t>(idx) * 2] = samples[i * 2];
		tapRing[static_cast<size_t>(idx) * 2 + 1] = samples[i * 2 + 1];
	}
	tapWrite.store((w + static_cast<uint32_t>(frames)) % cap, std::memory_order_release);
}

void Mixer::Impl::pushPeek(const float* samples, int frames) {
	if (peekRing.empty() || frames <= 0) {
		return;
	}
	const uint32_t cap = static_cast<uint32_t>(peekRing.size() / 2);
	uint32_t w = peekWrite.load(std::memory_order_relaxed);
	for (int i = 0; i < frames; ++i) {
		const uint32_t idx = (w + static_cast<uint32_t>(i)) % cap;
		peekRing[static_cast<size_t>(idx) * 2] = samples[i * 2];
		peekRing[static_cast<size_t>(idx) * 2 + 1] = samples[i * 2 + 1];
	}
	peekWrite.store((w + static_cast<uint32_t>(frames)) % cap, std::memory_order_release);
}

void Mixer::Impl::setupCutMeters(float sampleRate) {
	cutRate = sampleRate > 0.f ? sampleRate : 44100.f;
	vertCoeff = 1.f - std::exp(-6.2831853f * 150.f / cutRate);
	vertLp = 0.f;
	const float hf = std::min(50000.f, cutRate * 0.45f);
	const float k = 2.f * cutRate;
	const float zeros[2] = {50.05f, 2122.f};
	const float poles[2] = {500.5f, hf};
	float mag = 1.f;
	for (int s = 0; s < 2; ++s) {
		const float wz = k * std::tan(3.14159265f * zeros[s] / cutRate);
		const float wp = k * std::tan(3.14159265f * poles[s] / cutRate);
		const float den = k + wp;
		const float g = wp / wz;
		riaaB0[s] = g * (k + wz) / den;
		riaaB1[s] = g * (wz - k) / den;
		riaaA1[s] = (wp - k) / den;
		riaaX1[s][0] = 0.f;
		riaaX1[s][1] = 0.f;
		riaaY1[s][0] = 0.f;
		riaaY1[s][1] = 0.f;
		const float w1k = 6.2831853f * 1000.f;
		const float wzA = 6.2831853f * zeros[s];
		const float wpA = 6.2831853f * poles[s];
		const float nz = std::sqrt(1.f + (w1k / wzA) * (w1k / wzA));
		const float np = std::sqrt(1.f + (w1k / wpA) * (w1k / wpA));
		mag *= nz / np;
	}
	riaaScale = mag > 1e-6f ? 1.f / mag : 1.f;
}

void Mixer::Impl::publishCutMeters(const float* dest, int frames) {
	if (frames <= 0 || cutRate <= 0.f) {
		return;
	}
	double sl = 0.0;
	double sr = 0.0;
	double sc = 0.0;
	float vertPeak = 0.f;
	float riaaPeak = 0.f;
	for (int f = 0; f < frames; ++f) {
		const float left = dest[f * 2];
		const float right = dest[f * 2 + 1];
		sl += static_cast<double>(left) * static_cast<double>(left);
		sr += static_cast<double>(right) * static_cast<double>(right);
		sc += static_cast<double>(left) * static_cast<double>(right);
		const float side = 0.5f * (left - right);
		vertLp += vertCoeff * (side - vertLp);
		if (std::fabs(vertLp) < 1e-20f) {
			vertLp = 0.f;
		}
		vertPeak = std::max(vertPeak, std::fabs(vertLp));
		for (int c = 0; c < 2; ++c) {
			float x = dest[f * 2 + c];
			for (int s = 0; s < 2; ++s) {
				const float y = riaaB0[s] * x + riaaB1[s] * riaaX1[s][c] - riaaA1[s] * riaaY1[s][c];
				riaaX1[s][c] = x;
				riaaY1[s][c] = y;
				if (std::fabs(riaaX1[s][c]) < 1e-20f) {
					riaaX1[s][c] = 0.f;
				}
				if (std::fabs(riaaY1[s][c]) < 1e-20f) {
					riaaY1[s][c] = 0.f;
				}
				x = std::isfinite(y) ? y : 0.f;
				if (!std::isfinite(riaaY1[s][c])) {
					riaaX1[s][c] = 0.f;
					riaaY1[s][c] = 0.f;
					x = 0.f;
				}
			}
			riaaPeak = std::max(riaaPeak, std::fabs(x * riaaScale));
		}
	}
	const double den = std::sqrt(sl * sr);
	if (den > 1e-12) {
		const float corr = std::clamp(static_cast<float>(sc / den), -1.f, 1.f);
		const float prev = corrMeter.load(std::memory_order_relaxed);
		corrMeter.store(prev * 0.7f + corr * 0.3f, std::memory_order_relaxed);
	}
	publishMeter(verticalMeter, vertPeak);
	publishMeter(riaaMeter, riaaPeak);
}

Mixer::Mixer() : m_impl(std::make_unique<Impl>()) {}

Mixer::~Mixer() {
	stop();
}

bool Mixer::start() {
	if (m_impl->deviceInit) {
		return true;
	}
	// USB DACs often refuse the backend's short default period. Try the
	// requested rate, then longer periods, and refuse the null backend (it
	// returns success and plays nothing).
	struct Attempt {
		ma_uint32 periodFrames;
		ma_uint32 periodMs;
		ma_uint32 rate;
	};
	const Attempt attempts[] = {
		{static_cast<ma_uint32>(m_impl->wantPeriod), 0, static_cast<ma_uint32>(m_impl->wantRate)},
		{0, 20, static_cast<ma_uint32>(m_impl->wantRate)},
		{0, 50, 48000},
		{0, 100, 0},
	};

	ma_result last = MA_ERROR;
	for (const auto& a : attempts) {
		ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
		cfg.playback.format = ma_format_f32;
		cfg.playback.channels = 2;
		cfg.playback.shareMode = ma_share_mode_shared;
		cfg.playback.pDeviceID = m_impl->hasOutId ? &m_impl->outId : nullptr;
		cfg.sampleRate = a.rate;
		cfg.periodSizeInFrames = a.periodFrames;
		cfg.periodSizeInMilliseconds = a.periodMs;
		cfg.performanceProfile = ma_performance_profile_conservative;
		cfg.wasapi.noHardwareOffloading = MA_TRUE;
		cfg.dataCallback = &playbackCallback;
		cfg.pUserData = m_impl.get();
		last = ma_device_init(m_impl->outCtx, &cfg, &m_impl->device);
		if (last != MA_SUCCESS) {
			continue;
		}
		if (m_impl->device.pContext->backend == ma_backend_null) {
			ma_device_uninit(&m_impl->device);
			last = MA_NO_DEVICE;
			continue;
		}
		m_impl->deviceInit = true;
		m_impl->deviceRate = static_cast<float>(m_impl->device.sampleRate);

		const size_t blockFloats = static_cast<size_t>(kMaxBlockFrames) * 2;
		m_impl->mix.assign(blockFloats, 0.f);
		m_impl->scratch.assign(blockFloats, 0.f);
		m_impl->send.assign(blockFloats, 0.f);
		m_impl->wet.assign(blockFloats, 0.f);
		m_impl->setupCutMeters(m_impl->deviceRate);

		{
			std::lock_guard<std::mutex> lock(m_impl->mtx);
			m_impl->deviceName = m_impl->device.playback.name;
			m_impl->lastError.clear();
			for (const auto& synth : m_impl->synths) {
				synth->setup(m_impl->deviceRate, kMaxBlockFrames);
			}
			for (const auto& step : m_impl->fxSteps) {
				step.fx->setup(m_impl->deviceRate, kMaxBlockFrames);
			}
			for (const auto& step : m_impl->inserts) {
				step.fx->setup(m_impl->deviceRate, kMaxBlockFrames);
			}
		}

		if (ma_device_start(&m_impl->device) != MA_SUCCESS) {
			ma_device_uninit(&m_impl->device);
			m_impl->deviceInit = false;
			last = MA_ERROR;
			continue;
		}
		spdlog::info("[rigAudio] mixer playing on '{}' at {} Hz, {} frame period",
					 m_impl->device.playback.name, m_impl->device.sampleRate,
					 m_impl->device.playback.internalPeriodSizeInFrames);
		return true;
	}

	const std::string why = std::string(ma_result_description(last)) + " (" +
							std::to_string(static_cast<int>(last)) + ")";
	{
		std::lock_guard<std::mutex> lock(m_impl->mtx);
		m_impl->deviceName.clear();
		m_impl->lastError = why;
	}
	spdlog::warn("[rigAudio] playback device failed to start: {}", why);
	return false;
}

void Mixer::stop() {
	if (m_impl->deviceInit) {
		ma_device_uninit(&m_impl->device);
		m_impl->deviceInit = false;
	}
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	m_impl->deviceName.clear();
}

std::string Mixer::deviceName() const {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	return m_impl->deviceName;
}

std::string Mixer::lastError() const {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	return m_impl->lastError;
}

void Mixer::setOutputTarget(void* context, const void* deviceId) {
	auto* ctx = static_cast<ma_context*>(context);
	const auto* id = static_cast<const ma_device_id*>(deviceId);
	const bool sameCtx = ctx == m_impl->outCtx;
	const bool sameId = (id == nullptr && !m_impl->hasOutId) ||
						(id != nullptr && m_impl->hasOutId &&
						 std::memcmp(id, &m_impl->outId, sizeof(ma_device_id)) == 0);
	if (sameCtx && sameId) {
		return;
	}
	m_impl->outCtx = ctx;
	m_impl->hasOutId = id != nullptr;
	if (id) {
		m_impl->outId = *id;
	}
	if (!m_impl->deviceInit) {
		return;
	}
	stop();
	if (!start()) {
		spdlog::warn("[rigAudio] output device change failed");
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
	voice.pan = std::clamp(win.pan, -1.f, 1.f);
	voice.pitch = std::max(0.01f, pitch);
	voice.loop = loop;
	voice.frame = win.startFrame;
	voice.endFrame = win.endFrame;
	voice.gateFrame = win.gateFrame;
	voice.fadeInFrames = std::max(0.0, win.fadeInFrames);
	voice.fadeOutFrames = std::max(0.0, win.fadeOutFrames);
	voice.envelope = win.envelope;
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

void Mixer::setVoicePan(int voiceId, float pan) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	for (auto& voice : m_impl->voices) {
		if (voice.id == voiceId && !voice.done) {
			voice.pan = std::clamp(pan, -1.f, 1.f);
			return;
		}
	}
}

void Mixer::setVoicePitch(int voiceId, float pitch) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	for (auto& voice : m_impl->voices) {
		if (voice.id == voiceId && !voice.done) {
			voice.pitch = std::max(0.01f, pitch);
			return;
		}
	}
}

float Mixer::masterLevel() const {
	return m_impl->masterMeter.load(std::memory_order_relaxed);
}

float Mixer::masterCorrelation() const {
	return m_impl->corrMeter.load(std::memory_order_relaxed);
}

float Mixer::masterVertical() const {
	return m_impl->verticalMeter.load(std::memory_order_relaxed);
}

float Mixer::masterRiaaPeak() const {
	return m_impl->riaaMeter.load(std::memory_order_relaxed);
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
	return addSendFxInstance(std::move(fx), sendLevel, returnLevel);
}

ISendFx* Mixer::addSendFxInstance(std::unique_ptr<ISendFx> fx, float sendLevel,
								  float returnLevel) {
	if (!fx) {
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

ISendFx* Mixer::addInsertFx(const std::string& id, float mix) {
	auto fx = createSendFx(id);
	if (!fx) {
		spdlog::warn("[rigAudio] unknown insert fx '{}'", id);
		return nullptr;
	}
	return addInsertFxInstance(std::move(fx), mix);
}

ISendFx* Mixer::addInsertFxInstance(std::unique_ptr<ISendFx> fx, float mix) {
	if (!fx) {
		return nullptr;
	}
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	if (m_impl->deviceInit) {
		fx->setup(m_impl->deviceRate, kMaxBlockFrames);
	}
	m_impl->inserts.push_back({std::move(fx), std::clamp(mix, 0.f, 1.f)});
	return m_impl->inserts.back().fx.get();
}

void Mixer::setInsertMix(int index, float mix) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	if (index < 0 || index >= static_cast<int>(m_impl->inserts.size())) {
		return;
	}
	m_impl->inserts[static_cast<size_t>(index)].mix = std::clamp(mix, 0.f, 1.f);
}

float Mixer::insertMix(int index) const {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	if (index < 0 || index >= static_cast<int>(m_impl->inserts.size())) {
		return 0.f;
	}
	return m_impl->inserts[static_cast<size_t>(index)].mix;
}

ISendFx* Mixer::insertFx(int index) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	if (index < 0 || index >= static_cast<int>(m_impl->inserts.size())) {
		return nullptr;
	}
	return m_impl->inserts[static_cast<size_t>(index)].fx.get();
}

void Mixer::removeInsertFx(int index) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	if (index < 0 || index >= static_cast<int>(m_impl->inserts.size())) {
		return;
	}
	m_impl->inserts.erase(m_impl->inserts.begin() + index);
}

void Mixer::moveInsertFx(int from, int to) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	const int n = static_cast<int>(m_impl->inserts.size());
	if (from < 0 || from >= n || to < 0 || to >= n || from == to) {
		return;
	}
	InsertStep step = std::move(m_impl->inserts[static_cast<size_t>(from)]);
	m_impl->inserts.erase(m_impl->inserts.begin() + from);
	m_impl->inserts.insert(m_impl->inserts.begin() + to, std::move(step));
}

int Mixer::insertCount() const {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	return static_cast<int>(m_impl->inserts.size());
}

void Mixer::clearInsertFx() {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	m_impl->inserts.clear();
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

void Mixer::setOutputTap(bool on) {
	if (on) {
		if (m_impl->tapOn.load(std::memory_order_acquire)) {
			return;
		}
		std::vector<float> ring(static_cast<size_t>(Impl::kTapFrames) * 2, 0.f);
		std::lock_guard<std::mutex> lock(m_impl->mtx);
		m_impl->tapRing.swap(ring);
		m_impl->tapWrite.store(0, std::memory_order_relaxed);
		m_impl->tapRead.store(0, std::memory_order_relaxed);
		m_impl->tapOverflow.store(false, std::memory_order_relaxed);
		m_impl->tapOn.store(true, std::memory_order_release);
		return;
	}
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	m_impl->tapOn.store(false, std::memory_order_release);
}

bool Mixer::outputTap() const {
	return m_impl->tapOn.load(std::memory_order_acquire);
}

void Mixer::takeOutputTap(std::vector<float>& out) {
	out.clear();
	if (m_impl->tapRing.empty()) {
		return;
	}
	const uint32_t cap = static_cast<uint32_t>(m_impl->tapRing.size() / 2);
	const uint32_t r = m_impl->tapRead.load(std::memory_order_relaxed);
	const uint32_t w = m_impl->tapWrite.load(std::memory_order_acquire);
	if (r == w) {
		return;
	}
	const uint32_t n = (w + cap - r) % cap;
	out.resize(static_cast<size_t>(n) * 2);
	const uint32_t first = std::min(n, cap - r);
	std::memcpy(out.data(), m_impl->tapRing.data() + static_cast<size_t>(r) * 2,
				static_cast<size_t>(first) * 2 * sizeof(float));
	if (first < n) {
		std::memcpy(out.data() + static_cast<size_t>(first) * 2, m_impl->tapRing.data(),
					static_cast<size_t>(n - first) * 2 * sizeof(float));
	}
	m_impl->tapRead.store((r + n) % cap, std::memory_order_release);
}

bool Mixer::outputTapOverflow() const {
	return m_impl->tapOverflow.load(std::memory_order_relaxed);
}

void Mixer::copyLatestOutput(std::vector<float>& out, int frames) const {
	out.clear();
	if (m_impl->peekRing.empty() || frames <= 0) {
		return;
	}
	const uint32_t cap = static_cast<uint32_t>(m_impl->peekRing.size() / 2);
	const uint32_t n = std::min(static_cast<uint32_t>(frames), cap);
	out.resize(static_cast<size_t>(n) * 2);
	const uint32_t w = m_impl->peekWrite.load(std::memory_order_acquire);
	const uint32_t start = (w + cap - n) % cap;
	const uint32_t first = std::min(n, cap - start);
	std::memcpy(out.data(), m_impl->peekRing.data() + static_cast<size_t>(start) * 2,
				static_cast<size_t>(first) * 2 * sizeof(float));
	if (first < n) {
		std::memcpy(out.data() + static_cast<size_t>(first) * 2, m_impl->peekRing.data(),
					static_cast<size_t>(n - first) * 2 * sizeof(float));
	}
}

} // namespace audio
} // namespace rigkit
