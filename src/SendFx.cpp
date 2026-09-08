#include "ISendFx.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <vector>

namespace rigkit {
namespace audio {

namespace {

std::map<std::string, SendFxCreator>& creators() {
	static std::map<std::string, SendFxCreator> map;
	return map;
}

/// Send copied straight to wet - chain placeholder and wiring test.
class PassSendFx : public ISendFx {
  public:
	void setup(float, int) override {}
	void reset() override {}
	void process(const float* send, float* wet, int frames) override {
		std::memcpy(wet, send, static_cast<size_t>(frames) * 2 * sizeof(float));
	}
};

/// One delay line with feedback comb / allpass read-write helpers.
struct DelayLine {
	std::vector<float> buf;
	int pos = 0;

	void resize(int len) {
		buf.assign(static_cast<size_t>(std::max(1, len)), 0.f);
		pos = 0;
	}
	void clear() { std::fill(buf.begin(), buf.end(), 0.f); }
	float comb(float in, float feedback) {
		const float out = buf[pos];
		buf[pos] = in + out * feedback;
		if (++pos >= static_cast<int>(buf.size())) {
			pos = 0;
		}
		return out;
	}
	float allpass(float in, float gain) {
		const float delayed = buf[pos];
		const float out = delayed - gain * in;
		buf[pos] = in + gain * delayed;
		if (++pos >= static_cast<int>(buf.size())) {
			pos = 0;
		}
		return out;
	}
};

/**
 * @brief Schroeder reverb - 4 parallel combs into 3 series allpasses per channel.
 * @details Classic 44.1 kHz lengths scaled to the device rate; the right channel
 * runs slightly longer lines for stereo spread. `time` 0..1 maps to comb
 * feedback, `level` scales the wet output.
 */
class SchroederSendFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		static constexpr int kCombs44k[4] = {1116, 1188, 1277, 1356};
		static constexpr int kAllpass44k[3] = {556, 441, 341};
		static constexpr int kSpread = 23;
		const float scale = m_sampleRate / 44100.f;
		for (int c = 0; c < 2; ++c) {
			for (int i = 0; i < 4; ++i) {
				m_comb[c][i].resize(
					static_cast<int>(static_cast<float>(kCombs44k[i] + c * kSpread) * scale));
			}
			for (int i = 0; i < 3; ++i) {
				m_allpass[c][i].resize(
					static_cast<int>(static_cast<float>(kAllpass44k[i] + c * kSpread) * scale));
			}
		}
	}

	void reset() override {
		for (int c = 0; c < 2; ++c) {
			for (auto& d : m_comb[c]) {
				d.clear();
			}
			for (auto& d : m_allpass[c]) {
				d.clear();
			}
		}
	}

