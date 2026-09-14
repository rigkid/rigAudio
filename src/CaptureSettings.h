#pragma once

#include <vector>

#include "ecs/PropertyReflection.h"

namespace rigkit {

/**
 * @brief User capture preferences (`rigAudio.capture`, Preferences > Audio > Capture).
 * @details Plain POD registered on `MSettings`. rigAudio fills `inputNames`
 *          from device enumeration before registering and restarts capture when
 *          a value changes. `inputDevice` indexes `inputNames` (0 = system
 *          default) and applies to the Microphone source - loopback always
 *          follows the system output.
 */
struct CaptureSettings {
	int source = 0;		 ///< 0 = Microphone, 1 = System Loopback (WASAPI).
	int inputDevice = 0; ///< Index into inputNames; 0 = system default.
	/// CV capture device (DC-coupled interface, e.g. Expert Sleepers ES-8/9).
	/// 0 = Off; otherwise indexes cvNames. Feeds `mod.cv` nodes. Remember to
	/// disable the interface's DC-blocking filters on CV inputs (ES-9 config tool).
	int cvDevice = 0;
	/// How `startRecord` stores samples: 0 = 16-bit PCM, 1 = 24-bit PCM,
	/// 2 = 32-bit float (lossless capture, twice the disk of 16-bit).
	/// Applies to the next recording; an active take keeps its format.
	int recordFormat = 0;
	/// Analysis input gain (multiplier on the captured signal before the
	/// auto-gain normalizer). Quiet mics sit below the normalizer's noise
	/// floor and read near-zero - crank this instead of the OS mic level.
	/// Does not affect `startRecord` WAVs (those stay raw).
	float gain = 1.f;

	/// Combo labels for inputDevice - storage owned by rigAudio.
	const char* const* inputNames = nullptr;
	int inputCount = 0;
	/// Combo labels for cvDevice ("Off" + capture devices) - owned by rigAudio.
	const char* const* cvNames = nullptr;
	int cvCount = 0;

	std::vector<sProp> GetProperties() {
		static const char* kSources[] = {"Microphone", "System Loopback"};
		static const char* kFormats[] = {"16-bit PCM", "24-bit PCM", "32-bit Float"};
		return {
			{0, "Source", EPT_ENUM, &source, kSources, 2},
			{1, "Input Device", EPT_ENUM, &inputDevice, inputNames, inputCount},
			{2, "CV Device", EPT_ENUM, &cvDevice, cvNames, cvCount},
			{3, "Record Format", EPT_ENUM, &recordFormat, kFormats, 3},
			{4, "Input Gain", EPT_FLOAT, &gain},
		};
	}
};

} // namespace rigkit
