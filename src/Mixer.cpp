#include "Mixer.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

#include <spdlog/spdlog.h>

#include "miniaudio.h"

namespace rigkit {
namespace audio {

namespace {

/// One playing sample instance.
struct Voice {
	int id = 0;
	std::shared_ptr<AudioFile> file;
	double frame = 0.0; ///< read position in file frames
	float gain = 1.f;
	float pitch = 1.f;
	bool loop = false;
	bool done = false;
};

/// One send effect with its bus levels.
struct FxStep {
	std::unique_ptr<ISendFx> fx;
	float sendLevel = 1.f;
	float returnLevel = 1.f;
};

/// Add one voice's next `frames` into `mix` (stereo interleaved), linear interp.
void mixVoice(Voice& voice, float* mix, int frames, float deviceRate) {
	const AudioFile& file = *voice.file;
	const auto totalFrames = static_cast<double>(file.frames());
	const int channels = file.channels();
	const float step =
		deviceRate > 0.f ? static_cast<float>(file.sampleRate()) / deviceRate * voice.pitch : 1.f;
	const float* data = file.data();

	for (int f = 0; f < frames; ++f) {
		if (voice.frame >= totalFrames) {
			if (!voice.loop || totalFrames <= 0.0) {
				voice.done = true;
				return;
			}
			voice.frame = std::fmod(voice.frame, totalFrames);
		}
		const auto i0 = static_cast<uint64_t>(voice.frame);
		const float frac = static_cast<float>(voice.frame - static_cast<double>(i0));
		const uint64_t i1 = i0 + 1 < file.frames() ? i0 + 1 : (voice.loop ? 0 : i0);
		float left;
		float right;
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
		mix[f * 2] += left * voice.gain;
		mix[f * 2 + 1] += right * voice.gain;
		voice.frame += static_cast<double>(step);
	}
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
	int nextVoiceId = 1;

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
			if (!voice.done) {
				mixVoice(voice, mixPtr, block, deviceRate);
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

		for (int i = 0; i < block * 2; ++i) {
			out[(offset * 2) + static_cast<ma_uint32>(i)] =
				std::clamp(mixPtr[i] * masterGain, -1.f, 1.f);
		}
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
	cfg.sampleRate = 0; // device native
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
	spdlog::info("[rigAudio] mixer playing on '{}' at {} Hz", m_impl->device.playback.name,
				 m_impl->device.sampleRate);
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

int Mixer::play(std::shared_ptr<AudioFile> file, float gain, float pitch, bool loop) {
	if (!file || !file->loaded()) {
		return -1;
	}
	Voice voice;
	voice.file = std::move(file);
	voice.gain = gain;
	voice.pitch = std::max(0.01f, pitch);
	voice.loop = loop;
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	voice.id = m_impl->nextVoiceId++;
	m_impl->voices.push_back(std::move(voice));
	return m_impl->voices.back().id;
}

void Mixer::stopVoice(int voiceId) {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	for (auto& voice : m_impl->voices) {
		if (voice.id == voiceId) {
			voice.done = true;
		}
	}
}

void Mixer::stopAllVoices() {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	for (auto& voice : m_impl->voices) {
		voice.done = true;
	}
}

int Mixer::activeVoices() const {
	std::lock_guard<std::mutex> lock(m_impl->mtx);
	return static_cast<int>(m_impl->voices.size());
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

} // namespace audio
} // namespace rigkit
