# rigAudio

![preview](examples/audio/img/preview.png)

Audio in and out over [miniaudio](https://miniaud.io/). Three seams, all
optional per app: capture analysis, a playback mixer, and a polled beat clock.

## Capture + analysis

Opens the default microphone or, on Windows, a WASAPI loopback of whatever the
machine is playing. The audio thread runs cheap one-pole band splits (~200 Hz /
~2 kHz); every Update the pack publishes normalized 0..1 `level` / `bass` /
`mid` / `treble` / `peak` to the node `AudioBus`, where `mod.audio` nodes read
them to modulate anything. Slow auto-gain keeps quiet and loud material both in
range. No audio is ever recorded or written to disk.

If a source fails to open (mic privacy settings, no loopback backend), the pack
falls back to the other source, then warns and publishes zeros - apps keep
running.

- `Microphone` - a capture device. On Windows, desktop apps need
  Settings > Privacy > Microphone enabled.
- `Loopback` - system audio (WASAPI only; falls back to the microphone
  elsewhere).

Source and input device are user preferences (File > Preferences > **Audio**,
section `rigAudio.capture`): **Source** picks Microphone or System Loopback,
**Input Device** picks the system default or any capture device enumerated at
startup (microphone source only - loopback always follows the system output).
Changing either restarts capture immediately; the choice persists in
`rigkit_settings.json` like every other preference section.

## Playback - `mixer()`

Stereo mixer over the default playback device, idle until `start()`. Renders
registered `ISynth` sources (rigOpen303, rigDexed, or app-local synths) and
`AudioFile` sample voices (WAV / FLAC / MP3, decoded in memory), then runs
DAW-style parallel sends (`ISendFx`). Built-in send effects: `pass`,
`schroeder` (comb + allpass reverb), `bitcrush` (rate/depth crush into a
resonant lowpass); packs register more via `registerSendFx`. Audio-thread
callbacks never allocate; note and parameter calls stay Update-thread cheap.

## Beat - `beat()`

Polled musical clock - no threads, no listener callbacks. Authors poll
`beatThisFrame` / `barThisFrame` / `phase01` in Update. When the scene has a
`CMusicTransport` entity that POD stays the authority (external sync like
rigAbletonLink keeps working through it); without one the clock free-runs on
its own bpm.

## Use

```cpp
packs->registerPack<rigkit::rigAudio>();
// after initAll / setupAll:
auto audio = packs->getPack<rigkit::rigAudio>();

// Capture meters (also on the node AudioBus for mod.audio):
float level = audio->level(); // bass() / mid() / treble() / peak()

// Playback:
audio->mixer().start();
audio->mixer().addSynth(mySynth);              // ISynth fulfillment
audio->mixer().addSendFx("schroeder", 0.3f);   // parallel send
auto file = std::make_shared<rigkit::audio::AudioFile>();
file->load("data/hit.wav");
audio->mixer().play(file);

// Beat:
audio->beat().start();
if (audio->beat().beatThisFrame()) { /* trigger something */ }
```

Depends on **rigNodeComponent** (the `AudioBus`) and **rigComponent**
(`CMusicTransport` / `CMusicClock` PODs). Example:
[`examples/audio`](examples/audio/) - beat-clock plucks through the Mixer,
five live meter bars.

[API/docs](https://rigkid.github.io/rigAudio/)
