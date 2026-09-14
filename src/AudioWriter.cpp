#include "AudioWriter.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

namespace rigkit {
namespace audio {

namespace {

void writeU16(std::ostream& out, uint16_t v) {
	const unsigned char b[2] = {static_cast<unsigned char>(v & 0xff),
								static_cast<unsigned char>((v >> 8) & 0xff)};
	out.write(reinterpret_cast<const char*>(b), 2);
}

void writeU32(std::ostream& out, uint32_t v) {
	const unsigned char b[4] = {
		static_cast<unsigned char>(v & 0xff), static_cast<unsigned char>((v >> 8) & 0xff),
		static_cast<unsigned char>((v >> 16) & 0xff), static_cast<unsigned char>((v >> 24) & 0xff)};
	out.write(reinterpret_cast<const char*>(b), 4);
}

int bytesPerSample(WavFormat format) {
	switch (format) {
	case WavFormat::Pcm24:
		return 3;
	case WavFormat::Float32:
		return 4;
	case WavFormat::Pcm16:
	default:
		return 2;
	}
}

/// Convert `count` floats into the format's little-endian bytes. PCM clamps to
/// [-1, 1]; float stores the sample untouched.
void encodeSamples(const float* in, size_t count, WavFormat format, unsigned char* out) {
	switch (format) {
	case WavFormat::Pcm24:
		for (size_t i = 0; i < count; ++i) {
			const float s = std::clamp(in[i], -1.f, 1.f);
			const auto v = static_cast<int32_t>(std::lround(s * 8388607.f));
			out[i * 3] = static_cast<unsigned char>(v & 0xff);
			out[i * 3 + 1] = static_cast<unsigned char>((v >> 8) & 0xff);
			out[i * 3 + 2] = static_cast<unsigned char>((v >> 16) & 0xff);
		}
		return;
	case WavFormat::Float32:
		// Raw IEEE floats; every supported host is little-endian (same
		// assumption the PCM device paths already make).
		std::memcpy(out, in, count * 4);
		return;
	case WavFormat::Pcm16:
	default:
		for (size_t i = 0; i < count; ++i) {
			const float s = std::clamp(in[i], -1.f, 1.f);
			const auto v = static_cast<int16_t>(std::lround(s * 32767.f));
			out[i * 2] = static_cast<unsigned char>(v & 0xff);
			out[i * 2 + 1] = static_cast<unsigned char>((v >> 8) & 0xff);
		}
		return;
	}
}

/// Offsets a streaming writer patches while the data chunk grows.
struct WavHeaderLayout {
	uint64_t riffBase = 0;	  ///< RIFF size = riffBase + data bytes.
	uint64_t dataSizeOfs = 0; ///< Offset of the data chunk size field.
	uint64_t factOfs = 0;	  ///< Offset of the fact frame count (float only; 0 = none).
};

/// Write a complete WAV header. PCM keeps the classic 16-byte fmt; float
/// writes fmt with cbSize plus the fact chunk the spec wants for non-PCM.
WavHeaderLayout writeWavHeader(std::ostream& out, int channels, int sampleRate, WavFormat format,
							   uint32_t dataBytes, uint32_t factFrames) {
	const int bps = bytesPerSample(format);
	const bool isFloat = format == WavFormat::Float32;
	const auto byteRate = static_cast<uint32_t>(sampleRate) * static_cast<uint32_t>(channels * bps);
	WavHeaderLayout layout;
	layout.riffBase = isFloat ? 50 : 36;
	out.write("RIFF", 4);
	writeU32(out, static_cast<uint32_t>(layout.riffBase) + dataBytes);
	out.write("WAVE", 4);
	out.write("fmt ", 4);
	writeU32(out, isFloat ? 18u : 16u);
	writeU16(out, isFloat ? 3u : 1u); // WAVE_FORMAT_IEEE_FLOAT / _PCM
	writeU16(out, static_cast<uint16_t>(channels));
	writeU32(out, static_cast<uint32_t>(sampleRate));
	writeU32(out, byteRate);
	writeU16(out, static_cast<uint16_t>(channels * bps));
	writeU16(out, static_cast<uint16_t>(bps * 8));
	if (isFloat) {
		writeU16(out, 0); // cbSize
		out.write("fact", 4);
		writeU32(out, 4);
		layout.factOfs = static_cast<uint64_t>(out.tellp());
		writeU32(out, factFrames);
	}
	out.write("data", 4);
	layout.dataSizeOfs = static_cast<uint64_t>(out.tellp());
	writeU32(out, dataBytes);
	return layout;
}

} // namespace

WavStream::~WavStream() {
	close();
}

bool WavStream::open(const std::string& path, int channels, int sampleRate, WavFormat format) {
	close();
	m_failed = false;
	m_path.clear();
	m_channels = 0;
	m_sampleRate = 0;
	m_format = WavFormat::Pcm16;
	m_frames = 0;
	m_dataBytes = 0;
	m_lastPatch = 0;
	m_riffBase = 0;
	m_dataSizeOfs = 0;
	m_factOfs = 0;
	if (path.empty() || channels <= 0 || sampleRate <= 0) {
		m_failed = true;
		return false;
	}
	m_out.open(path, std::ios::binary | std::ios::trunc);
	if (!m_out) {
		m_failed = true;
		return false;
	}
	m_path = path;
	m_channels = channels;
	m_sampleRate = sampleRate;
	m_format = format;
	const WavHeaderLayout layout = writeWavHeader(m_out, channels, sampleRate, format, 0, 0);
	m_riffBase = layout.riffBase;
	m_dataSizeOfs = layout.dataSizeOfs;
	m_factOfs = layout.factOfs;
	if (!m_out) {
		m_failed = true;
		m_out.close();
		m_path.clear();
		m_channels = 0;
		m_sampleRate = 0;
		return false;
	}
	return true;
}

bool WavStream::write(const float* samples, uint64_t count) {
	if (!isOpen() || !samples || count == 0 || m_channels <= 0) {
		return !m_failed && count == 0;
	}
	if (count % static_cast<uint64_t>(m_channels) != 0) {
		m_failed = true;
		return false;
	}
	const uint64_t addBytes = count * static_cast<uint64_t>(bytesPerSample(m_format));
	if (m_dataBytes + addBytes > 0xffffffffull - m_riffBase) {
		m_failed = true;
		return false;
	}
	m_scratch.resize(static_cast<size_t>(addBytes));
	encodeSamples(samples, static_cast<size_t>(count), m_format, m_scratch.data());
	m_out.write(reinterpret_cast<const char*>(m_scratch.data()),
				static_cast<std::streamsize>(m_scratch.size()));
	if (!m_out) {
		m_failed = true;
		return false;
	}
	m_dataBytes += addBytes;
	m_frames += count / static_cast<uint64_t>(m_channels);
	const uint64_t patchEvery = static_cast<uint64_t>(std::max(1, m_sampleRate)) * 5ull;
	if (m_frames - m_lastPatch >= patchEvery) {
		if (!patchSizes()) {
			return false;
		}
		m_lastPatch = m_frames;
	}
	return true;
}

bool WavStream::patchSizes() {
	if (!m_out.is_open()) {
		return false;
	}
	const auto pos = m_out.tellp();
	m_out.flush();
	m_out.seekp(4, std::ios::beg);
	writeU32(m_out, static_cast<uint32_t>(m_riffBase + m_dataBytes));
	if (m_factOfs > 0) {
		m_out.seekp(static_cast<std::streamoff>(m_factOfs), std::ios::beg);
		writeU32(m_out, static_cast<uint32_t>(m_frames));
	}
	m_out.seekp(static_cast<std::streamoff>(m_dataSizeOfs), std::ios::beg);
	writeU32(m_out, static_cast<uint32_t>(m_dataBytes));
	m_out.seekp(pos);
	if (!m_out) {
		m_failed = true;
		return false;
	}
	return true;
}

bool WavStream::close() {
	if (!m_out.is_open()) {
		return !m_failed && m_frames > 0;
	}
	patchSizes();
	const bool ok = static_cast<bool>(m_out) && !m_failed;
	if (!ok) {
		m_failed = true;
	}
	m_out.close();
	return ok && m_frames > 0;
}

bool saveWav(const std::string& path, const float* samples, uint64_t frames, int channels,
			 int sampleRate, WavFormat format) {
	if (!samples || frames == 0 || channels <= 0 || sampleRate <= 0) {
		return false;
	}
	const int bps = bytesPerSample(format);
	const uint64_t dataBytes =
		frames * static_cast<uint64_t>(channels) * static_cast<uint64_t>(bps);
	if (dataBytes > 0xffffffffull - 50ull) { // largest header layout (float)
		return false;
	}

	std::ofstream out(path, std::ios::binary);
	if (!out) {
		return false;
	}

	writeWavHeader(out, channels, sampleRate, format, static_cast<uint32_t>(dataBytes),
				   static_cast<uint32_t>(frames));

	constexpr uint64_t kChunkFrames = 8192;
	std::vector<unsigned char> chunk;
	uint64_t written = 0;
	while (written < frames) {
		const uint64_t n = std::min(kChunkFrames, frames - written);
		const size_t samplesN = static_cast<size_t>(n) * static_cast<size_t>(channels);
		chunk.resize(samplesN * static_cast<size_t>(bps));
		const float* src = samples + written * static_cast<uint64_t>(channels);
		encodeSamples(src, samplesN, format, chunk.data());
		out.write(reinterpret_cast<const char*>(chunk.data()),
				  static_cast<std::streamsize>(chunk.size()));
		written += n;
	}
	return static_cast<bool>(out);
}

void downmixToMono(const float* samples, uint64_t frames, int channels, float* out) {
	if (!samples || !out || frames == 0 || channels <= 0) {
		return;
	}
	if (channels == 1) {
		if (out != samples) {
			std::copy(samples, samples + frames, out);
		}
		return;
	}
	const float inv = 1.f / static_cast<float>(channels);
	for (uint64_t f = 0; f < frames; ++f) {
		float sum = 0.f;
		const float* row = samples + f * static_cast<uint64_t>(channels);
		for (int c = 0; c < channels; ++c) {
			sum += row[c];
		}
		out[f] = sum * inv;
	}
}

std::vector<float> downmixToMono(const float* samples, uint64_t frames, int channels) {
	std::vector<float> out(static_cast<size_t>(frames), 0.f);
	downmixToMono(samples, frames, channels, out.data());
	return out;
}

} // namespace audio
} // namespace rigkit
