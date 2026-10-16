#include "analysis/AudioFeatures.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rigkit {
namespace audio {
namespace {

float binHz(int bin, int bins, float sampleRate) {
	return static_cast<float>(bin) * sampleRate * 0.5f / static_cast<float>(std::max(1, bins));
}

float logMapHz(float hz) {
	const float lo = std::log(80.f);
	const float hi = std::log(8000.f);
	return std::clamp((std::log(std::max(hz, 80.f)) - lo) / (hi - lo), 0.f, 1.f);
}

} // namespace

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

	// Parabolic refine around the peak.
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
	std::memset(m_prevMag, 0, sizeof(m_prevMag));
	m_havePrev = false;
	m_fluxPeak = 0.02f;
	std::memset(m_fluxHist, 0, sizeof(m_fluxHist));
	m_fluxCount = 0;
	m_fluxWrite = 0;
	m_onsetRefractory = 0.f;
	std::memset(m_onsetTimes, 0, sizeof(m_onsetTimes));
	m_onsetCount = 0;
	m_onsetWrite = 0;
	m_time = 0.f;
	m_bpm = 0.f;
	m_beatConf = 0.f;
	m_beat = 0.0;
	m_lastMidi = 69.f;
}

AudioFeatureFrame AudioAnalyzer::process(const float* wave, const float* mag, float sampleRate,
										 float dt, float bass, float treble) {
	AudioFeatureFrame out;
	dt = std::max(dt, 0.f);
	m_time += dt;
	m_onsetRefractory = std::max(0.f, m_onsetRefractory - dt);

	double eLin = 0.0;
	double eLog = 0.0;
	double cNum = 0.0;
	double geo = 0.0;
	int used = 0;
	for (int i = 1; i < kFftBins; ++i) {
		const float m = mag ? mag[i] : 0.f;
		if (m <= 1e-8f) {
			continue;
		}
		const float hz = binHz(i, kFftBins, sampleRate);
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
		for (int i = 1; i < kFftBins; ++i) {
			const float m = mag ? mag[i] : 0.f;
			const float hz = binHz(i, kFftBins, sampleRate);
			const double d = static_cast<double>(hz - centroidHz);
			spread += static_cast<double>(m) * d * d;
		}
		const float sd = std::sqrt(static_cast<float>(spread / eLin));
		out.spread = std::clamp(sd / 4000.f, 0.f, 1.f);
	}

	const double target = eLin * 0.85;
	double acc = 0.0;
	int rollBin = kFftBins - 1;
	if (eLin > 1e-8) {
		for (int i = 1; i < kFftBins; ++i) {
			acc += mag ? mag[i] : 0.f;
			if (acc >= target) {
				rollBin = i;
				break;
			}
		}
	}
	out.rolloff = logMapHz(binHz(rollBin, kFftBins, sampleRate));

	if (used > 4 && eLin > 1e-8) {
		const float arith = static_cast<float>(eLin / static_cast<double>(used));
		const float g = static_cast<float>(std::exp(geo / static_cast<double>(used)));
		out.flatness = std::clamp(g / std::max(arith, 1e-8f), 0.f, 1.f);
	}

	float flux = 0.f;
	if (m_havePrev && mag) {
		for (int i = 1; i < kFftBins; ++i) {
			const float d = mag[i] - m_prevMag[i];
			if (d > 0.f) {
				flux += d;
			}
		}
	}
	if (mag) {
		std::memcpy(m_prevMag, mag, sizeof(m_prevMag));
		m_havePrev = true;
	}
	m_fluxPeak = std::max(m_fluxPeak * std::exp(-dt / 2.f), 0.01f);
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

	const bool onset = out.flux > median * 1.6f + 0.08f && m_onsetRefractory <= 0.f &&
					   out.flux > 0.12f;
	if (onset) {
		out.onset = 1.f;
		m_onsetRefractory = 0.08f;
		m_onsetTimes[m_onsetWrite] = m_time;
		m_onsetWrite = (m_onsetWrite + 1) % kOnsetHist;
		m_onsetCount = std::min(m_onsetCount + 1, kOnsetHist);
	}

	out.warmth = bass / std::max(bass + treble, 0.04f);
	out.warmth = std::clamp(out.warmth, 0.f, 1.f);

	float hz = 0.f, midi = 0.f, conf = 0.f;
	detectPitch(wave, kWave, sampleRate, hz, midi, conf);
	if (conf > 0.25f) {
		m_lastMidi += (midi - m_lastMidi) * (1.f - std::exp(-dt / 0.04f));
		out.pitchHz = hz;
		out.midi = m_lastMidi;
		out.pitchConf = conf;
	} else {
		out.pitchHz = hz;
		out.midi = m_lastMidi;
		out.pitchConf = conf;
	}
	float chromaBins[12];
	out.chroma = dominantChroma(mag, kFftBins, sampleRate, chromaBins);

	// IOI histogram → BPM in 70..180, then advance a predicted beat clock.
	if (m_onsetCount >= 4) {
		int votes[12]{}; // 10 BPM buckets from 70
		int total = 0;
		for (int i = 0; i < m_onsetCount; ++i) {
			for (int j = i + 1; j < m_onsetCount; ++j) {
				const float a = m_onsetTimes[(m_onsetWrite - 1 - i + kOnsetHist) % kOnsetHist];
				const float b = m_onsetTimes[(m_onsetWrite - 1 - j + kOnsetHist) % kOnsetHist];
				const float ioi = std::fabs(a - b);
				if (ioi < 60.f / 180.f || ioi > 60.f / 70.f) {
					continue;
				}
				const float bpm = 60.f / ioi;
				const int bucket = std::clamp(static_cast<int>((bpm - 70.f) / 10.f), 0, 11);
				++votes[bucket];
				++total;
			}
		}
		int best = 0;
		for (int i = 1; i < 12; ++i) {
			if (votes[i] > votes[best]) {
				best = i;
			}
		}
		if (total >= 3 && votes[best] >= 2) {
			const float guess = 75.f + static_cast<float>(best) * 10.f;
			m_bpm = m_bpm > 1.f ? m_bpm + (guess - m_bpm) * 0.25f : guess;
			m_beatConf = std::clamp(static_cast<float>(votes[best]) / static_cast<float>(total),
									0.f, 1.f);
		} else {
			m_beatConf *= std::exp(-dt / 2.f);
		}
	} else {
		m_beatConf *= std::exp(-dt / 2.f);
	}

	out.bpm = m_bpm;
	out.beatConf = m_beatConf;
	out.tempoLocked = m_beatConf > 0.35f && m_bpm >= 70.f && m_bpm <= 180.f;
	if (out.tempoLocked) {
		if (onset) {
			const double pred = m_beat - std::floor(m_beat);
			if (pred < 0.25 || pred > 0.75) {
				m_beat = std::floor(m_beat + 0.5);
			}
		}
		m_beat += static_cast<double>(dt) * static_cast<double>(m_bpm) / 60.0;
	}
	out.beat = m_beat;
	return out;
}

} // namespace audio
} // namespace rigkit
