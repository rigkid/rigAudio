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
range. `startRecord` / `takeRecord` streams capture to a WAV - the **Record
Format** preference picks how samples are stored: 16-bit PCM (default), 24-bit
PCM, or 32-bit float (lossless capture, twice the disk of 16-bit). No time
cap; classic RIFF ~4 GiB (~6 hours stereo 48 kHz at 16-bit, ~3 at float). The
audio callback writes a short ring; Update drains it to disk. Apps pick the
path (WaveTape writes `takes/record-N.wav` under the OS user-config dir). The
audio callback never allocates and never touches the disk.

If a source fails to open (mic privacy settings, no loopback backend), the pack
falls back to the other source, then warns and publishes zeros - apps keep
running.

- `Microphone` - a capture device. On Windows, desktop apps need
  Settings > Privacy > Microphone enabled.
- `Loopback` - system audio (WASAPI only; falls back to the microphone
  elsewhere).

Source and input device are user preferences (File > Preferences >
**Audio** > Capture, section `rigAudio.capture`): **Source** picks Microphone or System Loopback,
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

Playback settings live in the same Preferences page (File > Preferences >
**Audio** > Playback, section `rigAudio.playback`):

- **Sample Rate** - device rate; Device Native (default) or 44.1 / 48 / 88.2 /
  96 kHz (`mixer().setDeviceConfig`). Changing it restarts playback.
- **Buffer Size** - device period in frames; Auto (default) or 64..2048.
  Smaller buffers lower latency, larger ones survive load - Pi installs prefer
  larger. The backend may adjust both; `sampleRate()` / `bufferFrames()` report
  what actually opened. Bit depth is not a setting: the mixer renders 32-bit
  float and miniaudio converts to whatever the device wants.
- **Antialias Resampling** - when a voice downsamples (pitch or file rate above
  the device rate) the mixer box-averages the source frames each output sample
  spans, a cheap pre-decimation lowpass that stops content above the output
  Nyquist folding back into band (`mixer().setAntialias`). Off is the raw
  linear-interp read - brighter, aliased, the classic sampler crunch.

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
audio::saveWav("out.wav", file->data(), file->frames(), file->channels(), file->sampleRate());
auto tags = audio::readTags(file->path());

// Record from the capture device (Preferences > Audio picks input + format):
audio->startRecord("take.wav");
// ... later:
std::string take;
int ch = 0, sr = 0;
if (audio->takeRecord(take, ch, sr)) {
	file->load(take);
}

// Beat:
audio->beat().start();
if (audio->beat().beatThisFrame()) { /* trigger something */ }
```

Depends on **rigNodeComponent** (the `AudioBus`) and **rigComponent**
(`CMusicTransport` / `CMusicClock` PODs). Example:
[`examples/audio`](examples/audio/) - beat-clock plucks through the Mixer,
five live meter bars.

[API/docs](https://rigkid.github.io/rigAudio/)
