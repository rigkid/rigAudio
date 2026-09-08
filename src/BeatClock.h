#pragma once

namespace rigkit {
namespace audio {

/**
 * @brief Musical beat clock polled from Update - no threads, no callbacks.
 * @details `rigAudio::update` advances it every frame: standalone from its own
 * bpm, or slaved to a `CMusicTransport` entity when the scene has one (the POD
 * stays the authority; external sync like Ableton Link keeps working through
 * it). Authors poll `beatThisFrame` / `barThisFrame` in Update - no listener
 * threads to manage.
 */
class BeatClock {
  public:
	static constexpr float kMinBpm = 1.f;
	static constexpr float kMaxBpm = 300.f;

	void start();
	void stop();
	/** @brief Rewind to beat 0 (keeps playing state). */
	void reset();

	void setBpm(float bpm);
	float bpm() const { return m_bpm; }

	void setBeatsPerBar(int beats);
	int beatsPerBar() const { return m_beatsPerBar; }

	bool playing() const { return m_playing; }

	/** @brief True when at least one beat boundary was crossed last Update. */
	bool beatThisFrame() const { return m_beatsThisFrame > 0; }
	/** @brief Beat boundaries crossed last Update (>1 only under huge frame drops). */
	int beatsThisFrame() const { return m_beatsThisFrame; }
	/** @brief True when the crossed beat started a new bar. */
	bool barThisFrame() const { return m_barThisFrame; }

	/** @brief Whole beats since start. */
	int beatIndex() const { return static_cast<int>(m_positionBeats); }
	/** @brief Beat within the bar, 0-based. */
	int beatInBar() const { return beatIndex() % m_beatsPerBar; }
	/** @brief Position in beats, fractional. */
	double positionBeats() const { return m_positionBeats; }
	/** @brief Phase inside the current beat, 0..1. */
	float phase01() const;

	/** @brief Advance from wall time. Called by rigAudio when no transport drives it. */
	void advance(float deltaSeconds);
	/** @brief Follow an external playhead (transport POD / Link). */
	void syncTo(double positionBeats, float bpm, bool playing);

  private:
	void detectEdges(double previousBeats);

	float m_bpm = 120.f;
	int m_beatsPerBar = 4;
	bool m_playing = false;
	double m_positionBeats = 0.0;
	int m_beatsThisFrame = 0;
	bool m_barThisFrame = false;
};

} // namespace audio
} // namespace rigkit
