#pragma once

#include <vector>

#include "ecs/PropertyReflection.h"

namespace rigkit {

/**
 * @brief User playback preferences (`rigAudio.playback`, Preferences > Audio > Playback).
 * @details Plain POD registered on `MSettings`. rigAudio pushes changes into
 *          the Mixer: `antialias` applies on the next block; a sample-rate or
 *          buffer-size change restarts the playback device when it is running.
 *          Rate and buffer are combo indices; `sampleRateHz` / `bufferFrames`
 *          map them to device hints (0 = let the device pick). `scopeDevice`
 *          0 keeps the XY trace on `outputDevice`; any other index opens that
 *          card on its own (**rigScope** leaf reads these fields). Bit depth
 *          is not a setting - the Mixer renders 32-bit float and miniaudio
 *          converts to whatever the device wants.
 */
struct PlaybackSettings {
	int outputDevice = 0; ///< Index into outputNames; 0 = system default playback.
	int scopeDevice = 0;  ///< Index into scopeNames; 0 = same card as outputDevice.
	/// Play published scope layers (chrome, text, plot) on Scope Device.
	/// Left is X, right is Y. Off until the user turns it on.
	bool scope = false;
	int sampleRate = 0; ///< Combo index: Device Native / 44100 / 48000 / 88200 / 96000.
	int bufferSize = 0; ///< Combo index: Auto, then 64..2048 frames (latency vs stability).
	/// Combo labels for outputDevice - storage owned by rigAudio (same list as capture's
	/// playback devices).
	const char* const* outputNames = nullptr;
	int outputCount = 0;
	/// Combo labels for scopeDevice. First entry is "Same as output", then the
	/// playback devices. Storage owned by rigAudio.
	const char* const* scopeNames = nullptr;
	int scopeCount = 0;
	/// Anti-alias sample-voice resampling (see `Mixer::setAntialias`). Off is
	/// the raw linear-interp read - brighter, aliased when pitching up.
	bool antialias = true;

	/// Requested device rate in Hz (0 = device native).
	int sampleRateHz() const {
		static constexpr int kHz[] = {0, 44100, 48000, 88200, 96000};
		return sampleRate >= 0 && sampleRate < 5 ? kHz[sampleRate] : 0;
	}

	/// Requested period size in frames (0 = backend default).
	int bufferFrames() const {
		static constexpr int kFrames[] = {0, 64, 128, 256, 512, 1024, 2048};
		return bufferSize >= 0 && bufferSize < 7 ? kFrames[bufferSize] : 0;
	}

	std::vector<sProp> GetProperties() {
		static const char* kRates[] = {"Device Native", "44100 Hz", "48000 Hz", "88200 Hz",
									   "96000 Hz"};
		static const char* kBuffers[] = {"Auto",	   "64 frames",	  "128 frames", "256 frames",
										 "512 frames", "1024 frames", "2048 frames"};
		return {
			{3, "Output Device", EPT_ENUM, &outputDevice, outputNames, outputCount},
			{4, "Scope Device", EPT_ENUM, &scopeDevice, scopeNames, scopeCount},
			{5, "XY Scope", EPT_BOOL, &scope},
			{0, "Sample Rate", EPT_ENUM, &sampleRate, kRates, 5},
			{1, "Buffer Size", EPT_ENUM, &bufferSize, kBuffers, 7},
			{2, "Antialias Resampling", EPT_BOOL, &antialias},
		};
	}
};

} // namespace rigkit
