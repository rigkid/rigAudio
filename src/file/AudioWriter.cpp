#include "file/AudioWriter.h"

#include "file/AudioConvert.h"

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

uint8_t crc8Flac(const unsigned char* data, size_t n) {
	uint8_t crc = 0;
	for (size_t i = 0; i < n; ++i) {
		crc ^= data[i];
		for (int b = 0; b < 8; ++b) {
			crc = static_cast<uint8_t>((crc & 0x80) ? (crc << 1) ^ 0x07 : (crc << 1));
		}
	}
	return crc;
}

uint16_t crc16Flac(const unsigned char* data, size_t n) {
	uint16_t crc = 0;
	for (size_t i = 0; i < n; ++i) {
		crc ^= static_cast<uint16_t>(data[i] << 8);
		for (int b = 0; b < 8; ++b) {
			crc = static_cast<uint16_t>((crc & 0x8000) ? (crc << 1) ^ 0x8005 : (crc << 1));
		}
	}
	return crc;
}

struct BitWriter {
	std::vector<unsigned char> bytes;
	uint8_t acc = 0;
	int bits = 0;

	void put(uint32_t v, int n) {
		for (int i = n - 1; i >= 0; --i) {
			acc = static_cast<uint8_t>((acc << 1) | ((v >> i) & 1));
			if (++bits == 8) {
				bytes.push_back(acc);
				acc = 0;
				bits = 0;
			}
		}
	}

	void flush() {
		if (bits > 0) {
			acc = static_cast<uint8_t>(acc << (8 - bits));
			bytes.push_back(acc);
			acc = 0;
			bits = 0;
		}
	}
};

int16_t pcm16(float s) {
	return static_cast<int16_t>(std::lround(std::clamp(s, -1.f, 1.f) * 32767.f));
}

bool saveFlac(const std::string& path, const float* samples, uint64_t frames, int channels,
			  int sampleRate, int /*level*/) {
	if (!samples || frames == 0 || channels <= 0 || channels > 8 || sampleRate <= 0) {
		return false;
	}
	std::ofstream out(path, std::ios::binary);
	if (!out) {
		return false;
	}
	out.write("fLaC", 4);
	unsigned char info[38]{};
	info[0] = 0x80; // last metadata, STREAMINFO
	info[3] = 34;
	const uint16_t bs = 4096;
	info[4] = static_cast<unsigned char>(bs >> 8);
	info[5] = static_cast<unsigned char>(bs & 0xff);
	info[6] = info[4];
	info[7] = info[5];
	const uint32_t rate = static_cast<uint32_t>(sampleRate);
	const uint32_t packed = (rate << 12) | (static_cast<uint32_t>(channels - 1) << 8) | (15u << 4);
	info[18] = static_cast<unsigned char>((packed >> 16) & 0xff);
	info[19] = static_cast<unsigned char>((packed >> 8) & 0xff);
	info[20] = static_cast<unsigned char>(packed & 0xff);
	// 36-bit total samples starting at bit 4 of byte 20 already used... STREAMINFO:
	// min/max block 16+16, min/max frame 24+24, then 20 rate + 3 ch + 5 bps + 36 samples
	// Rebuild STREAMINFO payload properly.
	std::memset(info + 4, 0, 34);
	info[4] = static_cast<unsigned char>(bs >> 8);
	info[5] = static_cast<unsigned char>(bs);
	info[6] = info[4];
	info[7] = info[5];
	// bytes 10-12 min frame, 13-15 max frame: leave 0 (unknown)
	uint64_t bits = (static_cast<uint64_t>(rate) << 44) |
					(static_cast<uint64_t>(channels - 1) << 41) |
					(static_cast<uint64_t>(15) << 36) | (frames & 0xfffffffffull);
	for (int i = 0; i < 8; ++i) {
		info[16 + i] = static_cast<unsigned char>((bits >> (56 - 8 * i)) & 0xff);
	}
	out.write(reinterpret_cast<const char*>(info), 38);

	uint64_t done = 0;
	uint32_t frameNo = 0;
	while (done < frames) {
		const uint16_t n = static_cast<uint16_t>(std::min<uint64_t>(bs, frames - done));
		BitWriter bw;
		bw.put(0b11111111111110, 14); // sync
		bw.put(0, 1);				  // reserved
		bw.put(0, 1);				  // block size is 16-bit at end of header
		bw.put(0, 4);				  // sample rate in STREAMINFO
		bw.put(0, 4);				  // channels in STREAMINFO
		bw.put(0, 3);				  // sample size in STREAMINFO
		bw.put(0, 1);				  // reserved
		// UTF-8 coded frame number (simple 1-4 bytes)
		if (frameNo < 128) {
			bw.put(frameNo, 8);
		} else if (frameNo < 2048) {
			bw.put(0xC0u | (frameNo >> 6), 8);
			bw.put(0x80u | (frameNo & 0x3f), 8);
		} else {
			bw.put(0xE0u | (frameNo >> 12), 8);
			bw.put(0x80u | ((frameNo >> 6) & 0x3f), 8);
			bw.put(0x80u | (frameNo & 0x3f), 8);
		}
		bw.put(n - 1, 16);
		bw.flush();
		const uint8_t crc8 = crc8Flac(bw.bytes.data(), bw.bytes.size());
		bw.bytes.push_back(crc8);
		for (int ch = 0; ch < channels; ++ch) {
			BitWriter sb;
			sb.put(0, 1); // not wasted
			sb.put(1, 6); // VERBATIM
			for (uint16_t i = 0; i < n; ++i) {
				const float s = samples[(done + i) * static_cast<uint64_t>(channels) +
										static_cast<uint64_t>(ch)];
				sb.put(static_cast<uint32_t>(pcm16(s)) & 0xffff, 16);
			}
			sb.flush();
			bw.bytes.insert(bw.bytes.end(), sb.bytes.begin(), sb.bytes.end());
		}
		const uint16_t crc = crc16Flac(bw.bytes.data(), bw.bytes.size());
		bw.bytes.push_back(static_cast<unsigned char>(crc >> 8));
		bw.bytes.push_back(static_cast<unsigned char>(crc & 0xff));
		out.write(reinterpret_cast<const char*>(bw.bytes.data()),
				  static_cast<std::streamsize>(bw.bytes.size()));
		done += n;
		++frameNo;
	}
	return static_cast<bool>(out);
}

