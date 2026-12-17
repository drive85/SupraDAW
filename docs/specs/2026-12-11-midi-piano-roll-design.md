# MIDI Input, Recording & Piano-Roll Patterns — Design

**Date:** 2026-12-11  
**Status:** Approved (user picked approach C + piano-roll pattern view)  
**Project:** Supra DAW (`/home/erick/MiMo/daw/`)

## Intent

FL Studio–style MIDI workflow for Supra DAW:

1. Play any instrument (3xOsc today, future types later) from MIDI input.
2. Laptop QWERTY keyboard maps as a piano (no hardware required).
3. Record MIDI into the **pattern** (piano-roll view, not hard-quantized bitmask only).
4. Record MIDI into the **playlist** as a MIDI clip that plays through an instrument.
5. Choose which sample or instrument a pattern row/channel plays.

## Goals

- Live MIDI note-on/off with velocity into the selected instrument.
- Typing-keyboard-as-piano (FL layout: rows → white/black keys, octave shift).
- Pattern record: notes land in a piano-roll with real timing (and velocity).
- Playlist record: MIDI clip on a track, played back through its instrument.
- Channel/pick UI: assign instrument or drum kit to a pattern row.
- Works with zero hardware (keyboard only); hardware MIDI is an optional source later.
- Existing projects still load (save format bump with backward read).

## Non-goals / Anti-goals

- No VST/plugin hosting.
- No multichannel MIDI CC mapping UI in v1 (note-on/off + velocity only).
- No multi-timbral polyphony redesign beyond what note-lists need (voices stay simple).
- No audio recording changes (mic path untouched).

## Constraints

- C + GTK3 + PipeWire only; no ALSA dev headers installed today (PipeWire/JACK MIDI or pure typing-keyboard path first; ALSA seq optional if `alsa-dev` added later).
- Engine is real-time audio callback — MIDI/UI must not block it (lock-free or double-buffered event queues).
- Monophonic-ish synth voices today; note-list playback may steal/retrigger (acceptable v1).
- No git; backups under `daw/.backup/<ts>-pre-midi/` before big edits.
- Screenshot proof rule still applies for UI claims.

## Approaches considered

| | Approach | Verdict |
|---|----------|---------|
| A | Quantize MIDI into 16-step bitmasks only | Too coarse; user chose piano-roll pattern view |
| B | Full note-list engine everywhere from day one | Clean but larger blast radius on day one |
| **C** | **Hybrid: note-list core + piano-roll pattern UI + MIDI clips in playlist** | **CHOSEN** (user: “c, the pattern view becomes a piano roll”) |

## Design (how it gets built)

### 1. Core note model (engine)

```c
typedef struct {
  uint32_t tick;      /* PPQ-based position in pattern (e.g. 480 PPQ) */
  uint8_t  note;      /* MIDI note 0..127 */
  uint8_t  velocity;  /* 1..127 */
  uint8_t  length;    /* in ticks (min 1); monophonic steal on overlap */
  uint8_t  flags;     /* reserved */
} DawNote;
```

- Pattern holds `DawNote notes[DAW_MAX_NOTES]` + count (cap e.g. 512).
- Drum bitmask rows remain for the classic 16-step pads; instrument channels use note lists.
- PPQ = 480; 16th note = 120 ticks. Pattern length still 16 steps (1 bar) in v1.

### 2. MIDI input path

- **Source 0 (always):** GTK key → note number → `daw_engine_note_on/off(note, vel)`.
  - FL typing map: Z/M rows white keys, S/D/… black keys; `,`/`.` octave down/up; velocity default 100 (hard hit = 127 via shift optional).
- **Source 1 (optional):** PipeWire MIDI (JACK MIDI port or ALSA seq bridge) → same API. If no device, UI shows “No MIDI device — use typing keyboard”.
- Engine exposes `daw_engine_midi_note_on/off(ch, note, vel)`; routes to **active channel** (selected instrument, or drum pad if channel is drums).

### 3. Recording

Transport REC + a mode toggle (toolbar):

| Mode | Behavior |
|------|----------|
| **Pattern** | While playing, incoming notes append to active pattern’s note list with start = current song position (in ticks). Overdub by default; STOP commits. |
| **Playlist** | While playing, notes buffer into a temp list; STOP creates/replaces a **MIDI clip** on the armed track: `DawMidiClip { start, len, instrument_idx, notes[] }`. |

- Quantize option: **off** (free) / **1/16** / **1/8** snap on commit (FL-style).
- Existing audio record (mic) stays on a separate “AUD” arm path so it doesn’t fight MIDI REC.

### 4. Piano-roll pattern UI (replaces/extends instrument step rows)

- Bottom-dock pattern panel gains a **piano-roll view** for the selected instrument channel:
  - Vertical piano keys (note names), horizontal time = 1 bar (16 steps gridlines).
  - Click-drag to draw notes; drag edges for length; click note to select; Del removes.
  - Existing 16-step bitmask row can remain as a thin “step view” toggle for drums.
- Channel strip above roll: **picker** — dropdown listing instruments + drum kits (“3x Osc 1”, “Kit: 808”, …). Selecting sets which channel the roll/edit and live MIDI target.

### 5. Playlist MIDI clips

- New clip type alongside audio clips: draw as a lane with note dashes (mini preview).
- Playback: at clip start, engine feeds clip’s notes through `instrument_idx` voice at correct ticks (reuse note-on path with scheduled times from transport position).
- Click clip → edit opens same piano-roll UI scoped to that clip (v1: edit clip notes in place).

### 6. Sample / instrument picker in patterns

- Channel header dropdown (and right-click on drum pad row): assign source.
  - Instruments: any `DawInstrument` index.
  - Drums: kit + sound (existing `pad_kit`/`pad_sound` menus reused).
- Live MIDI and pattern record always target the **focused channel**.

### 7. Save format

- Bump SDAW **v5**: append note lists + MIDI clips after existing POD blocks.
- Loader: v1–v4 → empty note lists, step bits still drive instruments (compat).
- v5 reader fills `DawNote[]` and `DawMidiClip[]`.

### 8. Threading

- MIDI/UI → engine: SPSC ring of `DawMidiEv {type, note, vel, tick}` written from UI/audio-adjacent, drained at top of `on_out_process`.
- Record buffer: UI thread only touches after STOP (engine publishes a snapshot pointer).

## What’s left for the builder

- Implement in order: note model + save v5 → MIDI API + key map → piano-roll widget → pattern record → MIDI clips in playlist → channel picker → selftest + screenshots.
- Install optional `alsa-dev` only if PipeWire MIDI path proves insufficient.
- Keep backups before each large edit batch.

## Open calls (builder’s defaults)

- PPQ 480, pattern = 1 bar, velocity default 100 for typing keys.
- Quantize default **off** for pattern record (user can toggle 1/16).
- Max 512 notes/pattern, max 64 MIDI clips.
