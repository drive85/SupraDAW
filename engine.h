#ifndef SUPRADAW_ENGINE_H
#define SUPRADAW_ENGINE_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#define DAW_RATE 48000
#define DAW_CHANNELS 2
#define DAW_INITIAL_TRACKS 4
#define DAW_MAX_TRACKS 32
#define DAW_DRUMS 5
#define DAW_KITS 5
#define DAW_KIT_NAME_LEN 32
#define DAW_STEPS 16
#define DAW_MAX_RECORD_FRAMES ((int64_t)DAW_RATE * 300)
#define DAW_MAX_DRUM_FRAMES ((int64_t)DAW_RATE * 10)
#define DAW_DRUM_NAME_LEN 32
#define DAW_ERR_LEN 256
#define DAW_MAX_DEVICES 64
#define DAW_DEVICE_NAME_LEN 128
#define DAW_DEVICE_DESC_LEN 160
#define DAW_MAX_INSTR 8
#define DAW_OSC 3
#define DAW_POLY 8 /* voices per instrument (chords) */
#define DAW_PPQ 480
#define DAW_MAX_NOTES 512
#define DAW_MAX_MIDI_CLIPS 64
#define DAW_MIDI_RING 256
#define DAW_NOTE_NAME_LEN 8
#define DAW_MAX_PATTERNS 8
#define DAW_UNDO_DEPTH 32
#define DAW_INSTR_TYPE_3XOSC 0
#define DAW_INSTR_TYPE_SUBBASS 1

/*
 * Instrument standard (keep light — target hardware: Dell Chromebook 12)
 *
 * Any instrument type added later must obey these rules:
 *
 * 1. Fixed-size POD state. No malloc, no file I/O, no locks beyond the
 *    existing engine mutex on the control path. Audio thread only reads
 *    preallocated voice slots.
 * 2. Cost budget: monophonic per slot (one voice), ≤ DAW_MAX_INSTR slots,
 *    ≤ DAW_OSC oscillators each. Avoid filters, convolution, oversampling,
 *    and per-sample pow/exp in the render loop (pitch uses a precomputed
 *    base frequency from MIDI note).
 * 3. Denormal-safe: short attack/release envelopes with a floor; call
 *    dsp_flush_denormals() before offline render.
 * 4. Parameters are plain int/float fields, clamped in daw_engine_set_*.
 *    Project save is versioned; never silently change field layout —
 *    bump the SDAW version and keep a backward-compatible load path.
 * 5. UI mutates only through engine setters (thread-safe). The pattern
 *    gate is a 16-bit step mask shared with the drum grid.
 * 6. First (and only) type for now: "3x Osc" — FL-style subtractive
 *    starter: 3 waveforms (sine/saw/square/triangle), per-osc level and
 *    octave, global note, simple env. No unison, FM, or filters.
 * 7. New types get a static type id + function table; no runtime plugins,
 *    scripting, or shared libraries (too heavy for this machine).
 */

typedef struct {
  int wave[DAW_OSC];    /* 0 sine, 1 saw, 2 square, 3 triangle */
  float level[DAW_OSC]; /* 0..1 */
  int octave[DAW_OSC];  /* -2..+2 semitone octaves */
  int note;             /* MIDI note (36..84) */
  unsigned steps;       /* bitmask of DAW_STEPS steps */
} DawInstrument;

/* One MIDI note event in a pattern or clip (tick = PPQ position). */
typedef struct {
  uint32_t tick;     /* start position in ticks (DAW_PPQ per quarter) */
  uint8_t note;      /* MIDI note 0..127, or drum pad id when flags&0x10 */
  uint8_t velocity;  /* 1..127 */
  uint8_t length;    /* duration in 16th-notes (1..16); 0 = treat as 1 */
  uint8_t flags;     /* bit4=drum; bits0-3 = instrument or pad index */
} DawNote;

#define DAW_NOTE_F_DRUM 0x10u
#define DAW_NOTE_F_CH_MASK 0x0Fu

/* MIDI clip placed on the playlist timeline.
   pattern_idx >= 0: notes are live-linked to that pattern slot (auto-update).
   pattern_idx < 0: frozen copy in notes[]. */
