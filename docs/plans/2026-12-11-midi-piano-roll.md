# MIDI + Piano-Roll Patterns Implementation Plan

> **For agentic workers:** Native execution (user: "go develop"). Steps use `- [ ]` checkboxes.

**Goal:** FL-style MIDI input, recording to pattern (piano roll) and playlist (MIDI clips), with instrument/sample channel picker.

**Architecture:** Note-list core in engine + SPSC MIDI event ring; GTK piano-roll widget in bottom dock; typing-keyboard always-on controller; save format v5 with v1–v4 compat.

**Tech Stack:** C11, GTK3, PipeWire (audio), no new deps for v1 (typing keyboard + UI; hardware MIDI later).

**Spec:** `docs/specs/2026-12-11-midi-piano-roll-design.md`

## Global Constraints

- Backup before large edits: `.backup/<ts>/` (done for pre-midi).
- Zero-warning build: `./build.sh` must stay clean under `-Wall -Wextra`.
- Selftest: `./supra-daw --selftest` must PASS.
- Audio thread never blocks on UI; MIDI via SPSC ring drained in `on_out_process`.
- SDAW v5 save; loader accepts v1–v4 (empty note lists).
- Pattern = 1 bar @ PPQ 480; max 512 notes/pattern; max 64 MIDI clips.
- Screenshot proof for UI claims.

## Review Focus

1. **Note-off without note-on / double note-off** — must not free/steal wrong voice; test keyboard spam.
2. **Record while not playing** — should no-op or arm cleanly; no crash, no corrupt list.
3. **v4 project load** — old file must open with step-driven instruments still audible.
4. **MIDI ring overflow** — drop oldest or reject with counter; never corrupt audio callback.
5. **Piano-roll click vs drag** — click creates min-length note; drag resizes; Del deletes; no accidental wipes.

---

### Task 1: Engine note model + MIDI API + ring

**Files:** `engine.h`, `engine.c`

**Interfaces:**
- Produces: `DawNote`, `daw_engine_midi_note_on(e, note, vel)`, `daw_engine_midi_note_off(e, note)`, `daw_engine_pattern_notes_*`, `daw_engine_set_active_channel`, save v5 hooks.

- [ ] Add `DawNote` + `DAW_PPQ 480`, `DAW_MAX_NOTES 512`, `DAW_MAX_MIDI_CLIPS 64` to `engine.h`
- [ ] Pattern note storage on `DawEngine` (per-instrument note arrays)
- [ ] SPSC ring `DawMidiEv` + `daw_engine_midi_note_on/off` (velocity)
- [ ] Drain ring in `on_out_process` → existing `note_on`/`note_off` path with velocity scaling
- [ ] Active channel: instrument index or drum pad
- [ ] Unit-style checks via `--selftest` additions (note add/remove/cap)
- [ ] `./build.sh` clean; selftest PASS

### Task 2: Save format v5

**Files:** `engine.c` (save/load)

- [ ] Bump magic version write to 5; append note lists + MIDI clip blocks
- [ ] Load v1–v4: empty notes, keep step bits; v5: full
- [ ] Selftest: save→load roundtrip notes preserved; synthetic v4 header still loads

### Task 3: Typing-keyboard piano (FL map)

**Files:** `daw.c` (`on_key`)

- [ ] FL layout: Z X C V B N M white; S D G H J black; QWERTY upper octave; `,`/`.` octave ±
- [ ] Route to active channel via `daw_engine_midi_note_*` with vel 100 (127 on Shift)
- [ ] Key release → note_off (track held keys)
- [ ] Selftest / manual: keys play 3xOsc

### Task 4: Piano-roll pattern UI + channel picker

**Files:** `daw.c`

- [ ] Replace/extend instrument step rows with piano-roll canvas (piano keys + grid + notes)
- [ ] Click-drag draw, edge-resize, click select, Delete remove
- [ ] Channel dropdown: instruments + drum kits; sets active channel + roll target
- [ ] Keep drum 16-step grid as toggle for pad channels
- [ ] Screenshot proof of roll + picker

### Task 5: Pattern MIDI recording

**Files:** `engine.c`, `daw.c`

- [ ] REC mode toggle: PAT | PLAY | OFF in toolbar
- [ ] While playing + PAT: note events append to active pattern note list with tick from playhead
- [ ] Quantize toggle: OFF / 1/16 / 1/8
- [ ] STOP commits; overdub default
- [ ] Selftest: record known notes → list contents match

### Task 6: Playlist MIDI clips

**Files:** `engine.h`, `engine.c`, `daw.c`

- [ ] `DawMidiClip { start, len_ticks, instrument, notes[] }` on track or global list
- [ ] PLAY record mode: buffer notes → STOP places clip on armed track
- [ ] Playback: schedule notes through instrument voice at clip-relative ticks
- [ ] Timeline draws clip as note-dash lane; click → edit in piano-roll scoped to clip
- [ ] Screenshot proof

### Task 7: Verification

- [ ] `./build.sh` zero warnings
- [ ] `--selftest` PASS (incl. new note/MIDI cases)
- [ ] Screenshots: piano roll, picker, recorded pattern, MIDI clip
- [ ] Report to user with paths
