# Supra DAW

A deliberately small native DAW for quick demos on SupraOS. It uses the
GTK3/PipeWire stack that is already part of the desktop, so it adds no
Electron, Rust, JACK, or background services.

**Dev-only:** this app is not installed by `supra-bootstrap.sh` and is not part
of the restore payload.

## Features

- Audio tracks with arm, mute, solo, volume, pan, waveform clips, and WAV import.
- Add tracks on demand, up to 32 total; new tracks auto-link to matching mixer channels.
- One mono microphone take at 48 kHz, 5-minute cap, saved into the armed track.
- Clip editing: move clips by dragging, cut/copy paste between tracks, paste at playhead.
- 16-step drum sequencer with five sound kits (5 drum machines × 5 one-shots each).
- Right-click any pad name to switch its kit or per-pad sound (organized by model → one-shot name).
- Paste the drum pattern as audio clips onto new tracks.
- Replace any factory drum sound with your own mono/stereo WAV per kit/sound slot.
- Hide/show the pattern panel or the track mixer to make room for editing.
- Click the **SUPRA DAW** title for an app menu: Settings, About, Quit.
- Settings window (Audio / General / Instruments / About). The Audio page lists PipeWire output sinks and input sources, lets you pick them, restarts the audio engine with the chosen routing, and has a Low latency mode toggle (requests a 128-frame buffer); it also shows engine status.
- Mixer: FL-style horizontal row of vertical channel strips, each with a volume fader, a rotary pan knob, arm/mute/solo buttons, and an FX insert slot (reserved for future effects, not implemented yet). When shown it tiles to the right of the pattern panel, which keeps its controls (drum volume, master, paste) grouped compactly on the left. Channels link to their respective tracks.
- Magnetic lock: every slider and knob resists small accidental movement around its set value (a ~2% dead zone) until you push past it.
- Project save/load in `.supradaw` format; version 3 supports kits, pad assignments, and embedded custom drum samples.
- 48 kHz, 16-bit stereo WAV mixdown export.
- Offline render validation: `supra-daw --render-demo output.wav`.
- Instrument **+ INSTRUMENT** under the pattern opens the installed-instrument
  list (FL-style channel rack). Pick a type to insert a row; **E** edits,
  **X** removes.

## Build and install

The GTK3/PipeWire development headers are not part of the normal runtime.
Install the toolchain only when needed:

```sh
su -c ./dev/deps.sh
./dev/daw/build.sh
```

`build.sh` compiles the app, installs `~/.local/bin/supra-daw`, installs the
desktop launcher, and copies the factory drum samples to:

```
~/.local/share/supra-daw/drums/
```

Run it from the application menu or with `supra-daw`.

To remove the build toolchain afterward:

```sh
su -c "apk del build-base meson ninja gtk+3.0-dev pipewire-dev"
```

## Controls

| Action | Control |
| --- | --- |
| Play / pause | `Space` or **PLAY** |
| Record / finish take | `R` or **REC** |
| Stop and return to start | **STOP** |
| Save | `Ctrl+S` |
| Save as | `Ctrl+Shift+S` |
| Open | `Ctrl+O` |
| Export WAV | `Ctrl+E` |
| Quit | `Ctrl+Q` |
| Arm a track | click its lane, or its **R** button |
| Add a track | **+ TRACK** below the last track |
| Hide/show pattern | **PATTERN** toggle in the toolbar |
| Hide/show mixer | **MIXER** toggle in the toolbar |
| Bottom dock order | Panels tile left→right in the order they were toggled on; dock scrolls |
| Open app menu / Settings | click the **SUPRA DAW** title in the toolbar |
| Adjust channel pan | drag or scroll the rotary knob on a mixer channel |
| Import audio into a track | **IN** on that track header |
| Cut / paste a track clip | **CUT** / **PASTE** on that track header |
| Move a clip | drag it left/right on its lane |
| Paste drum pattern to tracks | **PASTE** in the pattern header |
| Switch pad kit / sound | right-click a pad name, pick kit → sound |
| Enable low latency | Settings → Audio → **Low latency mode**, then Apply |
| Load a drum sample | **L** on that drum row |
| Reset factory drums | **DEFAULT** in the drum header |
| Add instrument | **+ INSTRUMENT** under the pattern — pick from installed list |
| Edit instrument | **E** on that instrument row |
| Remove instrument | **X** on that instrument row |

Click the ruler to move the playhead. Click a lane to arm it. The timeline
auto-scrolls during playback. The whole track area scrolls vertically when more
tracks are added, so the window stays tiled without resizing the drum panel.

## Factory drum kits

Five kits, each with five one-shot slots (KICK, SNARE, HAT, CLAP, TOM).
Kit 1 loads the factory samples; kits 2–5 use synthesized placeholder tones
until you load your own WAVs per slot via the right-click kit menu or **L**.

| Pad | One-shot | Factory sample (Kit 1) |
| --- | --- | --- |
| KICK | kick | `808-kick.wav` |
| SNARE | snare | `lm2-snare.wav` |
| HAT | hat | `cr78-hat.wav` |
| CLAP | clap | `tr505-clap.wav` |
| TOM | tom | `mrk2-tom.wav` |

Sources and licenses are documented in
[`samples/LICENSE.md`](samples/LICENSE.md). The TR-808 kick is CC0-1.0; the
other four Oramics Sampled files are explicitly Public Domain.

## Project format

`.supradaw` version 3 stores:

- BPM, armed track, drum/master volumes, and the 5-row drum pattern.
- Active track count plus per-track start, length, volume, pan, mute, solo, and
  mono float samples.
- Each kit's name, each pad's kit/sound assignment, each sound's name and
  mono float samples.

Version 2 projects still load using kits/pads assigned from Kit 1. Version 1
projects still load using the original 4-track, 4-drum layout; they inherit the
factory drum samples and add the fifth pad empty.

## Source layout

- `daw.c` — GTK3 window, toolbar, track headers, timeline, drum grid, file
  dialogs, shortcuts.
- `engine.c` — PipeWire playback/capture, mixer, WAV loader, sample drum voices,
  recording, project I/O, WAV export.
- `engine.h` — public engine API, limits, and snapshot structs.
- `build.sh` — compile/install script.
- `samples/` — five factory WAVs plus attribution/licensing.
- `supra-daw.desktop` — application-menu launcher.

## Instrument standard

Instruments must stay light (Dell Chromebook 12 class CPU):

- Fixed POD state only — no malloc on the audio thread, no plugins/scripting.
- Max 8 slots × 3 oscillators, monophonic per slot, simple attack/release.
- Denormal flush on the audio thread; envelope floor so tails die cleanly.
- Parameters clamped in engine setters; project format is versioned.
- First type: **3x Osc** — sine/saw/square/triangle, per-osc level + octave,
  global MIDI note, 16-step pattern gate.

## Design limits

- Audio is mono per track, 48 kHz; mixdown/export is stereo.
- Maximum 32 tracks, 300 seconds per recorded/imported clip, 10 seconds per
  drum sample, 5 kits × 5 sounds, 8 instruments (3x Osc).
- Seat-of-the-pants demo tool, not a replacement for Ardour: no plugin hosting,
  MIDI, automation, or multi-take comping. Per-slice volume editing is reserved
  for future work.