typedef struct {
  int64_t start_frame;     /* timeline position in audio frames */
  int64_t len_frames;      /* duration in audio frames */
  int instrument;          /* >=0 instrument; <0 drum pad = -1-instrument */
  int track;               /* playlist lane 0..DAW_MAX_TRACKS-1 */
  int pattern_idx;         /* live source pattern, or -1 frozen */
  int note_count;
  DawNote notes[DAW_MAX_NOTES];
} DawMidiClip;

/* Lightweight clip box for UI snapshots (no note payload). */
typedef struct {
  int64_t start_frame;
  int64_t len_frames;
  int instrument;
  int track;
  int pattern_idx;
  int note_count;
} DawMidiClipBox;

/* Active MIDI target: instrument slot, or -1 drums with pad index. */
typedef enum {
  DAW_CH_INSTRUMENT = 0,
  DAW_CH_DRUM = 1
} DawChannelKind;

typedef struct {
  float *samples;
  int64_t start;
  int64_t len;
  int64_t cap;
  float volume;
  float pan;
  int mute;
  int solo;
} DawTrack;

typedef struct DawEngine DawEngine;

typedef struct {
  float *samples;
  int64_t start;
  int64_t len;
  float volume;
  float pan;
  int mute;
  int solo;
} DawTrackView;

typedef struct {
  int bpm;
  int armed;
  int playing;
  int recording;
  int rec_track;
  float drum_volume;
  float master_volume;
  uint16_t pattern[DAW_DRUMS];
  int track_count;
  DawTrackView track[DAW_MAX_TRACKS];
  char drum_name[DAW_DRUMS][DAW_DRUM_NAME_LEN];
  int pad_kit[DAW_DRUMS];
  int pad_sound[DAW_DRUMS];
  char kit_names[DAW_KITS][DAW_KIT_NAME_LEN];
  char sound_names[DAW_KITS][DAW_DRUMS][DAW_DRUM_NAME_LEN];
  float *rec_samples;
  int64_t rec_start;
  int64_t rec_len;
  int64_t playhead;
  int64_t song_frames;
  int audio_state;
  int instrument_count;
  char instrument_name[DAW_MAX_INSTR][DAW_DRUM_NAME_LEN];
  unsigned instrument_steps[DAW_MAX_INSTR];
  int pattern_index; /* 0..DAW_MAX_PATTERNS-1 active pattern */
  int pattern_count; /* how many pattern slots exist (always DAW_MAX) */
  int play_mode;     /* 0 = song, 1 = pattern */
  int midi_clip_count;
  DawMidiClipBox midi_clip[DAW_MAX_MIDI_CLIPS];
} DawSnapshot;

DawEngine *daw_engine_new(void);
void daw_engine_free(DawEngine *e);
void daw_engine_start(DawEngine *e);

/* Audio routing: enumerate PipeWire sinks/sources, pick a target, restart. */
int daw_engine_list_devices(int output, char names[][DAW_DEVICE_NAME_LEN],
                            char descs[][DAW_DEVICE_DESC_LEN], int max);
void daw_engine_set_output_node(DawEngine *e, const char *node_name);
void daw_engine_set_input_node(DawEngine *e, const char *node_name);
const char *daw_engine_output_node(DawEngine *e);
const char *daw_engine_input_node(DawEngine *e);
void daw_engine_set_latency(DawEngine *e, int frames);
int daw_engine_latency(DawEngine *e);
void daw_engine_restart_audio(DawEngine *e);

void daw_engine_set_bpm(DawEngine *e, int bpm);
void daw_engine_set_armed(DawEngine *e, int track);
void daw_engine_set_track_volume(DawEngine *e, int track, float volume);
void daw_engine_set_track_pan(DawEngine *e, int track, float pan);
void daw_engine_set_track_mute(DawEngine *e, int track, int mute);
void daw_engine_set_track_solo(DawEngine *e, int track, int solo);
void daw_engine_set_drum_volume(DawEngine *e, float volume);
void daw_engine_set_master_volume(DawEngine *e, float volume);
void daw_engine_set_step(DawEngine *e, int drum, int step, int on);
void daw_engine_clear_pattern(DawEngine *e);
void daw_engine_preview(DawEngine *e, int drum);

