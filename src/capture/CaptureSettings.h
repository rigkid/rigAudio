#pragma once

#include <functional>
#include <vector>

#include "ecs/PropertyReflection.h"

namespace rigkit {

/**
 * @brief User capture preferences (`rigAudio.capture`, Preferences > Audio > Capture).
 * @details Plain POD registered on `MSettings`. rigAudio fills `inputNames`
 *          and `loopbackNames` from device enumeration before registering and
 *          restarts capture when a value changes. `inputDevice` indexes capture
 *          devices (Microphone); `loopbackDevice` indexes playback devices
 *          (System Loopback taps that output).
 */
struct CaptureSettings {
	int source = 0;			///< 0 = Microphone, 1 = System Loopback (WASAPI).
	int inputDevice = 0;	///< Index into inputNames; 0 = system default.
	int loopbackDevice = 0; ///< Index into loopbackNames; 0 = system default playback.
	/// CV capture device (DC-coupled interface, e.g. Expert Sleepers ES-8/9).
	/// 0 = Off; otherwise indexes cvNames. Feeds `mod.cv` nodes. Remember to
	/// disable the interface's DC-blocking filters on CV inputs (ES-9 config tool).
	int cvDevice = 0;
	/// How `startRecord` stores samples: 0 = 16-bit PCM, 1 = 24-bit PCM,
	/// 2 = 32-bit float (lossless capture, twice the disk of 16-bit).
	/// Applies to the next recording; an active take keeps its format.
	int recordFormat = 0;
	/// Multiplier on the captured signal. Lifts a quiet mic for the level
	/// meters and is written into `startRecord` takes (samples clamp at full
	/// scale). 1 = device level.
	float gain = 1.f;

	/// Combo labels for inputDevice - storage owned by rigAudio.
	const char* const* inputNames = nullptr;
	int inputCount = 0;
	/// Combo labels for loopbackDevice (playback devices) - owned by rigAudio.
	const char* const* loopbackNames = nullptr;
	int loopbackCount = 0;
	/// Combo labels for cvDevice ("Off" + capture devices) - owned by rigAudio.
	const char* const* cvNames = nullptr;
	int cvCount = 0;
	/// Preferences "Rescan devices" — owned by rigAudio.
	std::function<void()> onRescan;

	std::vector<sProp> GetProperties() {
		static const char* kSources[] = {"Input (USB / mic)", "PC playback"};
		static const char* kFormats[] = {"16-bit PCM", "24-bit PCM", "32-bit Float"};
		return {
			{6, "Rescan devices", EPT_BUTTON, &onRescan},
			{0, "Source", EPT_ENUM, &source, kSources, 2},
			{1, "Recording device", EPT_ENUM, &inputDevice, inputNames, inputCount},
			{5, "Playback to tap", EPT_ENUM, &loopbackDevice, loopbackNames, loopbackCount},
			{2, "CV Device", EPT_ENUM, &cvDevice, cvNames, cvCount},
			{3, "Record Format", EPT_ENUM, &recordFormat, kFormats, 3},
			{4, "Input Gain", EPT_FLOAT, &gain},
		};
	}
};

} // namespace rigkit