	void process(const float* send, float* wet, int frames) override {
		const float feedback = 0.5f + 0.48f * std::clamp(m_time, 0.f, 1.f);
		for (int f = 0; f < frames; ++f) {
			for (int c = 0; c < 2; ++c) {
				const float in = send[f * 2 + c];
				float acc = 0.f;
				for (auto& d : m_comb[c]) {
					acc += d.comb(in, feedback);
				}
				acc *= 0.25f;
				for (auto& d : m_allpass[c]) {
					acc = d.allpass(acc, 0.5f);
				}
				wet[f * 2 + c] = acc * m_level;
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "time") {
			m_time = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "level") {
			m_level = std::clamp(value, 0.f, 2.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "time") {
			return m_time;
		}
		if (id == "level") {
			return m_level;
		}
		return 0.f;
	}

  private:
	float m_sampleRate = 44100.f;
	float m_time = 0.7f;
	float m_level = 0.7f;
	DelayLine m_comb[2][4];
	DelayLine m_allpass[2][3];
};

/**
 * @brief Bit/rate crusher into a resonant lowpass.
 * @details `crush` 0..1 raises sample-hold length and drops quantize depth;
 * `cutoff` 0..1 sweeps the Chamberlin SVF exponentially 40 Hz .. 18 kHz;
 * `resonance` 0..1 raises filter Q.
 */
class BitcrushSendFx : public ISendFx {
  public:
	void setup(float sampleRate, int) override {
		m_sampleRate = sampleRate > 0.f ? sampleRate : 44100.f;
		reset();
	}

	void reset() override {
		m_holdCount = 0;
		for (int c = 0; c < 2; ++c) {
			m_held[c] = 0.f;
			m_low[c] = 0.f;
			m_band[c] = 0.f;
		}
	}

	void process(const float* send, float* wet, int frames) override {
		const float crush = std::clamp(m_crush, 0.f, 1.f);
		const int holdLen = 1 + static_cast<int>(crush * crush * 63.f);
		const float bits = 16.f - crush * 13.f; // 16 .. 3 bits
		const float steps = std::exp2(bits - 1.f);
		const float hz = 40.f * std::exp(std::clamp(m_cutoff, 0.f, 1.f) * 6.109f); // .. ~18 kHz
		const float f1 =
			2.f * std::sin(3.14159265f * std::min(hz / m_sampleRate, 0.24f)); // SVF stability
		const float q1 = 1.f / (0.5f + std::clamp(m_resonance, 0.f, 1.f) * 7.5f);

		for (int f = 0; f < frames; ++f) {
			if (m_holdCount == 0) {
				for (int c = 0; c < 2; ++c) {
					const float in = send[f * 2 + c];
					m_held[c] = std::round(in * steps) / steps;
				}
			}
			if (++m_holdCount >= holdLen) {
				m_holdCount = 0;
			}
			for (int c = 0; c < 2; ++c) {
				// Chamberlin state-variable lowpass.
				m_low[c] += f1 * m_band[c];
				const float high = m_held[c] - m_low[c] - q1 * m_band[c];
				m_band[c] += f1 * high;
				wet[f * 2 + c] = m_low[c];
			}
		}
	}

	bool setParam(const std::string& id, float value) override {
		if (id == "crush" || id == "bitcrush") {
			m_crush = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "cutoff") {
			m_cutoff = std::clamp(value, 0.f, 1.f);
			return true;
		}
		if (id == "resonance" || id == "reso") {
			m_resonance = std::clamp(value, 0.f, 1.f);
			return true;
		}
		return false;
	}

	float getParam(const std::string& id) const override {
		if (id == "crush" || id == "bitcrush") {
			return m_crush;
		}
		if (id == "cutoff") {
			return m_cutoff;
		}
		if (id == "resonance" || id == "reso") {
			return m_resonance;
		}
		return 0.f;
	}

  private:
	float m_sampleRate = 44100.f;
	float m_crush = 0.5f;
	float m_cutoff = 1.f;
	float m_resonance = 0.f;
	int m_holdCount = 0;
	float m_held[2] = {0.f, 0.f};
	float m_low[2] = {0.f, 0.f};
	float m_band[2] = {0.f, 0.f};
};

/// Lazily register the built-ins so callers in other TUs never race static init.
bool ensureBuiltins() {
	static const bool once = []() {
		registerSendFx("pass",
					   []() -> std::unique_ptr<ISendFx> { return std::make_unique<PassSendFx>(); });
		registerSendFx("schroeder", []() -> std::unique_ptr<ISendFx> {
			return std::make_unique<SchroederSendFx>();
		});
		registerSendFx("bitcrush", []() -> std::unique_ptr<ISendFx> {
			return std::make_unique<BitcrushSendFx>();
		});
		return true;
	}();
	return once;
}

} // namespace

std::unique_ptr<ISendFx> createSendFx(const std::string& id) {
	ensureBuiltins();
	const auto it = creators().find(id);
	return it != creators().end() ? it->second() : nullptr;
}

void registerSendFx(const std::string& id, SendFxCreator creator) {
	creators()[id] = creator;
}

std::vector<std::string> sendFxIds() {
	ensureBuiltins();
	std::vector<std::string> ids;
	ids.reserve(creators().size());
	for (const auto& [id, fn] : creators()) {
		ids.push_back(id);
	}
	return ids;
}

} // namespace audio
} // namespace rigkit
