#include "file/AudioFile.h"

#include <algorithm>

#include <spdlog/spdlog.h>

#include "miniaudio.h"

namespace rigkit {
namespace audio {

bool AudioFile::load(const std::string& filePath) {
	unload();

	ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0); // file-native layout
	ma_decoder decoder{};
	if (ma_decoder_init_file(filePath.c_str(), &cfg, &decoder) != MA_SUCCESS) {
		spdlog::warn("[rigAudio] cannot decode '{}' (WAV/FLAC/MP3 supported)", filePath);
		return false;
	}

	ma_uint64 totalFrames = 0;
	if (ma_decoder_get_length_in_pcm_frames(&decoder, &totalFrames) != MA_SUCCESS ||
		totalFrames == 0) {
		// Length unknown (some MP3s): decode in growing chunks instead.
		totalFrames = 0;
	}

	const int channels = static_cast<int>(decoder.outputChannels);
	const int sampleRate = static_cast<int>(decoder.outputSampleRate);
	std::vector<float> samples;
	if (totalFrames > 0) {
		samples.resize(static_cast<size_t>(totalFrames) * static_cast<size_t>(channels));
		ma_uint64 readFrames = 0;
		ma_decoder_read_pcm_frames(&decoder, samples.data(), totalFrames, &readFrames);
		samples.resize(static_cast<size_t>(readFrames) * static_cast<size_t>(channels));
		m_frames = readFrames;
	} else {
		constexpr ma_uint64 kChunkFrames = 65536;
		std::vector<float> chunk(static_cast<size_t>(kChunkFrames) * static_cast<size_t>(channels));
		ma_uint64 readFrames = 0;
		do {
			readFrames = 0;
			ma_decoder_read_pcm_frames(&decoder, chunk.data(), kChunkFrames, &readFrames);
			samples.insert(samples.end(), chunk.begin(),
						   chunk.begin() +
							   static_cast<size_t>(readFrames) * static_cast<size_t>(channels));
			m_frames += readFrames;
		} while (readFrames == kChunkFrames);
	}
	ma_decoder_uninit(&decoder);

	if (m_frames == 0) {
		spdlog::warn("[rigAudio] '{}' decoded to zero frames", filePath);
		m_frames = 0;
		return false;
	}

	m_samples = std::move(samples);
	m_channels = channels;
	m_sampleRate = sampleRate;
	m_path = filePath;
	spdlog::info("[rigAudio] loaded '{}' - {} ch, {} Hz, {:.2f} s", filePath, m_channels,
				 m_sampleRate, seconds());
	return true;
}

bool AudioFile::assign(std::vector<float> samples, int channels, int sampleRate) {
	if (channels <= 0 || sampleRate <= 0) {
		return false;
	}
	const size_t ch = static_cast<size_t>(channels);
	if (samples.size() % ch != 0) {
		return false;
	}
	m_samples = std::move(samples);
	m_channels = channels;
	m_sampleRate = sampleRate;
	m_frames = static_cast<uint64_t>(m_samples.size() / ch);
	return true;
}

bool AudioFile::append(const float* samples, uint64_t frames) {
	if (!samples || frames == 0 || m_channels <= 0 || m_sampleRate <= 0) {
		return false;
	}
	const size_t n = static_cast<size_t>(frames) * static_cast<size_t>(m_channels);
	const size_t need = m_samples.size() + n;
	if (need > m_samples.capacity()) {
		const size_t chunk =
			static_cast<size_t>(m_sampleRate) * static_cast<size_t>(m_channels) * 8;
		m_samples.reserve(need + chunk);
	}
	m_samples.insert(m_samples.end(), samples, samples + n);
	m_frames += frames;
	return true;
}

void AudioFile::unload() {
	m_samples.clear();
	m_samples.shrink_to_fit();
	m_path.clear();
	m_frames = 0;
	m_channels = 0;
	m_sampleRate = 0;
}

float AudioFile::seconds() const {
	return m_sampleRate > 0 ? static_cast<float>(m_frames) / static_cast<float>(m_sampleRate) : 0.f;
}

float AudioFile::sample(uint64_t frame, int channel) const {
	if (m_samples.empty() || m_channels <= 0) {
		return 0.f;
	}
	frame = std::min(frame, m_frames - 1);
	channel = std::clamp(channel, 0, m_channels - 1);
	return m_samples[static_cast<size_t>(frame) * static_cast<size_t>(m_channels) +
					 static_cast<size_t>(channel)];
}

} // namespace audio
} // namespace rigkit
