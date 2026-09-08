#pragma once

#include <memory>
#include <string>

#include "core/pack/IPack.h"

namespace rigkit {

/**
 * @brief Audio input capture + analysis for node-graph modulation.
 * @details Opens the default capture device (microphone) or, on Windows, a WASAPI
 * loopback of whatever the machine is playing. The audio thread runs cheap one-pole
 * band splits (~200 Hz / ~2 kHz) and accumulates band energies; every UI frame
 * `update` turns those into normalized 0..1 levels (slow auto-gain so quiet and loud
 * material both land in range) and publishes them to the node `AudioBus`, where
 * `mod.audio` nodes read them. No audio is ever recorded or written to disk.
 */
class rigAudio : public IPack {
  public:
	enum class Source { Microphone = 0, Loopback = 1 };

	/// Capture state + accumulators shared with the audio-thread callback.
	struct Capture;

	rigAudio();
	~rigAudio() override;

	bool init() override;
	void setup() override;
	void update(float deltaTime) override;
	void cleanup() override;

	/** @brief Switch capture source; restarts the device. Returns false if it failed. */
	bool setSource(Source src);
	Source source() const { return m_source; }

	bool capturing() const { return m_running; }
	const std::string& deviceName() const { return m_deviceName; }

	/// Last published normalized values (for UI meters).
	float level() const { return m_pubLevel; }
	float bass() const { return m_pubBass; }
	float mid() const { return m_pubMid; }
	float treble() const { return m_pubTreble; }
	float peak() const { return m_pubPeak; }

  private:
	bool startDevice();
	bool tryStartDevice(Source src);
	void stopDevice();

	std::unique_ptr<Capture> m_cap;
	Source m_source = Source::Microphone;
	bool m_running = false;
	std::string m_deviceName;

	/// Slow auto-gain reference: tracks the loudest recent RMS, decays slowly,
	/// floored so room noise does not get amplified into a full-scale signal.
	float m_refLevel = 0.05f;
	float m_pubLevel = 0.f;
	float m_pubBass = 0.f;
	float m_pubMid = 0.f;
	float m_pubTreble = 0.f;
	float m_pubPeak = 0.f;
};

} // namespace rigkit