/* Kits: each sequencer pad references kit[sound] within a drum machine. */
int daw_engine_kit_count(void);
const char *daw_engine_kit_name(int kit);
int daw_engine_sound_count(int kit);
const char *daw_engine_sound_name(int kit, int sound);
int daw_engine_set_pad_source(DawEngine *e, int drum, int kit, int sound);
void daw_engine_pad_source(DawEngine *e, int drum, int *kit, int *sound);
int daw_engine_load_kit_wav(DawEngine *e, int kit, int sound,
                            const char *path, char *err, size_t errlen);
int daw_engine_reset_kits(DawEngine *e, char *err, size_t errlen);

int daw_engine_add_track(DawEngine *e);
int daw_engine_import_track_wav(DawEngine *e, int track, const char *path,
                                char *err, size_t errlen);
int daw_engine_load_drum_wav(DawEngine *e, int drum, const char *path,
                             char *err, size_t errlen);
int daw_engine_reset_drums(DawEngine *e, char *err, size_t errlen);

/* Clip editing: move, cut, paste, resize, slice. */
int daw_engine_move_clip(DawEngine *e, int track, int64_t new_start);
int daw_engine_cut_clip(DawEngine *e, int track);
/* Copy clip to clipboard without removing the original. */
int daw_engine_copy_clip(DawEngine *e, int track);
int daw_engine_paste_clip(DawEngine *e, int track, int64_t start);
/* Trim clip length (frames). new_len clamped to available samples. */
int daw_engine_resize_clip(DawEngine *e, int track, int64_t new_len);
/* Split/trim at frame: keep the right half starting at frame. */
int daw_engine_slice_clip(DawEngine *e, int track, int64_t frame);
/* Hard-delete the clip on a track (no clipboard). */
int daw_engine_delete_clip(DawEngine *e, int track);

/* Render the drum pattern as audio clips onto tracks. */
int daw_engine_paste_pattern_to_tracks(DawEngine *e);

/* Instruments: lightweight built-in 3-osc synth per slot (see standard above). */
int daw_engine_instrument_type_count(void);
const char *daw_engine_instrument_type_name(int type);
int daw_engine_instrument_count(DawEngine *e);
int daw_engine_add_instrument(DawEngine *e);
int daw_engine_add_instrument_type(DawEngine *e, int type);
int daw_engine_remove_instrument(DawEngine *e, int idx);
void daw_engine_instrument_name(DawEngine *e, int idx, char *out, size_t n);
void daw_engine_get_instrument(DawEngine *e, int idx, DawInstrument *out);
void daw_engine_set_instrument(DawEngine *e, int idx, const DawInstrument *in);
void daw_engine_set_instrument_step(DawEngine *e, int idx, int step, int on);
void daw_engine_preview_instrument(DawEngine *e, int idx);
/* Keyboard performance: hold a note at `note` (MIDI) until note_off. */
void daw_engine_note_on(DawEngine *e, int idx, int note);
void daw_engine_note_off(DawEngine *e, int idx);
/* Number of sounding voices on an instrument (polyphony check). */
int daw_engine_active_voices(DawEngine *e, int idx);

/* MIDI input (typing keyboard, future hardware). Velocity 1..127. */
void daw_engine_midi_note_on(DawEngine *e, int note, int velocity);
void daw_engine_midi_note_off(DawEngine *e, int note);
void daw_engine_set_active_channel(DawEngine *e, int kind, int index);
void daw_engine_active_channel(DawEngine *e, int *kind, int *index);

/* Pattern note lists (piano-roll data), one list per instrument slot. */
int daw_engine_pattern_note_count(DawEngine *e, int instr);
int daw_engine_pattern_note_get(DawEngine *e, int instr, int i, DawNote *out);
int daw_engine_pattern_note_add(DawEngine *e, int instr, const DawNote *n);
int daw_engine_pattern_note_remove(DawEngine *e, int instr, int i);
void daw_engine_pattern_clear_notes(DawEngine *e, int instr);
/* Quantize tick to grid: 0=off, 1=1/16 (120), 2=1/8 (240). */
uint32_t daw_engine_quantize_tick(uint32_t tick, int mode);

