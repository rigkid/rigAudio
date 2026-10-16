#include "analysis/AudioFeatures.h"
#include "fx/ISendFx.h"

#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

namespace {

bool near(float a, float b, float eps) {
	return std::fabs(a - b) <= eps;
}

} // namespace

int main() {
	constexpr int n = 1024;
	constexpr float sr = 48000.f;
	std::vector<float> sine(n);
	const float hz = 440.f;
	for (int i = 0; i < n; ++i) {
		sine[static_cast<size_t>(i)] =
			std::sin(2.f * 3.14159265f * hz * static_cast<float>(i) / sr);
	}

	float gotHz = 0.f;
	float midi = 0.f;
	float conf = 0.f;
	rigkit::audio::detectPitch(sine.data(), n, sr, gotHz, midi, conf);
	if (!near(gotHz, 440.f, 8.f) || !near(midi, 69.f, 0.4f) || conf < 0.4f) {
		std::printf("audio_features_smoke FAIL pitch hz=%.2f midi=%.2f conf=%.2f\n", gotHz, midi,
					conf);
		return 1;
	}

	float mag[rigkit::audio::AudioAnalyzer::kFftBins]{};
	// A4 lives near bin 440 / (sr/2/512) = 440 / 46.875 ≈ 9.4
	const int aBin = 9;
	mag[aBin] = 1.f;
	float chroma[12]{};
	const float pc =
		rigkit::audio::dominantChroma(mag, rigkit::audio::AudioAnalyzer::kFftBins, sr, chroma);
	if (pc < 0.6f || pc > 0.9f) {
		std::printf("audio_features_smoke FAIL chroma=%.3f (want ~A = 0.75)\n", pc);
		return 1;
	}

	rigkit::audio::AudioAnalyzer an;
	auto feat = an.push(sine.data(), n, sr, 0.2f, 0.1f);
	if (feat.centroid <= 0.f || feat.warmth < 0.5f) {
		std::printf("audio_features_smoke FAIL frame centroid=%.3f warmth=%.3f\n", feat.centroid,
					feat.warmth);
		return 1;
	}

	std::vector<float> noise(rigkit::audio::AudioAnalyzer::kHop);
	for (int i = 0; i < rigkit::audio::AudioAnalyzer::kHop; ++i) {
		noise[static_cast<size_t>(i)] = ((i * 17) % 100) / 50.f - 1.f;
	}
	const auto jumped = an.push(noise.data(), rigkit::audio::AudioAnalyzer::kHop, sr, 0.2f, 0.8f);
	if (jumped.flux <= 0.f) {
		std::printf("audio_features_smoke FAIL flux after jump\n");
		return 1;
	}

	// 120 BPM thuds. After the 6 s kernel fills, each half-second advances one beat.
	{
		rigkit::audio::AudioAnalyzer beats;
		constexpr int period = 24000;
		constexpr float bsr = 48000.f;
		std::vector<float> hop(static_cast<size_t>(period));
		double prevBeat = 0.0;
		int stepped = 0;
		rigkit::audio::AudioFeatureFrame last{};
		for (int step = 0; step < 16; ++step) {
			for (int i = 0; i < period; ++i) {
				float s = 0.f;
				if (i < 64) {
					const float env = 1.f - static_cast<float>(i) / 64.f;
					s = env * std::sin(2.f * 3.14159265f * 80.f * static_cast<float>(i) / bsr);
				}
				hop[static_cast<size_t>(i)] = s;
			}
			last = beats.push(hop.data(), period, bsr, 0.8f, 0.1f);
			if (step >= 8) {
				const double db = last.beat - prevBeat;
				if (db > 0.7 && db < 1.3) {
					++stepped;
				}
			}
			prevBeat = last.beat;
		}
		if (!last.tempoLocked || last.bpm < 110.f || last.bpm > 130.f || stepped < 4) {
			std::printf("audio_features_smoke FAIL pulse bpm=%.1f conf=%.2f beat=%.2f steps=%d "
						"locked=%d\n",
						last.bpm, last.beatConf, last.beat, stepped, last.tempoLocked ? 1 : 0);
			return 1;
		}
	}

	auto ellipse = rigkit::audio::createSendFx("ellipse");
	if (!ellipse || !rigkit::audio::createSendFx("lowshelf") ||
		!rigkit::audio::createSendFx("highshelf") || !rigkit::audio::createSendFx("bell") ||
		!rigkit::audio::createSendFx("width")) {
		std::printf("audio_features_smoke FAIL missing vinyl inserts\n");
		return 1;
	}
	constexpr int block = 512;
	constexpr int total = 4096;
	ellipse->setup(sr, block);
	ellipse->setParam("cutoff", 0.545f);
	auto runDiff = [&](float toneHz) {
		ellipse->reset();
		std::vector<float> in(static_cast<size_t>(total) * 2);
		std::vector<float> out(static_cast<size_t>(block) * 2);
		for (int i = 0; i < total; ++i) {
			const float s = std::sin(2.f * 3.14159265f * toneHz * static_cast<float>(i) / sr);
			in[static_cast<size_t>(i) * 2] = s;
			in[static_cast<size_t>(i) * 2 + 1] = -s;
		}
		float sideSq = 0.f;
		int n = 0;
		for (int done = 0; done < total; done += block) {
			ellipse->process(in.data() + static_cast<size_t>(done) * 2, out.data(), block);
			if (done < total / 2) {
				continue;
			}
			for (int f = 0; f < block; ++f) {
				const float side =
					(out[static_cast<size_t>(f) * 2] - out[static_cast<size_t>(f) * 2 + 1]) * 0.5f;
				sideSq += side * side;
				++n;
			}
		}
		return n > 0 ? std::sqrt(sideSq / static_cast<float>(n)) : 1.f;
	};
	const float lowSide = runDiff(40.f);
	const float highSide = runDiff(2000.f);
	if (lowSide > 0.05f || highSide < 0.6f) {
		std::printf("audio_features_smoke FAIL ellipse low=%.3f high=%.3f\n", lowSide, highSide);
		return 1;
	}

	auto limiter = rigkit::audio::createSendFx("limiter");
	auto ceiling = rigkit::audio::createSendFx("ceiling");
	auto deesser = rigkit::audio::createSendFx("deesser");
	if (!limiter || !ceiling || !deesser) {
		std::printf("audio_features_smoke FAIL missing cut inserts\n");
		return 1;
	}

	limiter->setup(sr, block);
	limiter->setParam("threshold", 0.25f); // -6 dBFS
	limiter->setParam("release", 0.3f);
	{
		std::vector<float> in(static_cast<size_t>(total) * 2, 1.f);
		std::vector<float> out(static_cast<size_t>(block) * 2);
		float peak = 0.f;
		float jump = 0.f;
		float prev = 0.f;
		bool havePrev = false;
		for (int done = 0; done < total; done += block) {
			limiter->process(in.data() + static_cast<size_t>(done) * 2, out.data(), block);
			if (done < total / 2) {
				continue;
			}
			for (int f = 0; f < block; ++f) {
				const float s = out[static_cast<size_t>(f) * 2];
				peak = std::max(peak, std::fabs(s));
				if (havePrev) {
					jump = std::max(jump, std::fabs(s - prev));
				}
				prev = s;
				havePrev = true;
			}
		}
		if (peak > 0.62f || peak < 0.40f || jump > 0.08f) {
			std::printf("audio_features_smoke FAIL limiter peak=%.3f jump=%.3f\n", peak, jump);
			return 1;
		}
	}

	ceiling->setup(sr, block);
	ceiling->setParam("ceiling", 0.5f); // -6 dBFS
	auto runCeil = [&](float amp) {
		ceiling->reset();
		std::vector<float> in(static_cast<size_t>(block) * 2);
		std::vector<float> out(static_cast<size_t>(block) * 2);
		for (int i = 0; i < block; ++i) {
			const float s = amp * std::sin(2.f * 3.14159265f * 440.f * static_cast<float>(i) / sr);
			in[static_cast<size_t>(i) * 2] = s;
			in[static_cast<size_t>(i) * 2 + 1] = s;
		}
		ceiling->process(in.data(), out.data(), block);
		float peak = 0.f;
		float err = 0.f;
		for (int f = 0; f < block; ++f) {
			peak = std::max(peak, std::fabs(out[static_cast<size_t>(f) * 2]));
			err = std::max(
				err, std::fabs(out[static_cast<size_t>(f) * 2] - in[static_cast<size_t>(f) * 2]));
		}
		return std::pair<float, float>{peak, err};
	};
	const float quietAmp = std::pow(10.f, -12.f / 20.f);
	const auto quiet = runCeil(quietAmp);
	const auto loud = runCeil(1.f);
	const float ceilLin = std::pow(10.f, -6.f / 20.f);
	if (quiet.second > 1e-5f || loud.first > ceilLin + 1e-4f || loud.first < ceilLin - 0.02f) {
		std::printf("audio_features_smoke FAIL ceiling quietErr=%.5f loudPeak=%.3f\n", quiet.second,
					loud.first);
		return 1;
	}

	deesser->setup(sr, block);
	deesser->setParam("freq", 0.f); // ~2 kHz so 6 kHz sits well above the split
	deesser->setParam("threshold", 0.4f);
	deesser->setParam("amount", 1.f);
	auto runBand = [&](float toneHz) {
		deesser->reset();
		std::vector<float> in(static_cast<size_t>(total) * 2);
		std::vector<float> out(static_cast<size_t>(block) * 2);
		for (int i = 0; i < total; ++i) {
			const float s = std::sin(2.f * 3.14159265f * toneHz * static_cast<float>(i) / sr);
			in[static_cast<size_t>(i) * 2] = s;
			in[static_cast<size_t>(i) * 2 + 1] = s;
		}
		float sq = 0.f;
		int n = 0;
		for (int done = 0; done < total; done += block) {
			deesser->process(in.data() + static_cast<size_t>(done) * 2, out.data(), block);
			if (done < total / 2) {
				continue;
			}
			for (int f = 0; f < block; ++f) {
				const float s = out[static_cast<size_t>(f) * 2];
				sq += s * s;
				++n;
			}
		}
		return n > 0 ? std::sqrt(sq / static_cast<float>(n)) : 1.f;
	};
	const float lowRms = runBand(200.f);
	const float sibRms = runBand(6000.f);
	if (lowRms < 0.55f || sibRms > lowRms * 0.75f) {
		std::printf("audio_features_smoke FAIL deesser low=%.3f sib=%.3f\n", lowRms, sibRms);
		return 1;
	}

	auto ring = rigkit::audio::createSendFx("ringmod");
	if (!ring) {
		std::printf("audio_features_smoke FAIL missing ringmod\n");
		return 1;
	}
	ring->setup(sr, block);
	ring->setParam("freq", 0.575f); // ~200 Hz
	{
		std::vector<float> in(static_cast<size_t>(block) * 2, 1.f);
		std::vector<float> out(static_cast<size_t>(block) * 2);
		float peak = 0.f;
		for (int i = 0; i < 8; ++i) {
			ring->process(in.data(), out.data(), block);
			for (int f = 0; f < block; ++f) {
				peak = std::max(peak, std::fabs(out[static_cast<size_t>(f) * 2]));
			}
		}
		if (peak < 0.9f) {
			std::printf("audio_features_smoke FAIL ringmod peak=%.3f\n", peak);
			return 1;
		}
	}

	std::printf("audio_features_smoke ok hz=%.1f midi=%.2f chroma=%.2f ellipse=%.3f/%.3f "
				"deess=%.3f/%.3f\n",
				gotHz, midi, pc, lowSide, highSide, lowRms, sibRms);
	return 0;
}
