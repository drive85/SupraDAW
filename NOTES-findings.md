# Supra DAW — Inspection Findings

Date: 2026-12-09 · Inspected by: MiMoCode · Scope: full static review of `/home/erick/daw/`

---

## 1. Project overview

A deliberately small native DAW for quick demos on SupraOS (Dell Chromebook 12,
Alpine Linux, musl, low-power x86_64). GTK3 + PipeWire, no Electron/JACK/background services.

### Layout

```
/home/erick/daw/
├── README.md            153 lines  — features, controls, build docs
├── build.sh              11 lines  — single cc invocation + install
├── daw.c              3,136 lines  — GTK3 UI (single translation unit)
├── engine.c          2,377 lines   — PipeWire audio engine + I/O
├── engine.h             194 lines  — public engine API / limits / structs
├── supra daw.md       5,104 lines  — exported AI dev session log (Dec 8–9)
├── supra-daw                       — built PIE binary (has symbols)
├── core               17.5 MB      — SIGSEGV core dump (Dec 9 19:10) — see §5
├── supra-daw.desktop               — freedesktop launcher
├── samples/                         — 5 factory WAVs + LICENSE.md (CC0/PD)
└── .verify/                         — 18 selftest screenshots (PNG)
```

- **No git repo** — no version history; only rollback point is
  `/home/erick/SupraOS/dev/build-backups/daw-20261207-204605/` (predates kits/instruments).
- Historically lived at `/home/erick/SupraOS/dev/daw/`; was moved out, and several
  docs still point at the old paths (§4).

### Stack & build

| Aspect | Detail |
|---|---|
| Language | C11 (`-std=c11 -D_GNU_SOURCE`) |
| UI | GTK3 + Cairo custom drawing, inline CSS |
| Audio | PipeWire 0.3, `pw_thread_loop`, RT-process streams |
| Build | `./build.sh` — one `cc` call, `-O2 -Wall -Wextra`, zero warnings |
| Deps | `pkg-config gtk+-3.0 libpipewire-0.3`; `grim` only for selftest screenshots |
| Run | `supra-daw`, `supra-daw --render-demo out.wav`, `supra-daw --selftest` |

### Architecture (two .c files)

- **`engine.h`** — limits: 48 kHz, 32 tracks, 5 kits × 5 sounds, 16 steps,
  8 instruments (3x Osc), 300 s record cap, 10 s drum cap. POD-only instrument
  standard (no malloc on audio thread).
- **`engine.c`** — DSP (osc/synth/drums/pan/mix/soft-limit/denormal flush),
  PipeWire setup + RT callbacks, transport/record, clip editing, kit/sample
  loading, project save/load (custom little-endian `.supradaw`, v1–v4),
  WAV import/export.
- **`daw.c`** — all UI: timeline, track headers, drum grid, mixer, instrument
  rack, settings dialog, shortcuts, `--selftest`, `--render-demo` entry points.

### Threading model

- GTK main thread: all UI + engine setters (each takes `e->lock` briefly).
- PipeWire RT thread: `on_out_process`/`on_in_process` take `e->lock` for the
  whole block — UI can stall up to one quantum (accepted tradeoff).
- Previews are lock-free (atomic bitmasks consumed by RT thread).
- **`e->lock` is a plain non-recursive mutex** (`pthread_mutex_init(&e->lock, NULL)`,
  `engine.c:685`) — root cause of the two deadlocks in §2.

### Tests

- `--selftest`: in-process GUI layout assertions + `grim` screenshots; exit code = failure count. **Passing (0 failures)** after this session's fixes.
- `--render-demo`: offline WAV render smoke test; produces 9.5 s stereo WAV, peak/RMS sane.
- No unit tests, no CI, no lint/format config. Session log shows only v3 save/load was ever manually tested — v1/v2 paths were unexercised (which is how the deadlocks survived).

---

## 2. Critical bugs (FIXED this session)

### 2.1 Self-deadlock on the DEFAULT button ✅
- `daw_engine_reset_drums` locked `e->lock`, then called `daw_engine_reset_kits`,
  which re-locks inside `kit_load_sample` (`engine.c:1047`) and the synth-tone
  loop (`engine.c:1106`). Non-recursive mutex → permanent hang of UI + audio thread.
- Trigger: clicking **DEFAULT** in the drum header with factory samples installed (the normal case).
- **Fix:** dropped the outer lock in `daw_engine_reset_drums`; `reset_kits` is self-locking.

### 2.2 Self-deadlock loading a version-1 project ✅
- `daw_engine_load` held `e->lock` (taken at `engine.c:2056`) while calling
  `daw_engine_reset_kits` in the v1 fallback branch → same nested lock.
- Trigger: File → Open on any v1 `.supradaw` (v1 files are accepted by the loader).
- **Fix:** briefly release the lock around the `reset_kits` call in the v1 branch.
- **Verified:** test harness (`/tmp/deadlock_test.c`) calls `reset_drums` then
  loads a crafted minimal v1 project — both complete; `PASS`, exit 0.

