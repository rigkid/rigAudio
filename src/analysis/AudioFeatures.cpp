#include "analysis/AudioFeatures.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {
namespace {

constexpr float kPi = 3.14159265f;

float binHz(int bin, int bins, float sampleRate) {
	return static_cast<float>(bin) * sampleRate * 0.5f / static_cast<float>(std::max(1, bins));
}

float logMapHz(float hz) {
	const float lo = std::log(80.f);
	const float hi = std::log(8000.f);
	return std::clamp((std::log(std::max(hz, 80.f)) - lo) / (hi - lo), 0.f, 1.f);
}

} // namespace

void magnitudeSpectrum(const float* frame, float* mag) {
	constexpr int n = AudioAnalyzer::kFrame;
	constexpr int bins = AudioAnalyzer::kBins;
	float re[n];
	float im[n];
	if (!frame || !mag) {
		return;
	}
	for (int i = 0; i < n; ++i) {
		const float w =
			0.5f * (1.f - std::cos(2.f * kPi * static_cast<float>(i) / static_cast<float>(n - 1)));
		re[i] = frame[i] * w;
		im[i] = 0.f;
	}
	for (int i = 1, j = 0; i < n; ++i) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) {
			j ^= bit;
		}
		j ^= bit;
		if (i < j) {
			std::swap(re[i], re[j]);
			std::swap(im[i], im[j]);
		}
	}
	for (int len = 2; len <= n; len <<= 1) {
		const float ang = -2.f * kPi / static_cast<float>(len);
		const float wlenRe = std::cos(ang);
		const float wlenIm = std::sin(ang);
		for (int i = 0; i < n; i += len) {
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
	const float inv = 2.f / static_cast<float>(n);
	for (int i = 0; i < bins; ++i) {
		mag[i] = std::sqrt(re[i] * re[i] + im[i] * im[i]) * inv;
	}
}

void detectPitch(const float* wave, int n, float sampleRate, float& hz, float& midi,
				 float& confidence) {
	hz = 0.f;
	midi = 0.f;
	confidence = 0.f;
	if (!wave || n < 64 || sampleRate < 1000.f) {
		return;
	}
	const int minLag = std::max(2, static_cast<int>(sampleRate / 1000.f));
	const int maxLag = std::min(n / 2, static_cast<int>(sampleRate / 80.f));
	if (maxLag <= minLag + 2) {
		return;
	}

	double energy = 0.0;
	for (int i = 0; i < n; ++i) {
		energy += static_cast<double>(wave[i]) * static_cast<double>(wave[i]);
	}
	if (energy < 1e-8) {
		return;
	}

	float bestR = 0.f;
	int bestLag = minLag;
	for (int lag = minLag; lag <= maxLag; ++lag) {
		double acc = 0.0;
		const int count = n - lag;
		for (int i = 0; i < count; ++i) {
			acc += static_cast<double>(wave[i]) * static_cast<double>(wave[i + lag]);
		}
		const float r = static_cast<float>(acc / energy);
		if (r > bestR) {
			bestR = r;
			bestLag = lag;
		}
	}

	float lagF = static_cast<float>(bestLag);
	if (bestLag > minLag && bestLag < maxLag) {
		auto acf = [&](int lag) {
			double acc = 0.0;
			const int count = n - lag;
			for (int i = 0; i < count; ++i) {
				acc += static_cast<double>(wave[i]) * static_cast<double>(wave[i + lag]);
			}
			return static_cast<float>(acc / energy);
		};
		const float ym = acf(bestLag - 1);
		const float y0 = bestR;
		const float yp = acf(bestLag + 1);
		const float denom = 2.f * (2.f * y0 - yp - ym);
		if (std::fabs(denom) > 1e-6f) {
			lagF += (ym - yp) / denom;
		}
	}

	hz = sampleRate / std::max(lagF, 1.f);
	hz = std::clamp(hz, 80.f, 1000.f);
	midi = 69.f + 12.f * std::log2(hz / 440.f);
	confidence = std::clamp((bestR - 0.15f) / 0.7f, 0.f, 1.f);
}

float dominantChroma(const float* mag, int bins, float sampleRate, float chroma[12]) {
	for (int i = 0; i < 12; ++i) {
		chroma[i] = 0.f;
	}
	if (!mag || bins < 8 || sampleRate <= 0.f) {
		return 0.f;
	}
	float sum = 0.f;
	for (int i = 1; i < bins; ++i) {
		const float hz = binHz(i, bins, sampleRate);
		if (hz < 60.f || hz > 5000.f) {
			continue;
		}
		const float midi = 69.f + 12.f * std::log2(std::max(hz, 1.f) / 440.f);
		const float pc = midi - 12.f * std::floor(midi / 12.f);
		const int a = static_cast<int>(std::floor(pc)) % 12;
		const int b = (a + 1) % 12;
		const float t = pc - std::floor(pc);
		const float w = mag[i];
		chroma[a] += w * (1.f - t);
		chroma[b] += w * t;
		sum += w;
	}
	if (sum <= 1e-8f) {
		return 0.f;
	}
	int best = 0;
	for (int i = 1; i < 12; ++i) {
		if (chroma[i] > chroma[best]) {
			best = i;
		}
	}
	return static_cast<float>(best) / 12.f;
}

void AudioAnalyzer::reset() {
	std::memset(m_hist, 0, sizeof(m_hist));
	m_histFill = 0;
	m_histPos = 0;
	m_untilHop = kFrame;
	std::memset(m_prevMag, 0, sizeof(m_prevMag));
	m_havePrev = false;
	m_fluxPeak = 0.02f;
	std::memset(m_fluxHist, 0, sizeof(m_fluxHist));
	m_fluxCount = 0;
	m_fluxWrite = 0;
	m_onsetRefractory = 0.f;
	m_lastMidi = 69.f;
	m_srHz = 0;
	m_N = 0;
	m_K = 0;
	std::memset(m_hann, 0, sizeof(m_hann));
	m_winSum = 1.f;
	std::memset(m_act, 0, sizeof(m_act));
	std::memset(m_plp, 0, sizeof(m_plp));
	m_timeNow = 0.0;
	m_hops = 0;
	m_bpm = 0.f;
	m_beatConf = 0.f;
	m_beat = 0.0;
	m_prevPhase = 0.f;
	m_havePhase = false;
	m_last = {};
}

void AudioAnalyzer::configure(int sampleRate) {
	const int prevN = m_N;
	m_srHz = std::max(sampleRate, 8000);
	int K = static_cast<int>(
		std::lround(6.0 * static_cast<double>(m_srHz) / static_cast<double>(kHop)));
	K = std::clamp(K, 63, kMaxKernel);
	if ((K & 1) == 0) {
		--K;
	}
	m_K = K;
	m_N = K / 2;
	m_winSum = 0.f;
	for (int i = 0; i < m_K; ++i) {
		m_hann[i] =
			0.5f *
			(1.f - std::cos(2.f * kPi * static_cast<float>(i) / static_cast<float>(m_K - 1)));
		m_winSum += m_hann[i];
	}
	if (m_winSum < 1.f) {
		m_winSum = 1.f;
	}
	if (prevN != m_N) {
		std::memset(m_act, 0, sizeof(m_act));
		std::memset(m_plp, 0, sizeof(m_plp));
		m_havePhase = false;
		m_hops = 0;
		m_timeNow = 0.0;
	}
}

AudioFeatureFrame AudioAnalyzer::push(const float* mono, int count, float sampleRate, float bass,
									  float treble) {
	const int hz = static_cast<int>(std::lround(sampleRate));
	if (hz >= 8000 && hz != m_srHz) {
		configure(hz);
	}
	bool anyOnset = false;
	if (mono && count > 0 && m_srHz > 0) {
		int i = 0;
		while (i < count) {
			const int take = std::min(m_untilHop, count - i);
			for (int k = 0; k < take; ++k) {
				m_hist[m_histPos] = mono[i + k];
				m_histPos = (m_histPos + 1) % kFrame;
			}
			m_histFill = std::min(kFrame, m_histFill + take);
			i += take;
			m_untilHop -= take;
			if (m_untilHop == 0) {
				if (m_histFill >= kFrame) {
					float frame[kFrame];
					const int start = m_histPos;
					for (int k = 0; k < kFrame; ++k) {
						frame[k] = m_hist[(start + k) % kFrame];
					}
					bool hopOnset = false;
					analyzeHop(frame, bass, treble, hopOnset);
					anyOnset = anyOnset || hopOnset;
				}
				m_untilHop = kHop;
			}
		}
	}
	AudioFeatureFrame out = m_last;
	out.warmth = std::clamp(bass / std::max(bass + treble, 0.04f), 0.f, 1.f);
	out.onset = anyOnset ? 1.f : 0.f;
	m_last.warmth = out.warmth;
	m_last.onset = out.onset;
	return out;
}

namespace {

constexpr double kPiD = 3.14159265358979323846;

void renorm(double& c, double& s) {
	const double mag = std::sqrt(c * c + s * s);
	if (mag > 1e-8) {
		c /= mag;
		s /= mag;
	}
}

/// Project the activation window onto one tempo. The angle is a one-turn
/// oscillator: std::sin of the raw show clock gets slower every hour, and
/// this loop used to call it once per lag per BPM per hop.
void tempoBin(const float* act, const float* hann, int n, double hz, double timeNow, double hopSec,
			  double& re, double& im) {
	const double cyclesNow = hz * timeNow;
	const double phase = cyclesNow - std::floor(cyclesNow);
	const double dCycles = hz * hopSec;
	double c = std::cos(2.0 * kPiD * phase);
	double s = std::sin(2.0 * kPiD * phase);
	const double cs = std::cos(-2.0 * kPiD * dCycles);
	const double sn = std::sin(-2.0 * kPiD * dCycles);
	re = 0.0;
	im = 0.0;
	for (int k = 0; k <= n; ++k) {
		const float a = act[n - k] * hann[n - k];
		re += static_cast<double>(a) * c;
		im -= static_cast<double>(a) * s;
		const double nc = c * cs - s * sn;
		const double ns = s * cs + c * sn;
		c = nc;
		s = ns;
		if ((k & 31) == 31) {
			renorm(c, s);
		}
	}
}

void addCosKernel(float* plp, const float* hann, int count, int center, double hz, double timeNow,
				  double hopSec, double phi, float winSum) {
	const double cycles0 = hz * (timeNow - static_cast<double>(center) * hopSec) - phi;
	const double phase = cycles0 - std::floor(cycles0);
	double c = std::cos(2.0 * kPiD * phase);
	double s = std::sin(2.0 * kPiD * phase);
	const double dCycles = hz * hopSec;
	const double cs = std::cos(2.0 * kPiD * dCycles);
	const double sn = std::sin(2.0 * kPiD * dCycles);
	const float inv = winSum > 0.f ? 1.f / winSum : 1.f;
	for (int i = 0; i < count; ++i) {
		plp[i] += hann[i] * static_cast<float>(c) * inv;
		const double nc = c * cs - s * sn;
		const double ns = s * cs + c * sn;
		c = nc;
		s = ns;
		if ((i & 31) == 31) {
			renorm(c, s);
		}
	}
}

} // namespace

void AudioAnalyzer::analyzeHop(const float* frame, float bass, float treble, bool& onset) {
	const float sampleRate = static_cast<float>(m_srHz);
	const double hopSec = static_cast<double>(kHop) / static_cast<double>(m_srHz);
	m_timeNow += hopSec;
	++m_hops;
	m_onsetRefractory = std::max(0.f, m_onsetRefractory - static_cast<float>(hopSec));

	float mag[kBins];
	magnitudeSpectrum(frame, mag);

	AudioFeatureFrame out = m_last;
	double eLin = 0.0;
	double eLog = 0.0;
	double cNum = 0.0;
	double geo = 0.0;
	int used = 0;
	for (int i = 1; i < kBins; ++i) {
		const float m = mag[i];
		if (m <= 1e-8f) {
			continue;
		}
		const float hz = binHz(i, kBins, sampleRate);
		eLin += static_cast<double>(m);
		cNum += static_cast<double>(m) * static_cast<double>(hz);
		eLog += static_cast<double>(m) * static_cast<double>(logMapHz(hz));
		geo += std::log(static_cast<double>(m));
		++used;
	}
	const float centroidHz = (eLin > 1e-8) ? static_cast<float>(cNum / eLin) : 0.f;
	out.centroid = (eLin > 1e-8) ? static_cast<float>(eLog / eLin) : 0.f;
	out.hue = out.centroid;

	double spread = 0.0;
	if (eLin > 1e-8) {
		for (int i = 1; i < kBins; ++i) {
			const float hz = binHz(i, kBins, sampleRate);
			const double d = static_cast<double>(hz - centroidHz);
			spread += static_cast<double>(mag[i]) * d * d;
		}
		out.spread = std::clamp(std::sqrt(static_cast<float>(spread / eLin)) / 4000.f, 0.f, 1.f);
	} else {
		out.spread = 0.f;
	}

	const double target = eLin * 0.85;
	double acc = 0.0;
	int rollBin = kBins - 1;
	if (eLin > 1e-8) {
		for (int i = 1; i < kBins; ++i) {
			acc += mag[i];
			if (acc >= target) {
				rollBin = i;
				break;
			}
		}
	}
	out.rolloff = logMapHz(binHz(rollBin, kBins, sampleRate));

	if (used > 4 && eLin > 1e-8) {
		const float arith = static_cast<float>(eLin / static_cast<double>(used));
		const float g = static_cast<float>(std::exp(geo / static_cast<double>(used)));
		out.flatness = std::clamp(g / std::max(arith, 1e-8f), 0.f, 1.f);
	} else {
		out.flatness = 0.f;
	}

	float flux = 0.f;
	if (m_havePrev) {
		for (int i = 1; i < kBins; ++i) {
			const float d = mag[i] - m_prevMag[i];
			if (d > 0.f) {
				flux += d;
			}
		}
	}
	std::memcpy(m_prevMag, mag, sizeof(m_prevMag));
	m_havePrev = true;
	m_fluxPeak = std::max(m_fluxPeak * std::exp(-static_cast<float>(hopSec) / 2.f), 0.01f);
	m_fluxPeak = std::max(m_fluxPeak, flux);
	out.flux = std::clamp(flux / m_fluxPeak, 0.f, 1.f);

	m_fluxHist[m_fluxWrite] = out.flux;
	m_fluxWrite = (m_fluxWrite + 1) % kFluxHist;
	m_fluxCount = std::min(m_fluxCount + 1, kFluxHist);
	float median = out.flux;
	if (m_fluxCount >= 6) {
		float tmp[kFluxHist];
		std::memcpy(tmp, m_fluxHist, sizeof(float) * static_cast<size_t>(m_fluxCount));
		std::sort(tmp, tmp + m_fluxCount);
		median = tmp[m_fluxCount / 2];
	}
	onset = out.flux > median * 1.6f + 0.08f && m_onsetRefractory <= 0.f && out.flux > 0.12f;
	if (onset) {
		m_onsetRefractory = 0.08f;
	}

	out.warmth = std::clamp(bass / std::max(bass + treble, 0.04f), 0.f, 1.f);

	float pitchHz = 0.f, midi = 0.f, pitchConf = 0.f;
	detectPitch(frame, kFrame, sampleRate, pitchHz, midi, pitchConf);
	if (pitchConf > 0.25f) {
		m_lastMidi += (midi - m_lastMidi) * (1.f - std::exp(-static_cast<float>(hopSec) / 0.04f));
	}
	out.pitchHz = pitchHz;
	out.midi = m_lastMidi;
	out.pitchConf = pitchConf;
	float chromaBins[12];
	out.chroma = dominantChroma(mag, kBins, sampleRate, chromaBins);

	// Activation for the pulse: normalized flux, oldest at [0], now at [m_N].
	if (m_N > 0) {
		std::memmove(m_act, m_act + 1, sizeof(float) * static_cast<size_t>(m_N));
		m_act[m_N] = out.flux;
	}

	// Causal tempogram over 60..180 BPM. Among strong bins, prefer the tactus near 120.
	constexpr int kLo = 60;
	constexpr int kHi = 180;
	float tempoMag[kHi - kLo + 1]{};
	int bestBin = 120;
	float bestMag = 0.f;
	if (m_N > 8 && m_hops > 4) {
		for (int bpm = kLo; bpm <= kHi; ++bpm) {
			const double hz = static_cast<double>(bpm) / 60.0;
			double re = 0.0;
			double im = 0.0;
			tempoBin(m_act, m_hann, m_N, hz, m_timeNow, hopSec, re, im);
			const float magT = static_cast<float>(std::sqrt(re * re + im * im));
			tempoMag[bpm - kLo] = magT;
			if (magT > bestMag) {
				bestMag = magT;
				bestBin = bpm;
			}
		}
	}

	float tau = static_cast<float>(bestBin);
	float phi = 0.f;
	if (bestMag > 1e-4f) {
		float pickDist = std::fabs(tau - 120.f);
		for (int bpm = kLo; bpm <= kHi; ++bpm) {
			if (tempoMag[bpm - kLo] < bestMag * 0.8f) {
				continue;
			}
			const float dist = std::fabs(static_cast<float>(bpm) - 120.f);
			if (dist < pickDist) {
				pickDist = dist;
				tau = static_cast<float>(bpm);
			}
		}
		m_bpm = (m_bpm > 1.f) ? m_bpm + (tau - m_bpm) * 0.2f : tau;
		const double hz = static_cast<double>(m_bpm) / 60.0;
		double re = 0.0;
		double im = 0.0;
		tempoBin(m_act, m_hann, m_N, hz, m_timeNow, hopSec, re, im);
		phi = static_cast<float>(-std::atan2(im, re) / (2.0 * static_cast<double>(kPi)));
	}

	// Overlap-add the new kernel. Scrolling drops kernels that have left the window.
	if (m_K > 2 && bestMag > 1e-4f) {
		std::memmove(m_plp, m_plp + 1, sizeof(float) * static_cast<size_t>(m_K - 1));
		m_plp[m_K - 1] = 0.f;
		const double hz = static_cast<double>(m_bpm) / 60.0;
		addCosKernel(m_plp, m_hann, m_K, m_N, hz, m_timeNow, hopSec, static_cast<double>(phi),
					 m_winSum);
	} else if (m_K > 2) {
		std::memmove(m_plp, m_plp + 1, sizeof(float) * static_cast<size_t>(m_K - 1));
		m_plp[m_K - 1] = 0.f;
	}

	const int decision = std::clamp(m_N + 1, 1, std::max(1, m_K - 2));
	int prev = -1;
	int next = -1;
	for (int i = decision; i >= 1; --i) {
		if (m_plp[i] >= m_plp[i - 1] && m_plp[i] > m_plp[i + 1] && m_plp[i] > 0.02f) {
			prev = i;
			break;
		}
	}
	for (int i = decision + 1; i < m_K - 1; ++i) {
		if (m_plp[i] >= m_plp[i - 1] && m_plp[i] > m_plp[i + 1] && m_plp[i] > 0.02f) {
			next = i;
			break;
		}
	}

	float peak = 0.f;
	for (int i = 1; i < m_K - 1; ++i) {
		if (m_plp[i] >= m_plp[i - 1] && m_plp[i] > m_plp[i + 1]) {
			peak = std::max(peak, m_plp[i]);
		}
	}
	if (prev >= 0 && next > prev) {
		const float phase = static_cast<float>(decision - prev) / static_cast<float>(next - prev);
		if (m_havePhase) {
			float d = phase - m_prevPhase;
			if (d < -0.5f) {
				d += 1.f;
			} else if (d > 0.5f) {
				d -= 1.f;
			}
			m_beat += static_cast<double>(d);
		}
		m_prevPhase = phase;
		m_havePhase = true;
		const float ibpm = 60.f / (static_cast<float>(next - prev) * static_cast<float>(hopSec));
		if (ibpm >= 60.f && ibpm <= 180.f) {
			m_bpm = (m_bpm > 1.f) ? m_bpm * 0.7f + ibpm * 0.3f : ibpm;
		}
		m_beatConf += (std::clamp(peak, 0.f, 1.f) - m_beatConf) * 0.15f;
	} else if (m_bpm > 1.f && m_havePhase) {
		m_beat += (static_cast<double>(m_bpm) / 60.0) * hopSec;
		m_beatConf *= std::exp(-static_cast<float>(hopSec) / 1.5f);
	} else {
		m_beatConf *= std::exp(-static_cast<float>(hopSec) / 1.5f);
	}

	out.bpm = m_bpm;
	out.beatConf = std::clamp(m_beatConf, 0.f, 1.f);
	out.beat = m_beat;
	out.tempoLocked = m_hops > m_N && out.beatConf > 0.25f && m_bpm >= 60.f && m_bpm <= 180.f;
	m_last = out;
}

} // namespace audio
} // namespace rigkit
