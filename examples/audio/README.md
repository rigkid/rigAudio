# audio

![preview](img/preview.png)

Registers **rigAudio** and plays a little sequence out of the box: the polled
beat clock triggers an app-local `ISynth` pluck pair (bass on the bar, a
four-note arp on every beat) through the Mixer with a schroeder reverb send.
The capture side shows five live meters - level, bass, mid, treble, peak - as
plain rect entities the host presents. Any sound the machine plays (Windows
loopback) or the microphone hears drives them the same way.