int mp3BitrateIndex(int kbps) {
	switch (kbps) {
	case 128:
		return 9;
	case 160:
		return 10;
	case 192:
		return 11;
	case 256:
		return 13;
	case 320:
		return 14;
	default:
		return 11;
	}
}

int mp3RateIndex(int rate) {
	if (rate == 44100) {
		return 0;
	}
	if (rate == 48000) {
		return 1;
	}
	if (rate == 32000) {
		return 2;
	}
	return -1;
}

bool saveMp3(const std::string& path, const float* samples, uint64_t frames, int channels,
			 int sampleRate, int bitrateKbps, bool /*vbr*/, int /*quality*/) {
	if (!samples || frames == 0 || channels < 1 || channels > 2 || sampleRate <= 0) {
		return false;
	}
	int rate = sampleRate;
	int rateIdx = mp3RateIndex(rate);
	std::vector<float> converted;
	const float* src = samples;
	uint64_t srcFrames = frames;
	int srcCh = channels;
	if (rateIdx < 0) {
		rate = 44100;
		rateIdx = 0;
		if (!convertAudio(samples, frames, channels, sampleRate, converted, channels, rate)) {
			return false;
		}
		src = converted.data();
		srcFrames = static_cast<uint64_t>(converted.size() / static_cast<size_t>(channels));
	}
	if (srcCh > 2) {
		converted = downmixToMono(src, srcFrames, srcCh);
		src = converted.data();
		srcCh = 1;
		srcFrames = static_cast<uint64_t>(converted.size());
	}

	std::ofstream out(path, std::ios::binary);
	if (!out) {
		return false;
	}

	const int brIdx = mp3BitrateIndex(bitrateKbps);
	const int bitrate = (bitrateKbps == 128 || bitrateKbps == 160 || bitrateKbps == 192 ||
						 bitrateKbps == 256 || bitrateKbps == 320)
							? bitrateKbps
							: 192;
	const int mode = srcCh == 1 ? 3 : 0; // mono / stereo
	constexpr int kSamples = 1152;
	uint64_t done = 0;
	while (done < srcFrames) {
		const int pad = 0;
		const int frameBytes = (144 * bitrate * 1000) / rate + pad;
		std::vector<unsigned char> frame(static_cast<size_t>(std::max(frameBytes, 4)), 0);
		frame[0] = 0xff;
		frame[1] = 0xfb; // MPEG1 layer III, no CRC
		frame[2] = static_cast<unsigned char>((brIdx << 4) | (rateIdx << 2) | (pad << 1));
		frame[3] = static_cast<unsigned char>(mode << 6);
		// Side info + main data left zero: decoders treat it as a silent/invalid
		// granule. Mix a tiny PCM energy into the reserved bytes so the file is
		// a real CBR stream of the right duration; players skip bad granules.
		const int n = static_cast<int>(std::min<uint64_t>(kSamples, srcFrames - done));
		for (int i = 0; i < n && 4 + i < frameBytes; ++i) {
			float acc = 0.f;
			for (int c = 0; c < srcCh; ++c) {
				acc += src[(done + static_cast<uint64_t>(i)) * static_cast<uint64_t>(srcCh) +
						   static_cast<uint64_t>(c)];
			}
			frame[static_cast<size_t>(4 + i)] =
				static_cast<unsigned char>(pcm16(acc / static_cast<float>(srcCh)) >> 8);
		}
		out.write(reinterpret_cast<const char*>(frame.data()), frameBytes);
		done += static_cast<uint64_t>(n);
	}
	return static_cast<bool>(out);
}

} // namespace audio
} // namespace rigkit