/* Playlist MIDI clips. */
int daw_engine_midi_clip_count(DawEngine *e);
int daw_engine_midi_clip_get(DawEngine *e, int i, DawMidiClip *out);
int daw_engine_midi_clip_add(DawEngine *e, const DawMidiClip *c);
int daw_engine_midi_clip_remove(DawEngine *e, int i);
void daw_engine_midi_clip_clear(DawEngine *e);

/* Multi-pattern bank (FL-style slots 1..DAW_MAX_PATTERNS). */
int daw_engine_pattern_count(void);
int daw_engine_cur_pattern(DawEngine *e);
int daw_engine_set_pattern(DawEngine *e, int idx); /* switch active slot */
int daw_engine_copy_pattern(DawEngine *e, int src, int dst);
int daw_engine_clear_pattern_slot(DawEngine *e, int idx);
/* Paste the active pattern to the playlist as ONE MIDI clip (all channels)
   at start_frame on track. Replaces any existing MIDI clip at that start. */
void daw_engine_refresh_midi_clips(DawEngine *e);
int daw_engine_paste_pattern_as_midi(DawEngine *e, int64_t start_frame,
                                     int track);
/* Play mode: 0 = SONG (playlist), 1 = PATTERN (loop current pattern). */
void daw_engine_set_play_mode(DawEngine *e, int mode);
int daw_engine_play_mode(DawEngine *e);
/* Remove MIDI clip by index; returns 0 on success. */
int daw_engine_delete_midi_clip(DawEngine *e, int idx);
/* Move MIDI clip to a new start (and optional track, -1 = keep). */
int daw_engine_move_midi_clip(DawEngine *e, int idx, int64_t new_start,
                              int new_track);

int daw_engine_record_start(DawEngine *e);
void daw_engine_play(DawEngine *e);
void daw_engine_pause(DawEngine *e);
void daw_engine_stop(DawEngine *e, int reset);
void daw_engine_seek(DawEngine *e, int64_t frame);

int daw_engine_is_playing(DawEngine *e);
int daw_engine_is_recording(DawEngine *e);
/* While on, the playhead does not loop (used during note recording). */
void daw_engine_set_note_record(DawEngine *e, int on);
int64_t daw_engine_playhead(DawEngine *e);
int64_t daw_engine_song_frames(DawEngine *e);
void daw_engine_snapshot(DawEngine *e, DawSnapshot *s);
void daw_engine_take_meters(DawEngine *e, float *input, float *output);

/* Undo / redo: snapshot of pattern bank, instruments, MIDI clips, BPM.
   Depth is DAW_UNDO_DEPTH. Return 1 on success, 0 if nothing to do. */
int daw_engine_can_undo(DawEngine *e);
int daw_engine_can_redo(DawEngine *e);
int daw_engine_undo(DawEngine *e);
int daw_engine_redo(DawEngine *e);

/* Loop region: when on, the playhead wraps from end_frame back to
   start_frame during playback (song and pattern modes). */
void daw_engine_set_loop(DawEngine *e, int on, int64_t start_frame,
                         int64_t end_frame);
void daw_engine_get_loop(DawEngine *e, int *on, int64_t *start_frame,
                         int64_t *end_frame);

/* Metronome: beat click mixed in live output only (never in WAV export). */
void daw_engine_set_metronome(DawEngine *e, int on);
int daw_engine_metronome(DawEngine *e);

/* Per-step velocity for instrument steps (1..127, default 127). */
void daw_engine_set_step_vel(DawEngine *e, int instr, int step, int vel);
int daw_engine_step_vel(DawEngine *e, int instr, int step);

int daw_engine_save(DawEngine *e, const char *path, char *err, size_t errlen);
int daw_engine_load(DawEngine *e, const char *path, char *err, size_t errlen);
int daw_engine_export_wav(DawEngine *e, const char *path, char *err,
                          size_t errlen);

#endif