### 2.3 Use-after-free on drum sample replacement ✅
- `kit_load_sample` freed the old pad buffer but only cleared `k->voice[sound]`.
  Drum voices are indexed by **drum row**, not sound slot: any row `d != sound`
  mapped to that kit+sound kept a dangling `DrumVoice.samples` → audio thread
  read freed memory (`drum_trigger` `engine.c:306`, `drums_render_ctx` `engine.c:342/357`).
- Same class in `daw_engine_load_drum_wav` (cleared only `voice[drum]`).
- **Fix (both sites):** after `free(old)`, clear **every** voice in the kit whose
  `samples == old` (pointer scan under the engine lock — RT thread can't race).

### 2.4 Data loss on OOM in paste ✅
- `daw_engine_paste_clip` freed the destination clip **before** allocating the
  copy; `malloc` failure destroyed the track's clip and returned an error.
- **Fix:** allocate + memcpy into a temp buffer first, then `free` the old clip
  and swap in the new one.

---

## 3. High-severity bugs (NOT yet fixed — next pass)

### 3.1 Project save blocks the audio thread for the whole write
- `daw_engine_save` holds `e->lock` across every `fwrite` of track samples
  (`engine.c:1776` region) and all 25 kit samples — on slow Chromebook eMMC this
  stalls the RT thread → guaranteed xruns. Export already does it right
  (copy under lock, render lock-free); save should copy-then-write the same way.

### 3.2 Recording failures are silent / misleading
- Capture-stream errors only print to stderr; `audio_state` is set to error only
  for **playback** failures. With a dead mic, REC appears to work, captures 0
  frames, the take is silently discarded at commit, UI reports "Recording stored."
- The record-start error dialog blames the microphone, but `record_start` only
  fails when already-recording/unarmed/**malloc of the 57.6 MB buffer fails**
  (plausible OOM on a 2–4 GB Chromebook) — OOM never mentioned.
- `audio_failed` flag is never cleared after a successful Settings→Apply restart.

### 3.3 Unreachable legacy v2 project loader branch
- `engine.c` has `if (have_drum_data && !bad) { … }` followed by
  `} else if (have_drum_data && !bad) { … }` — identical conditions, so the
  legacy 5-drum reader is dead code. If a real v2 file uses that layout it will
  be misparsed as 5 kits → "Project file is corrupt". First branch should almost
  certainly be guarded by `version >= 3` (compare the pad-assignment block).

---

## 4. Medium-severity findings (NOT fixed)

### Serialization
- **Version drift:** save writes v4 (`engine.c:1760` region), loader accepts 1–4,
  README still documents "version 3" as current.
- **"No armed track" doesn't round-trip:** `armed = -1` saved as `0xFFFFFFFF`,
  loads as track 0 armed.
- **No `isfinite` checks on loaded floats** (track volume/pan, drum/master volume,
  instrument levels). `clampf` passes NaN through → a corrupt project can
  permanently NaN/mute the output.

### WAV I/O & memory (low-power hardware)
- Import temp buffer can reach ~230 MB for a 192 kHz 5-minute file (resample
  source allocated at full input rate first).
- 32-bit `fseek` portability (`(long)` casts) — would break on i686 Alpine.
- Project load peak memory ≈ 2× project size (new buffers coexist with old until swap).
- Record buffer is always the full 57.6 MB until commit shrinks it.

### UI performance (Chromebook)
- `ui_tick` re-queues timeline + ruler draws every 50 ms **even when idle**;
  timeline strokes per-pixel waveform paths across full clip width 20×/s.
- Timeline grows to `playhead + 5 s` continuously during playback → reallocation
  roughly every 42 ms.
- Opening Settings blocks the GTK loop up to ~400 ms (two device enumerations,
  each capped at 200 ms).
- Mixer fader range 0–1.5 vs header volume slider 0–1.2 — values in between
  silently display as 1.2 in the header.

### Sequencer / instruments
- `synth_voice_render` computes `pow(2, …)` **per sample per voice** despite the
  instrument standard in `engine.h:36-37` mandating precomputed base frequency —
  up to 8 voices × 48 kHz of `pow()` on a Bay Trail CPU.
- Instrument `last_step` is not reset on play/stop/seek/BPM changes (only drum
  `pad_last_step` is) → after pause→seek back to the same step, that step's synth
  note is skipped while the drum step retriggers.

### Error handling & lifecycle
- Factory sample load failure at startup is silently ignored; search dirs include
  CWD-relative `"samples"` — running the binary outside its install dir leaves
  kit 1 empty with no UI warning.
- Engine never freed on normal quit (only the `--render-demo` path calls
  `daw_engine_free`) — no graceful PipeWire teardown.
- Snapshot hands raw sample pointers to the UI, which reads them **without the
  lock** while the audio thread writes — C11 data race (benign on x86 in practice).
- Import while recording on the same track silently overwrites the just-committed take.

### UI behavior
- Bare `R` records even when Ctrl is held (Ctrl+R also triggers record).
- Right-click kit label ("Kit > Sound") is overwritten by the next
  `refresh_controls` with just the sample name.
- `on_paste_pattern` reports "pasted to new track(s)" even when 0 tracks were
  pasted (empty pattern returns 0 = treated as success).

### Dead code / stubs (intentional or harmless)
- FX insert slots: tooltip + click handler are explicit "not implemented yet"
  stubs (documented; reserved for future work).
- Settings → General: placeholder text.
- `daw_engine_load_kit_wav` (`engine.c`): zero callers — dead public API.
- Dead store `daw.c:764`, dead ternary `daw.c:1135`, unused snapshot at
  `daw.c:2301-2305`, unused `phase` in `synth_drum_tone`, unused
  `InstrEditCtx.done` field.

### Platform / build
- `build.sh` installs the binary **before** `install -d` creates the target
  directories → fresh-system install aborts under `set -e` (script has no
  `set -e` today, so it silently half-fails instead).
- README build paths `su -c ./dev/deps.sh` and `./dev/daw/build.sh` no longer
  exist (tree moved); `apk del … meson ninja` advice doesn't match `build.sh`
  (plain `cc`); SupraOS `dev/README.md` link to the DAW is broken.
- Hard-coded `"48000"` in a latency property instead of `DAW_RATE`.
- `--selftest` screenshots shell out to `grim` via `system()` and capture the
  whole screen (undocumented external dep; fragile quoting).
- Hard-coded `'DejaVu Sans Mono'` in CSS/Cairo — falls back silently on minimal installs.

---

## 5. Core dump / crash evidence

- `/home/erick/daw/core` — 17.5 MB, Dec 9 19:10, `./supra-daw` (no args).
- Parsed read-only (no gdb on system):
  - **SIGSEGV (11), `si_code=128` (SI_KERNEL/#GP), `si_addr=0`**, faulting
    thread = main thread, `rax=0xaaaaaaaaaaaaaaaa` (freed/poisoned memory pattern).
  - RIP inside `/usr/lib/libgtk-3.so.0.2420.32` (widget-tree iteration near
    `gtk_widget_get_visible`); main-thread stack scan shows `magnet_read+0x44`
    (`daw.c` — calls `gtk_range_get_value`) → likely a destroyed/invalid widget
    being read during UI value refresh.
- **Not reproducible** with the current build: `--selftest` passes cleanly (0
  failures) after today's fixes. Timeline: crash 19:10 → `daw.c` edited 19:43 →
  binary rebuilt 19:44 → the crash likely predates a later same-day fix.
- The `core` file is **kept** in the tree as evidence; delete it once you're
  satisfied (`rm /home/erick/daw/core`). Re-capture with `ulimit -c unlimited`
  if it ever recurs; `gdb` is not installed (`su -c "apk add gdb"`).

---

## 6. Known-pending / intentional (do not "fix")

- **Low-latency mode (128-frame buffer) does not work** — explicitly deferred
  by the user in the session log ("nope, does not work, but we leave it
  pending"). README documents it as working — doc/reality mismatch. Root area:
  `PW_KEY_NODE_LATENCY "128/48000"` on the output props only.
- **FX insert slots** and **Settings → General** — intentional placeholders.
- **Per-slice volume editing, plugins, MIDI, automation** — documented future work.

### User-requested backlog (2026-12-13)

- **FX** — mixer insert effects (reverb/delay/EQ at minimum).
- **3x Osc polyphony** — currently monophonic voice per instrument slot
  (`SynthVoice` in engine.c); need N voices + voice allocation for chords
  and overlapping notes from piano roll / MIDI clips.

---

## 7. Session-log loose ends (`supra daw.md`)

- Log ends mid-task (three empty `continue` turns at the tail): the in-flight
  question was whether instrument rows rebuild correctly after File → Open.
  Current `sync_instruments` rebuilds rows only when the **count** changes —
  a same-count project load only relabels rows. Unverified; likely fine but
  worth a manual check when opening a project with instruments.
- The TODO list in the log is stale — everything listed there is implemented.

---

## 8. Verification status of this session's fixes

| Check | Result |
|---|---|
| `./build.sh` (`-Wall -Wextra`) | ✅ zero warnings |
| `--render-demo /tmp/daw-test.wav` | ✅ 1,824,044 bytes (9.5 s stereo) |
| `--selftest` | ✅ PASS (0 failures), no crash |
| Deadlock harness (reset_drums + v1 load) | ✅ PASS, no hang |
| UAF / paste-OOM fixes | ✅ applied; static verification (pointer-scan under lock / alloc-before-free) |
