# rigAudio

![preview](examples/audio/img/preview.png)

Audio in and out over [miniaudio](https://miniaud.io/). Three seams, all
optional per app: capture analysis, a playback mixer, and a polled beat clock.

## Capture + analysis

Opens the default microphone or, on Windows, a WASAPI loopback of whatever the
machine is playing. The audio thread runs cheap one-pole band splits (~200 Hz /
~2 kHz); every Update the pack publishes normalized 0..1 `level` / `bass` /
`mid` / `treble` / `peak` to the `AudioBus` (`src/AudioBus.h`), where
**rigNode** `mod.audio` nodes read them to modulate anything. The bus also
carries the ISF `audio` / `audioFFT` spectrum, CV levels (`mod.cv`), and the
beat clock tempo (`AudioTempoSnapshot`, read by `mod.beat` when the host has
not published an active node `TempoBusValues`). It lives on a pack-owned
`AudioLiveBus` while rigAudio is registered. The same TU builds as leaf target
**rigAudioBus** (no miniaudio): readers that only need bus values link that
instead of the full pack and test `RIGKIT_HAS_RIGAUDIOBUS`. A reader pack
`include`s `AudioBus.cmake` to define only that target; the full `rigAudio`
library (and `audio_features_smoke`) is `EXCLUDE_FROM_ALL`, so miniaudio
compiles only when something links `rigAudio`. Slow auto-gain keeps quiet and loud material both in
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
  elsewhere). Pick which playback device to tap (default = Windows default
  output). USB mixers often show a Speakers endpoint that is silent unless
  Windows is playing into it - for analog/USB capture, use Microphone and
  pick the mixer's recording device.

Source and input device are user preferences (File > Preferences >
**Audio** > Capture, section `rigAudio.capture`): **Source** picks Microphone or System Loopback,
**Input Device** picks the system default or any capture device enumerated at
startup (Microphone source). **Loopback Device** picks which playback output
to tap (System Loopback). Changing either restarts capture immediately; the
choice persists in
`rigkit_settings.json` like every other preference section.

## Playback - `mixer()`

Stereo mixer over the default playback device, idle until `start()`. Renders
registered `ISynth` sources (rigOpen303, rigDexed, or app-local synths) and
`AudioFile` sample voices (WAV / FLAC / MP3, decoded in memory), then runs
DAW-style parallel sends (`ISendFx`). Built-in send effects: `pass`,
`highpass` / `lowpass` (resonant SVF), `schroeder` / `reverb` (comb + allpass
reverb), `delay` (ping-pong echo),
`exciter` (highpassed harmonics), `drive` (full-band saturation), `phaser`
(four-stage stereo phaser), `bitcrush` (rate/depth crush into a resonant
lowpass), `ellipse` (24 dB/oct side highpass, bass-mono below the
crossover), `lowshelf` / `highshelf` / `bell` (RBJ, stereo or mid/side),
`width` (side scale), `limiter` (linked peak duck above a threshold),
`ceiling` (linked clip at the rail), `deesser` (split-band sibilance duck),
`ringmod` (sine-carrier ring modulator);
packs register more via `registerSendFx`. Audio-thread
callbacks never allocate; note and parameter calls stay Update-thread cheap.
Apps tap the post-fader stereo output with `mixer().setOutputTap` /
`takeOutputTap` (fixed 65536-frame ring; the audio thread only copies).
Lock-free cut meters on the same bus: `masterCorrelation` (L/R, -1..+1),
`masterVertical` (lowpassed side ~150 Hz), `masterRiaaPeak` (IEC emphasis
peak; the speakers still hear the flat master).

Playback settings live in the same Preferences page (File > Preferences >
**Audio** > Playback, section `rigAudio.playback`):

- **Output Device** - where playback goes. System Default, or any output
  enumerated at startup (the same list as Capture's **Playback to tap**).
  Changing it restarts the device. The mixer uses that enumeration's context
  and refuses the null backend, which accepts writes and plays nothing.
- **Scope Device** - card for the XY oscilloscope. Same as output (default)
  plays the trace on Output Device. Any other card opens a second playback
  device, so the mix and the scope can run at the same time. Picking the same
  endpoint as Output Device stays on the one device.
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

## XY oscilloscope

XY oscilloscope output lives on the **rigScope** leaf (`setXyScope`,
`publishScopeLayer`, `XyScopeSynth`). List that leaf in `app.json` (audio
comes in nested). Playback prefs still hold Scope Device / XY Scope toggles;
the leaf reads them each Update. Patch tip to CH1 and ring to CH2, scope in
XY. Sound-card outputs are usually AC-coupled, so a very slow trace drifts
toward center.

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

// Capture meters (also on the AudioBus for mod.audio):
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

Depends on **rigComponent**, **rigMusicComponent** (`CMusicTransport` /
`CMusicClock` PODs), and **rigProject**. No dependency on **rigNode** - rigNode
reads the `rigAudioBus` leaf instead. Example:
[`examples/audio`](examples/audio/) - beat-clock plucks through the Mixer,
five live meter bars.

## Style

Format first-party `src/` and `examples/` with clang-format before commit (never `third_party/`).

```bash
./tools/format.sh
./tools/install-hooks.sh    # once per clone - pre-commit formats staged C/C++
```

Hooks only look for `clang-format` on PATH and warn, without formatting, when it is missing. Put it on PATH:

- **Windows:** install [LLVM](https://github.com/llvm/llvm-project/releases) (enable "Add LLVM to the system PATH"), or `winget install LLVM.LLVM`, then open a new shell. Confirm: `clang-format --version`.
- **macOS:** `brew install clang-format`
- **Linux:** `sudo apt install clang-format`

From a RigKit host checkout, `./tools/install-hooks.sh` wires every pack repo. Full policy: [RigKit packs Style](https://github.com/rigkid/RigKit/blob/main/packs/README.md#style).

[API/docs](https://rigkid.github.io/rigAudio/)
