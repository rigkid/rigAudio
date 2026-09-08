#include "app.h"

#include <algorithm>
#include <cmath>

#include "core/RigKitEngine.h"
#include "core/pack/MPack.h"
#include "packs/rigAudio/src/rigAudio.h"
#include "packs/rigComponent/src/CRectangle.h"
#include "packs/rigComponent/src/CTransform.h"
#include "packs/rigComponent/src/rig.h"
#include "packs/rigComponent/src/rigComponent.h"
#include "packs/rigSystems/src/rigSystems.h"

#include <spdlog/spdlog.h>

/**
 * @brief Tiny app-local synth - one decaying pluck with two harmonics.
 * @details Shows the `ISynth` seam: the Mixer calls everything under its own
 * lock, so there is no locking here, and `render` never allocates.
 */
class PluckSynth : public rigkit::audio::ISynth {
  public:
	explicit PluckSynth(float decaySeconds) : m_decaySeconds(decaySeconds) {}

	void setup(float sampleRate, int /*maxBlockFrames*/) override { m_sr = sampleRate; }

	void render(float* out, int frames) override {
		constexpr float tau = 6.2831853f;
		const float step = tau * m_freq / m_sr;
		for (int f = 0; f < frames; ++f) {
			const float s = m_amp * (std::sin(m_phase) + 0.35f * std::sin(2.f * m_phase) +
									 0.12f * std::sin(3.f * m_phase));
			out[f * 2] = s;
			out[f * 2 + 1] = s;
			m_phase += step;
			m_amp *= m_decay;
		}
		if (m_phase > tau * 1000.f) {
			m_phase = std::fmod(m_phase, tau);
		}
	}

	void noteOn(int note, float velocity) override {
		m_freq = 440.f * std::pow(2.f, (static_cast<float>(note) - 69.f) / 12.f);
		m_amp = velocity;
		m_decay = std::exp(-1.f / (std::max(8000.f, m_sr) * m_decaySeconds));
	}
	void noteOff(int /*note*/) override {} // plucks just decay
	void allNotesOff() override { m_amp = 0.f; }

  private:
	float m_decaySeconds;
	float m_sr = 48000.f;
	float m_freq = 220.f;
	float m_phase = 0.f;
	float m_amp = 0.f;
	float m_decay = 1.f;
};

namespace {

// Meter layout: five columns growing up from the baseline.
constexpr float kBaseY = 540.f;
constexpr float kMaxH = 460.f;
constexpr float kBarW = 96.f;
constexpr float kGap = 32.f;
constexpr float kX0 = 96.f;

float columnX(int i) {
	return kX0 + static_cast<float>(i) * (kBarW + kGap);
}

} // namespace

void AudioApp::setup() {
	m_engine->setClearColor(0.10f, 0.11f, 0.14f, 1.0f);

	auto* packs = m_engine->getPackManager();
	if (!packs) {
		return;
	}
	packs->registerPack<rigkit::rigComponent>();
	packs->registerPack<rigkit::rigSystems>();
	packs->registerPack<rigkit::rigAudio>();
	packs->initAll();
	packs->setupAll();
	m_audio = packs->getPack<rigkit::rigAudio>();

	auto* ecs = m_engine->getECSManager();
	if (!ecs) {
		return;
	}

	// One outline frame per band, plus the live bar update() resizes each frame.
	// Frames stay stroke-only: present order is not guaranteed, and a filled
	// frame drawn after its bar would cover it.
	const rigkit::ecs::CDrawStyle colors[5] = {
		rig::fill(0.90f, 0.90f, 0.90f), // level
		rig::fill(0.95f, 0.35f, 0.25f), // bass
		rig::fill(0.95f, 0.70f, 0.20f), // mid
		rig::fill(0.30f, 0.80f, 0.95f), // treble
		rig::fill(0.85f, 0.45f, 0.95f), // peak
	};
	const char* names[5] = {"level", "bass", "mid", "treble", "peak"};
	for (int i = 0; i < 5; ++i) {
		rig::makeRect(*ecs, columnX(i), kBaseY - kMaxH, kBarW, kMaxH,
					  rig::stroke(0.32f, 0.36f, 0.42f, 1.f, 2.f), std::string(names[i]) + "-frame");
		m_bars[i] = rig::makeRect(*ecs, columnX(i), kBaseY - 2.f, kBarW, 2.f, colors[i], names[i]);
	}

	// Playback: two plucks through the Mixer, a schroeder reverb send for
	// space, and the polled beat clock sequencing them in update().
	if (m_audio && m_audio->mixer().start()) {
		m_bass = std::make_shared<PluckSynth>(0.8f);
		m_lead = std::make_shared<PluckSynth>(0.35f);
		m_audio->mixer().addSynth(m_bass);
		m_audio->mixer().addSynth(m_lead);
		m_audio->mixer().addSendFx("schroeder", 0.35f, 0.5f);
		m_audio->beat().setBpm(116.f);
		m_audio->beat().start();
		spdlog::info("beat-clock plucks playing - bars follow level / bass / mid / treble / peak");
	} else {
		spdlog::warn("no playback device - play sound or speak to drive the meters");
	}
	if (m_audio && m_audio->capturing()) {
		spdlog::info("capturing from '{}'", m_audio->deviceName());
	}
}

void AudioApp::update(float) {
	auto* ecs = m_engine->getECSManager();
	if (!ecs || !m_audio) {
		return;
	}

	// Sequence: bass pluck on the bar, a small arp note on every beat.
	const auto& beat = m_audio->beat();
	if (beat.playing() && beat.beatThisFrame() && m_bass && m_lead) {
		if (beat.barThisFrame()) {
			m_bass->noteOn(36, 0.9f); // C2
		}
		constexpr int arp[4] = {60, 67, 72, 76}; // C4 G4 C5 E5
		m_lead->noteOn(arp[beat.beatInBar() % 4], 0.7f);
	}

	const float values[5] = {m_audio->level(), m_audio->bass(), m_audio->mid(), m_audio->treble(),
							 m_audio->peak()};
	for (int i = 0; i < 5; ++i) {
		if (m_bars[i] == entt::null) {
			continue;
		}
		const float h = std::max(2.f, values[i] * kMaxH);
		ecs->getComponent<rigkit::ecs::CRectangle>(m_bars[i]).height = h;
		ecs->getComponent<rigkit::ecs::CTransform>(m_bars[i]).position.y = kBaseY - h;
	}
}
