#pragma once

#include <memory>

#include <entt/entt.hpp>

#include "core/U_core.h"

namespace rigkit {
class rigAudio;
}

class PluckSynth;

class AudioApp : public rigkit::IApp {
  public:
	AudioApp() {
		window().width = 800;
		window().height = 600;
		window().title = "rigAudio - audio";
	}

	void setup() override;
	void update(float) override;
	void draw() override {}

  private:
	std::shared_ptr<rigkit::rigAudio> m_audio;
	std::shared_ptr<PluckSynth> m_bass;
	std::shared_ptr<PluckSynth> m_lead;
	entt::entity m_bars[5] = {entt::null, entt::null, entt::null, entt::null, entt::null};
};
