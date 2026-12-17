#include "engine.h"

#include <errno.h>
#include <math.h>
#include <pipewire/pipewire.h>
#include <pipewire/thread-loop.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/dict.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define HALF_PI 1.57079632679489661923f
#define MAX_START_FRAMES ((int64_t)DAW_RATE * 7200)
#define WAV_TAIL_FRAMES ((int64_t)DAW_RATE * 3 / 2)

typedef struct {
  float *samples;
  int64_t len;
  char name[DAW_DRUM_NAME_LEN];
} DrumPad;

typedef struct {
  const float *samples;
  int64_t pos;
  int64_t len;
  int active;
} DrumVoice;

typedef struct {
  char name[DAW_KIT_NAME_LEN];
  DrumPad pad[DAW_DRUMS];
  DrumVoice voice[DAW_DRUMS];
} DrumKit;

typedef struct {
  double phase[DAW_OSC];
  float env;
  int active;
  int gate;
  int64_t gate_left;
  int note; /* MIDI pitch for the current voice (set at trigger) */
  float vel_scale; /* 0..1 from MIDI velocity */
  uint32_t age;    /* allocation order for voice stealing */
} SynthVoice;

typedef struct {
  uint8_t on;      /* 1 = note-on, 0 = note-off */
  uint8_t note;
  uint8_t velocity;
  uint8_t pad;     /* drum pad when channel is drums, else 0 */
} DawMidiEv;

/* Compact snapshot for undo/redo of pattern bank, instruments, clips, BPM. */
typedef struct {
  int valid;
  int bpm;
  int cur_pattern;
  int instrument_count;
  int midi_clip_count;
  DawInstrument instr[DAW_MAX_INSTR];
  char instrument_names[DAW_MAX_INSTR][DAW_DRUM_NAME_LEN];
  uint16_t drum_pat[DAW_MAX_PATTERNS][DAW_DRUMS];
  unsigned instr_pat_steps[DAW_MAX_PATTERNS][DAW_MAX_INSTR];
  int pat_note_count[DAW_MAX_PATTERNS][DAW_MAX_INSTR];
  uint8_t step_vel[DAW_MAX_PATTERNS][DAW_MAX_INSTR][DAW_STEPS];
  DawNote *pat_notes; /* NULL or DAW_MAX_PATTERNS*DAW_MAX_INSTR*DAW_MAX_NOTES */
  DawMidiClip *clips; /* NULL or DAW_MAX_MIDI_CLIPS */
} UndoSnap;

typedef struct {
  double phase;
  float env;
  float freq;
  int active;
} MetroVoice;

typedef struct {
  DawEngine *engine;
  struct pw_thread_loop *loop;
  struct pw_context *context;
  struct pw_core *core;
  struct pw_stream *out;
  struct pw_stream *in;
  int started;
  int out_state;
  int in_state;
} PwRuntime;

struct DawEngine {
  pthread_mutex_t lock;
  _Atomic int playing;
  _Atomic int recording;
  _Atomic int note_recording; /* 1 = do not loop playhead */
  _Atomic int64_t playhead;
  _Atomic int audio_state;
  _Atomic float input_peak;
  _Atomic float output_peak;
  _Atomic unsigned preview_mask;
  _Atomic unsigned instr_preview;

  int bpm;
  int armed;
  int play_mode; /* 0 = song, 1 = pattern */
  /* Pattern bank: all slots; cur_pattern selects the active one. */
  int cur_pattern;
  uint16_t drum_pat[DAW_MAX_PATTERNS][DAW_DRUMS];
  unsigned instr_pat_steps[DAW_MAX_PATTERNS][DAW_MAX_INSTR];
  float drum_volume;
  float master_volume;
  int track_count;
  DawTrack track[DAW_MAX_TRACKS];

  float *rec_samples;
  int64_t rec_len;
  int64_t rec_cap;
  int64_t rec_start;
  int rec_track;

  DrumKit kits[DAW_KITS];
  int pad_kit[DAW_DRUMS];
  int pad_sound[DAW_DRUMS];
  int pad_last_step[DAW_DRUMS];
  int instrument_count;
  char instrument_names[DAW_MAX_INSTR][DAW_DRUM_NAME_LEN];
  DawInstrument instr[DAW_MAX_INSTR];
  SynthVoice instr_voices[DAW_MAX_INSTR][DAW_POLY];
  int instr_last_step[DAW_MAX_INSTR];
  uint32_t voice_age;

  /* MIDI / note-list state (control path; audio drains the ring under lock). */
  int active_kind; /* DawChannelKind */
  int active_index;
  DawNote pat_notes[DAW_MAX_PATTERNS][DAW_MAX_INSTR][DAW_MAX_NOTES];
  int pat_note_count[DAW_MAX_PATTERNS][DAW_MAX_INSTR];
  DawMidiClip midi_clips[DAW_MAX_MIDI_CLIPS];
  int midi_clip_count;
  _Atomic unsigned midi_ring_head; /* write index (UI) */
  _Atomic unsigned midi_ring_tail; /* read index (audio) */
  DawMidiEv midi_ring[DAW_MIDI_RING];
  _Atomic unsigned midi_ring_drops;

  char out_node[DAW_DEVICE_NAME_LEN];
  char in_node[DAW_DEVICE_NAME_LEN];
  int latency_frames;
  PwRuntime *pw;

  /* Loop region (song/pattern wrap). */
  int loop_on;
  int64_t loop_start;
  int64_t loop_end;

  /* Metronome click (live output only). */
  int metronome_on;
  MetroVoice metro;

  /* Per-step velocity for instrument steps (default 127). */
  uint8_t step_vel[DAW_MAX_PATTERNS][DAW_MAX_INSTR][DAW_STEPS];

  /* Undo / redo stacks. */
  UndoSnap undo_stack[DAW_UNDO_DEPTH];
  int undo_count;
  UndoSnap redo_stack[DAW_UNDO_DEPTH];
  int redo_count;
};

static void daw_engine_stop_audio(DawEngine *e);

static float clampf(float v, float lo, float hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

static inline float soft_limit(float v) {
  const float knee = 0.80f;
  float magnitude = fabsf(v);
  if (magnitude <= knee) return v;
  float over = (magnitude - knee) / (1.0f - knee);
  float shaped = knee + (1.0f - knee) * (over / (1.0f + over));
  return copysignf(shaped, v);
}

/* Flush denormals on the audio thread so decaying synth/reverb tails do not
   stall the CPU. Safe no-op on non-x86. */
static inline void dsp_flush_denormals(void) {
#if defined(__x86_64__) || defined(__i386__)
  unsigned int c;
  __asm__ volatile("stmxcsr %0" : "=m"(c));
  c |= 0x8040u; /* FTZ | DAZ */
  __asm__ volatile("ldmxcsr %0" ::"m"(c));
#endif
}

/* Unified velocity → amplitude scale (live, clips, steps all use this). */
static inline float vel_to_scale(int vel) {
  if (vel < 1) vel = 1;
  if (vel > 127) vel = 127;
  float vs = (float)vel / 127.0f;
  if (vs < 0.05f) vs = 0.05f;
  return vs;
}

/* ---------- Undo snapshots ---------- */

static void undo_snap_free(UndoSnap *s) {
  if (!s) return;
  free(s->pat_notes);
  free(s->clips);
  s->pat_notes = NULL;
  s->clips = NULL;
  s->valid = 0;
}

static void undo_snap_save(UndoSnap *s, DawEngine *e) {
  undo_snap_free(s);
  s->bpm = e->bpm;
  s->cur_pattern = e->cur_pattern;
  s->instrument_count = e->instrument_count;
  s->midi_clip_count = e->midi_clip_count;
  memcpy(s->instr, e->instr, sizeof(s->instr));
  memcpy(s->instrument_names, e->instrument_names, sizeof(s->instrument_names));
  memcpy(s->drum_pat, e->drum_pat, sizeof(s->drum_pat));
  memcpy(s->instr_pat_steps, e->instr_pat_steps, sizeof(s->instr_pat_steps));
  memcpy(s->pat_note_count, e->pat_note_count, sizeof(s->pat_note_count));
  memcpy(s->step_vel, e->step_vel, sizeof(s->step_vel));
  /* Only materialize the big arrays when they carry data. */
  int any_notes = 0;
  for (int p = 0; p < DAW_MAX_PATTERNS; p++)
    for (int i = 0; i < DAW_MAX_INSTR; i++)
      if (e->pat_note_count[p][i] > 0) any_notes = 1;
  if (any_notes) {
    s->pat_notes = malloc(sizeof(DawNote) * DAW_MAX_PATTERNS * DAW_MAX_INSTR *
                          DAW_MAX_NOTES);
    if (s->pat_notes)
      memcpy(s->pat_notes, e->pat_notes, sizeof(e->pat_notes));
  }
  if (e->midi_clip_count > 0) {
    s->clips = malloc(sizeof(DawMidiClip) * DAW_MAX_MIDI_CLIPS);
    if (s->clips) memcpy(s->clips, e->midi_clips, sizeof(e->midi_clips));
  }
  s->valid = 1;
}

static void undo_snap_restore(DawEngine *e, const UndoSnap *s) {
  e->bpm = s->bpm;
  e->cur_pattern = s->cur_pattern;
  e->instrument_count = s->instrument_count;
  e->midi_clip_count = s->midi_clip_count;
  memcpy(e->instr, s->instr, sizeof(e->instr));
  memcpy(e->instrument_names, s->instrument_names, sizeof(e->instrument_names));
  memcpy(e->drum_pat, s->drum_pat, sizeof(e->drum_pat));
  memcpy(e->instr_pat_steps, s->instr_pat_steps, sizeof(e->instr_pat_steps));
  memcpy(e->pat_note_count, s->pat_note_count, sizeof(e->pat_note_count));
  memcpy(e->step_vel, s->step_vel, sizeof(e->step_vel));
  if (s->pat_notes)
    memcpy(e->pat_notes, s->pat_notes, sizeof(e->pat_notes));
  else
    memset(e->pat_notes, 0, sizeof(e->pat_notes));
  if (s->clips)
    memcpy(e->midi_clips, s->clips, sizeof(e->midi_clips));
  else
    memset(e->midi_clips, 0, sizeof(e->midi_clips));
  /* Voice/step edge state must not leak across undo. */
  for (int i = 0; i < DAW_MAX_INSTR; i++) {
    e->instr_last_step[i] = -1;
    memset(e->instr_voices[i], 0, sizeof(e->instr_voices[i]));
  }
  for (int d = 0; d < DAW_DRUMS; d++) e->pad_last_step[d] = -1;
}

/* Capture pre-mutation state onto the undo stack (and clear redo).
   Caller must hold e->lock. */
static void undo_capture(DawEngine *e) {
  for (int i = 0; i < e->redo_count; i++) undo_snap_free(&e->redo_stack[i]);
  e->redo_count = 0;
  if (e->undo_count == DAW_UNDO_DEPTH) {
    undo_snap_free(&e->undo_stack[0]);
    memmove(&e->undo_stack[0], &e->undo_stack[1],
            sizeof(UndoSnap) * (DAW_UNDO_DEPTH - 1));
    e->undo_count--;
  }
  undo_snap_save(&e->undo_stack[e->undo_count], e);
  e->undo_count++;
}

#define SYNTH_ATTACK_INC (1.0f / (0.003f * (float)DAW_RATE))
#define SYNTH_RELEASE_COEF (0.9995f) /* ~280 ms tail at 48 kHz */
#define SYNTH_ENV_FLOOR 1.0e-3f

static inline float osc_sample(int wave, double phase) {
  switch (wave) {
  case 1: /* saw */
    return (float)(2.0 * phase - 1.0);
  case 2: /* square */
    return phase < 0.5 ? 1.0f : -1.0f;
  case 3: /* triangle */
    return (float)(4.0 * fabs(phase - 0.5) - 1.0);
  default: /* sine */
    return sinf((float)(6.283185307179586 * phase));
  }
}

static void synth_voice_trigger(SynthVoice *v, int64_t gate_frames,
                                int note) {
  if (!v->active) v->env = 0.0f;
  v->gate = 1;
  v->gate_left = gate_frames;
  v->note = note;
  v->active = 1;
}

/* Pick a free voice, or steal the oldest. */
static SynthVoice *poly_alloc(DawEngine *e, int idx) {
  SynthVoice *pool = e->instr_voices[idx];
  for (int i = 0; i < DAW_POLY; i++)
    if (!pool[i].active) return &pool[i];
  SynthVoice *best = &pool[0];
  for (int i = 1; i < DAW_POLY; i++)
    if (pool[i].age < best->age) best = &pool[i];
  return best;
}

static void poly_note_on(DawEngine *e, int idx, int note, int64_t gate_frames,
                         float vel) {
  if (idx < 0 || idx >= e->instrument_count) return;
  if (note < 0) note = 0;
  if (note > 127) note = 127;
  /* Retrigger same note on an existing voice (legato-friendly). */
  SynthVoice *pool = e->instr_voices[idx];
  for (int i = 0; i < DAW_POLY; i++) {
    if (pool[i].active && pool[i].note == note) {
      pool[i].vel_scale = vel;
      pool[i].age = ++e->voice_age;
      synth_voice_trigger(&pool[i], gate_frames, note);
      return;
    }
  }
  SynthVoice *v = poly_alloc(e, idx);
  v->vel_scale = vel;
  v->age = ++e->voice_age;
  synth_voice_trigger(v, gate_frames, note);
}

static void poly_note_off(DawEngine *e, int idx, int note) {
  if (idx < 0 || idx >= e->instrument_count) return;
  SynthVoice *pool = e->instr_voices[idx];
  for (int i = 0; i < DAW_POLY; i++) {
    if (pool[i].active && pool[i].note == note) pool[i].gate = 0;
  }
}

static void poly_all_off(DawEngine *e, int idx) {
  if (idx < 0 || idx >= DAW_MAX_INSTR) return;
  SynthVoice *pool = e->instr_voices[idx];
  for (int i = 0; i < DAW_POLY; i++) pool[i].gate = 0;
}

static void synth_trigger(DawEngine *e, int idx, int64_t gate_frames,
                          int note, int vel) {
  if (idx < 0 || idx >= e->instrument_count) return;
  poly_note_on(e, idx, note, gate_frames, vel_to_scale(vel));
}

static inline float synth_voice_render(const DawInstrument *ins,
                                       SynthVoice *v) {
  if (!v->active) return 0.0f;
  double base = 440.0 * pow(2.0, (v->note - 69) / 12.0);
  float sum = 0.0f;
  for (int o = 0; o < DAW_OSC; o++) {
    float lvl = ins->level[o];
    if (lvl <= 0.0f) continue;
    double f = base;
    if (ins->octave[o] > 0)
      f *= (double)(1 << ins->octave[o]);
    else if (ins->octave[o] < 0)
      f /= (double)(1 << -ins->octave[o]);
    sum += lvl * osc_sample(ins->wave[o], v->phase[o]);
    v->phase[o] += f / (double)DAW_RATE;
    if (v->phase[o] >= 1.0) v->phase[o] -= 1.0;
  }
  sum *= (1.0f / (float)DAW_OSC);
  if (v->gate) {
    v->env += SYNTH_ATTACK_INC;
    if (v->env > 1.0f) v->env = 1.0f;
    if (--v->gate_left <= 0) v->gate = 0;
  } else {
    v->env *= SYNTH_RELEASE_COEF;
    if (v->env < SYNTH_ENV_FLOOR) {
      v->env = 0.0f;
      v->active = 0;
    }
  }
  float vs = v->vel_scale > 0.0f ? v->vel_scale : 1.0f;
  return sum * v->env * vs;
}

static inline float instruments_render(DawEngine *e, int bpm, int64_t pos,
                                       int follow_steps) {
  /* follow_steps: 0=off, 1=step grid only (PAT), 2=MIDI clips only (SONG). */
  if (follow_steps == 1 && e->instrument_count > 0) {
    int64_t step_frames = ((int64_t)DAW_RATE * 60) / ((int64_t)bpm * 4);
    if (step_frames < 1) step_frames = 1;
    int step = (int)((pos / step_frames) % DAW_STEPS);
    /* Pattern loop length in ticks (one bar). */
    int64_t bar_ticks = DAW_PPQ * 4;
    double sec = (double)pos / (double)DAW_RATE;
    double tick_now = sec * (bpm > 0 ? (double)bpm : 120.0) / 60.0 * DAW_PPQ;
    double tick_prev =
        (double)(pos > 0 ? pos - 1 : 0) / (double)DAW_RATE *
        (bpm > 0 ? (double)bpm : 120.0) / 60.0 * DAW_PPQ;
    /* wrap ticks into the looping bar so notes retrigger each loop */
    tick_now = fmod(tick_now, (double)bar_ticks);
    tick_prev = fmod(tick_prev, (double)bar_ticks);
    if (tick_now < tick_prev) tick_prev = -1.0; /* loop wrap boundary */

    for (int i = 0; i < e->instrument_count; i++) {
      int ncount = e->pat_note_count[e->cur_pattern][i];
      /* Note lists AND step hits (same source mix as playlist clips). */
      for (int n = 0; n < ncount; n++) {
        const DawNote *dn = &e->pat_notes[e->cur_pattern][i][n];
        double nt = (double)dn->tick;
        if (nt > tick_prev && nt <= tick_now) {
          float vs = vel_to_scale(dn->velocity);
          int64_t gate =
              (int64_t)(dn->length ? dn->length : 1) * (DAW_PPQ / 4);
          double bpm_g = bpm > 0 ? (double)bpm : 120.0;
          int64_t gate_frames =
              (int64_t)((double)gate / DAW_PPQ * (60.0 / bpm_g) *
                        (double)DAW_RATE);
          if (gate_frames < 64) gate_frames = 64;
          poly_note_on(e, i, dn->note, gate_frames, vs);
        }
      }
      if (step != e->instr_last_step[i]) {
        if (e->instr_pat_steps[e->cur_pattern][i] & (1u << step)) {
          int sv = e->step_vel[e->cur_pattern][i][step];
          if (sv < 1) sv = 127;
          synth_trigger(e, i, step_frames * 7 / 8, e->instr[i].note, sv);
        }
      }
      e->instr_last_step[i] = step;
    }
  }
  if (follow_steps == 2) {
    for (int c = 0; c < e->midi_clip_count; c++) {
      const DawMidiClip *mc = &e->midi_clips[c];
      if (pos < mc->start_frame ||
          pos >= mc->start_frame + mc->len_frames)
        continue;
      int64_t rel = pos - mc->start_frame;
      double bpm_clip = bpm > 0 ? (double)bpm : 120.0;
      double tick_d = (double)rel / DAW_RATE * bpm_clip / 60.0 * DAW_PPQ;
      int64_t prev_rel = rel - 1;
      double prev_tick =
          prev_rel >= 0
              ? (double)prev_rel / DAW_RATE * bpm_clip / 60.0 * DAW_PPQ
              : -1.0;
      for (int n = 0; n < mc->note_count; n++) {
        const DawNote *dn = &mc->notes[n];
        if (!((double)dn->tick > prev_tick && (double)dn->tick <= tick_d))
          continue;
        if (dn->flags & DAW_NOTE_F_DRUM) {
          int pad = dn->flags & DAW_NOTE_F_CH_MASK;
          if (pad < 0 || pad >= DAW_DRUMS) continue;
          atomic_fetch_or_explicit(&e->preview_mask, 1u << pad,
                                   memory_order_relaxed);
          continue;
        }
        int idx;
        if (dn->flags & DAW_NOTE_F_CH_MASK)
          idx = dn->flags & DAW_NOTE_F_CH_MASK;
        else if (mc->instrument >= 0)
          idx = mc->instrument;
        else
          continue;
        if (idx < 0 || idx >= e->instrument_count) continue;
        float vs = vel_to_scale(dn->velocity);
        int64_t gate =
            (int64_t)(dn->length ? dn->length : 1) * (DAW_PPQ / 4);
        double bpm_g = bpm > 0 ? (double)bpm : 120.0;
        int64_t gate_frames =
            (int64_t)((double)gate / DAW_PPQ * (60.0 / bpm_g) * (double)DAW_RATE);
        if (gate_frames < 64) gate_frames = 64;
        /* Truncate gate at the clip end — never ring past [start, start+len). */
        int64_t remain = mc->start_frame + mc->len_frames - pos;
        if (remain > 0 && gate_frames > remain) gate_frames = remain;
        if (gate_frames < 1) gate_frames = 1;
        poly_note_on(e, idx, dn->note, gate_frames, vs);
      }
    }
  }
  float sample = 0.0f;
  for (int i = 0; i < e->instrument_count; i++) {
    for (int v = 0; v < DAW_POLY; v++)
      sample += synth_voice_render(&e->instr[i], &e->instr_voices[i][v]);
  }
  return sample;
}

static void trigger_instrument_previews(DawEngine *e) {
  unsigned mask =
      atomic_exchange_explicit(&e->instr_preview, 0, memory_order_relaxed);
  for (int i = 0; i < DAW_MAX_INSTR && i < e->instrument_count; i++)
    if (mask & (1u << i))
      synth_trigger(e, i, DAW_RATE / 4, e->instr[i].note, 127);
}

/* Drain SPSC MIDI ring into voices/pads. Called under e->lock on audio thread. */
static void drain_midi_ring(DawEngine *e) {
  unsigned tail = atomic_load_explicit(&e->midi_ring_tail, memory_order_relaxed);
  unsigned head = atomic_load_explicit(&e->midi_ring_head, memory_order_acquire);
  while (tail != head) {
    DawMidiEv ev = e->midi_ring[tail % DAW_MIDI_RING];
    tail++;
    if (e->active_kind == DAW_CH_DRUM) {
      int pad = e->active_index;
      if (pad >= 0 && pad < DAW_DRUMS) {
        if (ev.on) {
          atomic_fetch_or_explicit(&e->preview_mask, 1u << pad,
                                   memory_order_relaxed);
        }
      }
    } else {
      int idx = e->active_index;
      if (idx >= 0 && idx < e->instrument_count) {
        if (ev.on) {
          poly_note_on(e, idx, ev.note, (int64_t)DAW_RATE * 3600,
                       vel_to_scale(ev.velocity));
        } else {
          poly_note_off(e, idx, ev.note);
        }
      }
    }
  }
  atomic_store_explicit(&e->midi_ring_tail, tail, memory_order_release);
}

/* Generate a short placeholder drum tone for kits that lack a sample.
   `kind` 0=kick 1=snare 2=hat 3=clap 4=tom, `variant` shifts character. */
static float *synth_drum_tone(int kind, int variant, int64_t *out_len) {
  double rate = DAW_RATE;
  double len_sec = 0.18 + 0.06 * (double)(kind % 3);
  int64_t len = (int64_t)(len_sec * rate);
  if (len < 1) len = 1;
  float *s = calloc((size_t)len, sizeof(float));
  if (!s) return NULL;
  double f0[] = {60.0, 180.0, 7000.0, 900.0, 120.0};
  double f = f0[kind] + variant * 12.0;
  double decay = 1.0 / (0.09 + 0.05 * (double)kind + 0.02 * (double)variant);
  double noise_mix = (kind >= 2) ? 0.5 : 0.0;
  unsigned seed = (unsigned)(12345 + kind * 7 + variant);
  double phase = 0.0;
  for (int64_t i = 0; i < len; i++) {
    double t = (double)i / rate;
    double env = exp(-t * decay);
    double tone = sin(2.0 * 3.141592653589793 * f * t);
    if (kind == 0) {
      double sweep = sin(2.0 * 3.141592653589793 * (f * 0.5 + 40.0 * (1.0 - t / len_sec)) * t);
      tone = sweep * 0.7 + tone * 0.3;
    }
    double noise = 0.0;
    if (noise_mix > 0) {
      seed = seed * 1103515245u + 12345u;
      noise = ((double)(seed % 65536) / 32768.0 - 1.0);
    }
    double v = (tone * (1.0 - noise_mix) + noise * noise_mix) * env;
    if (kind == 1 && i > len * 0.5) v *= 0.3;
    s[i] = (float)clampf(v, -1.5f, 1.5f);
    phase += f / rate;
  }
  *out_len = len;
  return s;
}

static void peak_store(_Atomic float *dst, float value) {
  if (value > atomic_load_explicit(dst, memory_order_relaxed))
    atomic_store_explicit(dst, value, memory_order_relaxed);
}

static const char *const DEFAULT_KIT_NAMES[DAW_KITS] = {
    "Supra Kit 1", "Supra Kit 2", "Supra Kit 3", "Supra Kit 4",
    "Supra Kit 5"};
static const char *const DEFAULT_SOUND_NAMES[DAW_DRUMS] = {
    "KICK", "SNARE", "HAT", "CLAP", "TOM"};
static const char *const DEFAULT_DRUM_FILES[DAW_DRUMS] = {
    "808-kick.wav", "lm2-snare.wav", "cr78-hat.wav", "tr505-clap.wav",
    "mrk2-tom.wav"};

static void drums_init_all(DawEngine *e) {
  for (int k = 0; k < DAW_KITS; k++) {
    memset(&e->kits[k], 0, sizeof(e->kits[k]));
    snprintf(e->kits[k].name, DAW_KIT_NAME_LEN, "%s", DEFAULT_KIT_NAMES[k]);
    for (int d = 0; d < DAW_DRUMS; d++) {
      snprintf(e->kits[k].pad[d].name, DAW_DRUM_NAME_LEN, "%s",
               DEFAULT_SOUND_NAMES[d]);
      e->pad_kit[d] = 0;
      e->pad_sound[d] = d;
    }
  }
}

static void drums_free_all(DawEngine *e) {
  for (int k = 0; k < DAW_KITS; k++) {
    DrumKit *kit = &e->kits[k];
    for (int d = 0; d < DAW_DRUMS; d++) {
      free(kit->pad[d].samples);
      kit->pad[d].samples = NULL;
      kit->pad[d].len = 0;
    }
    memset(kit->voice, 0, sizeof(kit->voice));
  }
}

static DrumKit *pad_kit_ptr(DawEngine *e, int drum) {
  if (drum < 0 || drum >= DAW_DRUMS) return NULL;
  int k = e->pad_kit[drum];
  if (k < 0 || k >= DAW_KITS) return NULL;
  return &e->kits[k];
}

static void drum_trigger(DawEngine *e, int drum) {
  if (drum < 0 || drum >= DAW_DRUMS) return;
  DrumKit *k = pad_kit_ptr(e, drum);
  if (!k) return;
  int s = e->pad_sound[drum];
  if (s < 0 || s >= DAW_DRUMS) return;
  DrumPad *pad = &k->pad[s];
  if (!pad->samples || pad->len <= 0) return;
  DrumVoice *v = &k->voice[drum];
  v->samples = pad->samples;
  v->pos = 0;
  v->len = pad->len;
  v->active = 1;
}

static inline float drum_voice_next(DrumVoice *v) {
  if (!v->active || !v->samples || v->pos >= v->len) {
    v->active = 0;
    return 0.0f;
  }
  float out = v->samples[v->pos++];
  if (v->pos >= v->len) v->active = 0;
  return out;
}

static inline float drums_render_ctx(DrumKit kits[DAW_KITS],
                                     const int pad_kit[DAW_DRUMS],
                                     const int pad_sound[DAW_DRUMS],
                                     int pad_last_step[DAW_DRUMS],
                                     const uint16_t pattern[DAW_DRUMS],
                                     int bpm, int64_t pos, int follow_steps) {
  if (follow_steps) {
    int64_t step_frames = ((int64_t)DAW_RATE * 60) / ((int64_t)bpm * 4);
    if (step_frames < 1) step_frames = 1;
    int step = (int)((pos / step_frames) % DAW_STEPS);
    for (int d = 0; d < DAW_DRUMS; d++) {
      int k = pad_kit[d];
      int s = pad_sound[d];
      if (k < 0 || k >= DAW_KITS || s < 0 || s >= DAW_DRUMS) continue;
      DrumKit *kit = &kits[k];
      DrumPad *pad = &kit->pad[s];
      if (step != pad_last_step[d]) {
        if (pattern[d] & (1u << step)) {
          if (pad->samples && pad->len > 0) {
            DrumVoice *v = &kit->voice[d];
            v->samples = pad->samples;
            v->pos = 0;
            v->len = pad->len;
            v->active = 1;
          }
        }
        pad_last_step[d] = step;
      }
    }
  }
  float sample = 0.0f;
  for (int d = 0; d < DAW_DRUMS; d++) {
    int k = pad_kit[d];
    if (k < 0 || k >= DAW_KITS) continue;
    sample += drum_voice_next(&kits[k].voice[d]);
  }
  return sample;
}

static inline float drums_render(DawEngine *e, const uint16_t pattern[DAW_DRUMS],
                                 int bpm, int64_t pos, int follow_steps) {
  return drums_render_ctx(e->kits, e->pad_kit, e->pad_sound,
                          e->pad_last_step, pattern, bpm, pos, follow_steps);
}

static void trigger_previews(DawEngine *e) {
  unsigned mask =
      atomic_exchange_explicit(&e->preview_mask, 0, memory_order_relaxed);
  for (int d = 0; d < DAW_DRUMS; d++)
    if (mask & (1u << d)) drum_trigger(e, d);
}

static inline float track_sample(const DawTrack *t, int64_t pos) {
  if (t->len <= 0 || !t->samples) return 0.0f;
  int64_t rel = pos - t->start;
  if (rel < 0 || rel >= t->len) return 0.0f;
  return t->samples[rel];
}

static int64_t base_song_frames(int bpm) {
  if (bpm < 40) bpm = 40;
  return ((int64_t)DAW_RATE * 60 * 16) / bpm;
}

static int64_t song_frames_for_settings(int bpm, const DawTrack tracks[],
                                        int track_count) {
  int64_t end = base_song_frames(bpm);
  for (int t = 0; t < track_count; t++) {
    if (tracks[t].len <= 0) continue;
    int64_t clip_end = tracks[t].start + tracks[t].len;
    if (clip_end > end) end = clip_end;
  }
  return end;
}

static int64_t song_frames_locked(DawEngine *e) {
  int64_t end = song_frames_for_settings(e->bpm, e->track, e->track_count);
  if (atomic_load_explicit(&e->recording, memory_order_relaxed) &&
      e->rec_len > 0) {
    int64_t clip_end = e->rec_start + e->rec_len;
    if (clip_end > end) end = clip_end;
  }
  return end;
}

static void mix_track_sample(const DawTrack *tracks, int track_count,
                             float *pan_l, float *pan_r, int any_solo,
                             int64_t pos, float *left, float *right) {
  for (int t = 0; t < track_count; t++) {
    const DawTrack *tr = &tracks[t];
    if (tr->mute) continue;
    if (any_solo && !tr->solo) continue;
    float s = track_sample(tr, pos);
    if (s == 0.0f) continue;
    s *= tr->volume;
    *left += s * pan_l[t];
    *right += s * pan_r[t];
  }
}

static void on_out_process(void *data) {
  PwRuntime *rt = data;
  DawEngine *e = rt->engine;
  struct pw_buffer *b = pw_stream_dequeue_buffer(rt->out);
  if (!b) return;

  struct spa_buffer *buf = b->buffer;
  uint32_t stride = sizeof(float) * DAW_CHANNELS;
  uint32_t max_frames = 0;
  float *dst = NULL;
  if (buf->n_datas > 0 && buf->datas[0].data && buf->datas[0].chunk) {
    dst = buf->datas[0].data;
    max_frames = buf->datas[0].maxsize / stride;
  }
  uint32_t frames = b->requested ? b->requested : max_frames;
  if (frames > max_frames) frames = max_frames;

  float peak = 0.0f;
  if (!dst || frames == 0) {
    if (buf->n_datas > 0 && buf->datas[0].chunk) {
      buf->datas[0].chunk->offset = 0;
      buf->datas[0].chunk->stride = stride;
      buf->datas[0].chunk->size = 0;
    }
    pw_stream_queue_buffer(rt->out, b);
    return;
  }

  pthread_mutex_lock(&e->lock);
  dsp_flush_denormals();
  trigger_previews(e);
  trigger_instrument_previews(e);
  drain_midi_ring(e);
  int playing = atomic_load_explicit(&e->playing, memory_order_relaxed);
  int recording = atomic_load_explicit(&e->recording, memory_order_relaxed);
  int64_t pos = atomic_load_explicit(&e->playhead, memory_order_relaxed);

  float pan_l[DAW_MAX_TRACKS], pan_r[DAW_MAX_TRACKS];
  int any_solo = 0;
  for (int t = 0; t < e->track_count; t++)
    if (e->track[t].solo) any_solo = 1;
  for (int t = 0; t < e->track_count; t++) {
    float a = (clampf(e->track[t].pan, -1.0f, 1.0f) + 1.0f) * HALF_PI * 0.5f;
    pan_l[t] = cosf(a);
    pan_r[t] = sinf(a);
  }

  for (uint32_t i = 0; i < frames; i++) {
    int pattern_mode = e->play_mode == 1;
    /* PAT: only the step pattern loops. SONG: playlist audio + MIDI clips. */
    float ds = 0.0f;
    if (playing && pattern_mode)
      ds = drums_render(e, e->drum_pat[e->cur_pattern], e->bpm, pos, 1);
    else if (playing && !pattern_mode)
      ds = drums_render(e, e->drum_pat[e->cur_pattern], e->bpm, pos, 0);
    float left = 0.0f;
    float right = 0.0f;
    if (playing && !pattern_mode) {
      for (int t = 0; t < e->track_count; t++) {
        const DawTrack *tr = &e->track[t];
        if (tr->mute) continue;
        if (any_solo && !tr->solo) continue;
        if (recording && t == e->rec_track) continue;
        float s = track_sample(tr, pos);
        if (s == 0.0f) continue;
        s *= tr->volume;
        left += s * pan_l[t];
        right += s * pan_r[t];
      }
    }
    left += ds * e->drum_volume;
    right += ds * e->drum_volume;
    /* Steps free-run only in PAT mode; SONG plays MIDI clips instead. */
    float is = instruments_render(e, e->bpm, pos,
                                  playing && pattern_mode ? 1 : 0);
    if (playing && !pattern_mode)
      is += instruments_render(e, e->bpm, pos, 2); /* 2 = clips only */
    left += is;
    right += is;
    /* Metronome click (live only — never mixed into WAV export). */
    if (e->metronome_on && playing) {
      int bpm_m = e->bpm > 0 ? e->bpm : 120;
      int64_t beat_frames = ((int64_t)DAW_RATE * 60) / bpm_m;
      if (beat_frames < 1) beat_frames = 1;
      int64_t pos_in_beat = pos % beat_frames;
      if (pos_in_beat == 0) {
        int beat_num = (int)((pos / beat_frames) % 4);
        e->metro.freq = (beat_num == 0) ? 1600.0f : 1000.0f;
        e->metro.phase = 0.0;
        e->metro.env = 0.55f;
        e->metro.active = 1;
      }
      if (e->metro.active) {
        float click =
            sinf((float)(6.283185307179586 * e->metro.phase)) * e->metro.env;
        e->metro.phase += (double)e->metro.freq / (double)DAW_RATE;
        if (e->metro.phase >= 1.0) e->metro.phase -= 1.0;
        e->metro.env *= 0.995f;
        if (e->metro.env < 0.001f) e->metro.active = 0;
        left += click;
        right += click;
      }
    }
    left = soft_limit(left * e->master_volume);
    right = soft_limit(right * e->master_volume);
    dst[i * 2] = left;
    dst[i * 2 + 1] = right;
    float ap = fabsf(left);
    if (ap > peak) peak = ap;
    ap = fabsf(right);
    if (ap > peak) peak = ap;
    if (playing) pos++;
  }

  if (playing && !recording &&
      !atomic_load_explicit(&e->note_recording, memory_order_relaxed)) {
    /* Loop region wraps first (overrides song-end wrap). */
    if (e->loop_on && e->loop_end > e->loop_start && pos >= e->loop_end) {
      int64_t span = e->loop_end - e->loop_start;
      if (span > 0) {
        int64_t over = pos - e->loop_end;
        pos = e->loop_start + (over % span);
      } else {
        pos = e->loop_start;
      }
      for (int _d = 0; _d < DAW_DRUMS; _d++) e->pad_last_step[_d] = -1;
      for (int _i = 0; _i < DAW_MAX_INSTR; _i++)
        e->instr_last_step[_i] = -1;
    } else {
      int64_t end;
      if (e->play_mode == 1) {
        /* Pattern mode: loop one bar (16 steps). */
        int64_t step_frames = ((int64_t)DAW_RATE * 60) / ((int64_t)e->bpm * 4);
        if (step_frames < 1) step_frames = 1;
        end = step_frames * DAW_STEPS;
        if (end < 1) end = 1;
      } else {
        end = song_frames_locked(e);
      }
      if (end > 0 && pos >= end) {
        pos = 0;
        for (int _d = 0; _d < DAW_DRUMS; _d++) e->pad_last_step[_d] = -1;
        for (int _i = 0; _i < DAW_MAX_INSTR; _i++)
          e->instr_last_step[_i] = -1;
      }
    }
  }
  atomic_store_explicit(&e->playhead, pos, memory_order_relaxed);
  pthread_mutex_unlock(&e->lock);

  peak_store(&e->output_peak, peak);
  buf->datas[0].chunk->offset = 0;
  buf->datas[0].chunk->stride = stride;
  buf->datas[0].chunk->size = frames * stride;
  pw_stream_queue_buffer(rt->out, b);
}

static void on_in_process(void *data) {
  PwRuntime *rt = data;
  DawEngine *e = rt->engine;
  struct pw_buffer *b = pw_stream_dequeue_buffer(rt->in);
  if (!b) return;

  struct spa_buffer *buf = b->buffer;
  uint32_t stride = sizeof(float) * DAW_CHANNELS;
  float *src = NULL;
  uint32_t offset = 0;
  uint32_t size = 0;
  if (buf->n_datas > 0 && buf->datas[0].data && buf->datas[0].chunk) {
    src = buf->datas[0].data;
    offset = buf->datas[0].chunk->offset;
    size = buf->datas[0].chunk->size;
  }
  if (!src || size < stride) {
    pw_stream_queue_buffer(rt->in, b);
    return;
  }
  uint32_t frames = size / stride;
  float *samples = (float *)((uint8_t *)src + offset);
  float peak = 0.0f;
  if (atomic_load_explicit(&e->recording, memory_order_relaxed)) {
    pthread_mutex_lock(&e->lock);
    if (atomic_load_explicit(&e->recording, memory_order_relaxed) &&
        e->rec_samples) {
      for (uint32_t i = 0; i < frames; i++) {
        float left = samples[i * 2];
        float right = samples[i * 2 + 1];
        float al = fabsf(left);
        float ar = fabsf(right);
        float p = al > ar ? al : ar;
        if (p > peak) peak = p;
        if (e->rec_len < e->rec_cap) {
          e->rec_samples[e->rec_len] = (left + right) * 0.5f;
          e->rec_len++;
        }
      }
    }
    pthread_mutex_unlock(&e->lock);
  } else {
    for (uint32_t i = 0; i < frames; i++) {
      float al = fabsf(samples[i * 2]);
      float ar = fabsf(samples[i * 2 + 1]);
      float p = al > ar ? al : ar;
      if (p > peak) peak = p;
    }
  }
  peak_store(&e->input_peak, peak);
  pw_stream_queue_buffer(rt->in, b);
}

static void report_stream_error(const char *stream, const char *error) {
  if (error)
    fprintf(stderr, "supra-daw: %s error: %s\n", stream, error);
  else
    fprintf(stderr, "supra-daw: %s error\n", stream);
}

static void on_out_state(void *data, enum pw_stream_state old,
                         enum pw_stream_state state, const char *error) {
  (void)old;
  PwRuntime *rt = data;
  rt->out_state = state;
  if (state == PW_STREAM_STATE_ERROR) {
    report_stream_error("playback", error);
    atomic_store_explicit(&rt->engine->audio_state, 2, memory_order_relaxed);
  }
}

static void on_in_state(void *data, enum pw_stream_state old,
                        enum pw_stream_state state, const char *error) {
  (void)old;
  PwRuntime *rt = data;
  rt->in_state = state;
  if (state == PW_STREAM_STATE_ERROR) report_stream_error("capture", error);
}

static int connect_stream(struct pw_stream *stream, enum pw_direction direction) {
  uint8_t pod_buffer[1024];
  struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod_buffer, sizeof(pod_buffer));
  struct spa_audio_info_raw info;
  memset(&info, 0, sizeof(info));
  info.format = SPA_AUDIO_FORMAT_F32;
  info.rate = DAW_RATE;
  info.channels = DAW_CHANNELS;
  info.position[0] = SPA_AUDIO_CHANNEL_FL;
  info.position[1] = SPA_AUDIO_CHANNEL_FR;
  const struct spa_pod *params[1];
  params[0] = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info);
  return pw_stream_connect(stream, direction, PW_ID_ANY,
                           PW_STREAM_FLAG_AUTOCONNECT |
                               PW_STREAM_FLAG_MAP_BUFFERS |
                               PW_STREAM_FLAG_RT_PROCESS,
                           params, 1);
}

static int audio_setup(PwRuntime *rt) {
  DawEngine *e = rt->engine;
  rt->loop = pw_thread_loop_new("supra-daw", NULL);
  if (!rt->loop) return -1;
  rt->context = pw_context_new(pw_thread_loop_get_loop(rt->loop), NULL, 0);
  if (!rt->context) return -1;
  rt->core = pw_context_connect(rt->context, NULL, 0);
  if (!rt->core) return -1;

  static const struct pw_stream_events out_events = {
      .version = PW_VERSION_STREAM_EVENTS,
      .state_changed = on_out_state,
      .process = on_out_process,
  };
  static const struct pw_stream_events in_events = {
      .version = PW_VERSION_STREAM_EVENTS,
      .state_changed = on_in_state,
      .process = on_in_process,
  };

  struct pw_properties *out_props = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
      PW_KEY_MEDIA_ROLE, "Production", PW_KEY_NODE_NAME, "supra-daw-out",
      PW_KEY_NODE_DESCRIPTION, "Supra DAW", PW_KEY_NODE_ALWAYS_PROCESS, "true",
      PW_KEY_APP_NAME, "Supra DAW", NULL);
  struct pw_properties *in_props = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
      PW_KEY_MEDIA_ROLE, "Production", PW_KEY_NODE_NAME, "supra-daw-in",
      PW_KEY_NODE_ALWAYS_PROCESS, "true", PW_KEY_APP_NAME, "Supra DAW", NULL);
  char out_node[DAW_DEVICE_NAME_LEN];
  char in_node[DAW_DEVICE_NAME_LEN];
  int latency_frames;
  pthread_mutex_lock(&e->lock);
  snprintf(out_node, sizeof(out_node), "%s", e->out_node);
  snprintf(in_node, sizeof(in_node), "%s", e->in_node);
  latency_frames = e->latency_frames;
  pthread_mutex_unlock(&e->lock);
  if (out_node[0])
    pw_properties_set(out_props, PW_KEY_TARGET_OBJECT, out_node);
  if (in_node[0])
    pw_properties_set(in_props, PW_KEY_TARGET_OBJECT, in_node);
  if (latency_frames > 0) {
    char latency[32];
    snprintf(latency, sizeof(latency), "%d/48000", latency_frames);
    pw_properties_set(out_props, PW_KEY_NODE_LATENCY, latency);
  }

  struct pw_loop *ploop = pw_thread_loop_get_loop(rt->loop);
  if (pw_thread_loop_start(rt->loop) != 0) return -1;
  rt->started = 1;

  pw_thread_loop_lock(rt->loop);
  rt->out = pw_stream_new_simple(ploop, "supra-daw-playback", out_props,
                                 &out_events, rt);
  rt->in = pw_stream_new_simple(ploop, "supra-daw-capture", in_props,
                                &in_events, rt);
  int ok = rt->out && rt->in &&
           connect_stream(rt->out, PW_DIRECTION_OUTPUT) >= 0 &&
           connect_stream(rt->in, PW_DIRECTION_INPUT) >= 0;
  pw_thread_loop_unlock(rt->loop);
  return ok ? 0 : -1;
}

DawEngine *daw_engine_new(void) {
  DawEngine *e = calloc(1, sizeof(*e));
  if (!e) return NULL;
  pthread_mutex_init(&e->lock, NULL);
  atomic_init(&e->playing, 0);
  atomic_init(&e->recording, 0);
  atomic_init(&e->note_recording, 0);
  atomic_init(&e->playhead, 0);
  atomic_init(&e->audio_state, 0);
  atomic_init(&e->input_peak, 0.0f);
  atomic_init(&e->output_peak, 0.0f);
  atomic_init(&e->preview_mask, 0);
  atomic_init(&e->instr_preview, 0);
  atomic_init(&e->midi_ring_head, 0);
  atomic_init(&e->midi_ring_tail, 0);
  atomic_init(&e->midi_ring_drops, 0);
  e->active_kind = DAW_CH_INSTRUMENT;
  e->active_index = -1;
  e->bpm = 120;
  e->armed = 0;
  e->drum_volume = 0.85f;
  e->master_volume = 0.85f;
  e->track_count = DAW_INITIAL_TRACKS;
  e->cur_pattern = 0;
  e->drum_pat[0][0] = (1u << 0) | (1u << 8);
  e->drum_pat[0][1] = (1u << 4) | (1u << 12);
  e->drum_pat[0][2] = 0x5555;
  for (int t = 0; t < DAW_MAX_TRACKS; t++) {
    e->track[t].volume = 0.8f;
    e->track[t].pan = 0.0f;
  }
  memset(e->step_vel, 127, sizeof(e->step_vel));
  drums_init_all(e);
  for (int d = 0; d < DAW_DRUMS; d++) {
    e->pad_kit[d] = 0;
    e->pad_sound[d] = d;
    e->pad_last_step[d] = -1;
  }
  daw_engine_reset_kits(e, NULL, 0);
  return e;
}

void daw_engine_free(DawEngine *e) {
  if (!e) return;
  daw_engine_stop_audio(e);
  for (int t = 0; t < DAW_MAX_TRACKS; t++) free(e->track[t].samples);
  drums_free_all(e);
  free(e->rec_samples);
  for (int i = 0; i < e->undo_count; i++) undo_snap_free(&e->undo_stack[i]);
  for (int i = 0; i < e->redo_count; i++) undo_snap_free(&e->redo_stack[i]);
  pthread_mutex_destroy(&e->lock);
  free(e);
}

static void audio_teardown(PwRuntime *rt) {
  if (rt->loop && rt->started) pw_thread_loop_stop(rt->loop);
  if (rt->out) pw_stream_destroy(rt->out);
  if (rt->in) pw_stream_destroy(rt->in);
  if (rt->core) pw_core_disconnect(rt->core);
  if (rt->context) pw_context_destroy(rt->context);
  if (rt->loop) pw_thread_loop_destroy(rt->loop);
  free(rt);
}

void daw_engine_start(DawEngine *e) {
  if (!e || e->pw) return;
  static int pw_ready;
  if (!pw_ready) {
    pw_init(NULL, NULL);
    pw_ready = 1;
  }
  PwRuntime *rt = calloc(1, sizeof(*rt));
  if (!rt) {
    atomic_store_explicit(&e->audio_state, 2, memory_order_relaxed);
    return;
  }
  rt->engine = e;
  if (audio_setup(rt) != 0) {
    audio_teardown(rt);
    atomic_store_explicit(&e->audio_state, 2, memory_order_relaxed);
    return;
  }
  e->pw = rt;
  atomic_store_explicit(&e->audio_state, 1, memory_order_relaxed);
}

static void daw_engine_stop_audio(DawEngine *e) {
  if (!e || !e->pw) return;
  PwRuntime *rt = e->pw;
  e->pw = NULL;
  audio_teardown(rt);
  atomic_store_explicit(&e->audio_state, 0, memory_order_relaxed);
}

void daw_engine_restart_audio(DawEngine *e) {
  if (!e) return;
  daw_engine_stop_audio(e);
  daw_engine_start(e);
}

void daw_engine_set_output_node(DawEngine *e, const char *node_name) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  snprintf(e->out_node, sizeof(e->out_node), "%s", node_name ? node_name : "");
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_input_node(DawEngine *e, const char *node_name) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  snprintf(e->in_node, sizeof(e->in_node), "%s", node_name ? node_name : "");
  pthread_mutex_unlock(&e->lock);
}

const char *daw_engine_output_node(DawEngine *e) {
  return e ? e->out_node : "";
}

const char *daw_engine_input_node(DawEngine *e) {
  return e ? e->in_node : "";
}

void daw_engine_set_latency(DawEngine *e, int frames) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  e->latency_frames = frames > 0 ? frames : 0;
  pthread_mutex_unlock(&e->lock);
}

int daw_engine_latency(DawEngine *e) { return e ? e->latency_frames : 0; }

typedef struct {
  struct pw_main_loop *loop;
  int output;
  char (*names)[DAW_DEVICE_NAME_LEN];
  char (*descs)[DAW_DEVICE_DESC_LEN];
  int max;
  int count;
  int seq;
} DevEnum;

static void dev_global(void *data, uint32_t id, uint32_t permissions,
                       const char *type, uint32_t version,
                       const struct spa_dict *props) {
  (void)id;
  (void)permissions;
  (void)type;
  (void)version;
  DevEnum *de = data;
  if (!props) return;
  const char *mc = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
  if (!mc) return;
  const char *want = de->output ? "Audio/Sink" : "Audio/Source";
  if (strcmp(mc, want) != 0) return;
  if (de->count >= de->max) return;
  const char *nm = spa_dict_lookup(props, PW_KEY_NODE_NAME);
  if (!nm || !nm[0]) return;
  const char *ds = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION);
  snprintf(de->names[de->count], DAW_DEVICE_NAME_LEN, "%s", nm);
  snprintf(de->descs[de->count], DAW_DEVICE_DESC_LEN, "%s",
           (ds && ds[0]) ? ds : nm);
  de->count++;
}

static const struct pw_registry_events dev_reg_events = {
    PW_VERSION_REGISTRY_EVENTS, .global = dev_global};

static void dev_core_done(void *data, uint32_t id, int seq) {
  DevEnum *de = data;
  if (id == PW_ID_CORE && seq == de->seq) pw_main_loop_quit(de->loop);
}

static const struct pw_core_events dev_core_events = {
    PW_VERSION_CORE_EVENTS, .done = dev_core_done};

static void dev_timeout(void *data, uint64_t expirations) {
  (void)expirations;
  DevEnum *de = data;
  pw_main_loop_quit(de->loop);
}

int daw_engine_list_devices(int output, char names[][DAW_DEVICE_NAME_LEN],
                            char descs[][DAW_DEVICE_DESC_LEN], int max) {
  if (max <= 0 || !names || !descs) return 0;
  pw_init(NULL, NULL);
  struct pw_main_loop *loop = pw_main_loop_new(NULL);
  if (!loop) return 0;
  struct pw_loop *ploop = pw_main_loop_get_loop(loop);
  struct pw_context *ctx = pw_context_new(ploop, NULL, 0);
  if (!ctx) {
    pw_main_loop_destroy(loop);
    return 0;
  }
  struct pw_core *core = pw_context_connect(ctx, NULL, 0);
  if (!core) {
    pw_context_destroy(ctx);
    pw_main_loop_destroy(loop);
    return 0;
  }

  DevEnum de;
  memset(&de, 0, sizeof(de));
  de.loop = loop;
  de.output = output;
  de.names = names;
  de.descs = descs;
  de.max = max;

  struct spa_hook core_hook;
  pw_core_add_listener(core, &core_hook, &dev_core_events, &de);

  struct pw_registry *reg = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
  struct spa_hook reg_hook;
  if (reg) pw_registry_add_listener(reg, &reg_hook, &dev_reg_events, &de);

  de.seq = pw_core_sync(core, PW_ID_CORE, 0);

  struct spa_source *timer = pw_loop_add_timer(ploop, dev_timeout, &de);
  if (timer) {
    struct timespec value = {0, 200 * 1000 * 1000};
    pw_loop_update_timer(ploop, timer, &value, NULL, false);
  }

  pw_main_loop_run(loop);

  if (timer) pw_loop_destroy_source(ploop, timer);
  pw_core_disconnect(core);
  pw_context_destroy(ctx);
  pw_main_loop_destroy(loop);
  return de.count;
}

void daw_engine_set_bpm(DawEngine *e, int bpm) {
  if (!e) return;
  bpm = bpm < 40 ? 40 : (bpm > 240 ? 240 : bpm);
  pthread_mutex_lock(&e->lock);
  if (e->bpm != bpm) undo_capture(e);
  e->bpm = bpm;
  for (int d = 0; d < DAW_DRUMS; d++) e->pad_last_step[d] = -1;
  pthread_mutex_unlock(&e->lock);
  /* Clip len_frames is one bar at project BPM — recompute on tempo change. */
  daw_engine_refresh_midi_clips(e);
}

void daw_engine_set_armed(DawEngine *e, int track) {
  pthread_mutex_lock(&e->lock);
  if (!atomic_load_explicit(&e->recording, memory_order_relaxed))
    e->armed = (track >= 0 && track < e->track_count) ? track : -1;
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_track_volume(DawEngine *e, int track, float volume) {
  if (track < 0 || track >= DAW_MAX_TRACKS) return;
  pthread_mutex_lock(&e->lock);
  if (track < e->track_count)
    e->track[track].volume = clampf(volume, 0.0f, 1.5f);
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_track_pan(DawEngine *e, int track, float pan) {
  if (track < 0 || track >= DAW_MAX_TRACKS) return;
  pthread_mutex_lock(&e->lock);
  if (track < e->track_count) e->track[track].pan = clampf(pan, -1.0f, 1.0f);
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_track_mute(DawEngine *e, int track, int mute) {
  if (track < 0 || track >= DAW_MAX_TRACKS) return;
  pthread_mutex_lock(&e->lock);
  if (track < e->track_count) e->track[track].mute = !!mute;
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_track_solo(DawEngine *e, int track, int solo) {
  if (track < 0 || track >= DAW_MAX_TRACKS) return;
  pthread_mutex_lock(&e->lock);
  if (track < e->track_count) e->track[track].solo = !!solo;
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_drum_volume(DawEngine *e, float volume) {
  pthread_mutex_lock(&e->lock);
  e->drum_volume = clampf(volume, 0.0f, 1.5f);
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_master_volume(DawEngine *e, float volume) {
  pthread_mutex_lock(&e->lock);
  e->master_volume = clampf(volume, 0.0f, 1.5f);
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_step(DawEngine *e, int drum, int step, int on) {
  if (!e || drum < 0 || drum >= DAW_DRUMS || step < 0 || step >= DAW_STEPS)
    return;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  if (on)
    e->drum_pat[e->cur_pattern][drum] |= (uint16_t)(1u << step);
  else
    e->drum_pat[e->cur_pattern][drum] &= (uint16_t)~(1u << step);
  pthread_mutex_unlock(&e->lock);

  daw_engine_refresh_midi_clips(e);
}

void daw_engine_clear_pattern(DawEngine *e) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  memset(e->drum_pat[e->cur_pattern], 0, sizeof(e->drum_pat[0]));
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
}

void daw_engine_preview(DawEngine *e, int drum) {
  if (drum < 0 || drum >= DAW_DRUMS) return;
  atomic_fetch_or_explicit(&e->preview_mask, 1u << drum, memory_order_relaxed);
}

static DawTrack clip_clipboard;
static int clip_clipboard_has = 0;

static int drum_path(char *out, size_t outlen, const char *dir,
                     const char *name);
static void basename_no_ext(const char *path, char *out, size_t outlen);
static int load_wav_mono(const char *path, int64_t max_frames, float **out,
                         int64_t *out_len, char *err, size_t errlen);

int daw_engine_kit_count(void) { return DAW_KITS; }

const char *daw_engine_kit_name(int kit) {
  if (kit < 0 || kit >= DAW_KITS) return "";
  return DEFAULT_KIT_NAMES[kit];
}

int daw_engine_sound_count(int kit) {
  (void)kit;
  return DAW_DRUMS;
}

const char *daw_engine_sound_name(int kit, int sound) {
  if (kit < 0 || kit >= DAW_KITS) return "";
  if (sound < 0 || sound >= DAW_DRUMS) return "";
  return DEFAULT_SOUND_NAMES[sound];
}

int daw_engine_set_pad_source(DawEngine *e, int drum, int kit, int sound) {
  if (drum < 0 || drum >= DAW_DRUMS) return -1;
  if (kit < 0 || kit >= DAW_KITS) return -1;
  if (sound < 0 || sound >= DAW_DRUMS) return -1;
  pthread_mutex_lock(&e->lock);
  e->pad_kit[drum] = kit;
  e->pad_sound[drum] = sound;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

void daw_engine_pad_source(DawEngine *e, int drum, int *kit, int *sound) {
  if (kit) *kit = 0;
  if (sound) *sound = 0;
  if (drum < 0 || drum >= DAW_DRUMS) return;
  pthread_mutex_lock(&e->lock);
  if (kit) *kit = e->pad_kit[drum];
  if (sound) *sound = e->pad_sound[drum];
  pthread_mutex_unlock(&e->lock);
}

static void set_error(char *err, size_t errlen, const char *message);

static int kit_load_sample(DawEngine *e, int kit, int sound, const char *path,
                           char *err, size_t errlen) {
  if (kit < 0 || kit >= DAW_KITS) {
    set_error(err, errlen, "Invalid kit");
    return -1;
  }
  if (sound < 0 || sound >= DAW_DRUMS) {
    set_error(err, errlen, "Invalid sound");
    return -1;
  }
  float *samples = NULL;
  int64_t len = 0;
  if (load_wav_mono(path, DAW_MAX_DRUM_FRAMES, &samples, &len, err, errlen) < 0)
    return -1;
  pthread_mutex_lock(&e->lock);
  DrumKit *k = &e->kits[kit];
  float *old = k->pad[sound].samples;
  free(old);
  k->pad[sound].samples = samples;
  k->pad[sound].len = len;
  char name[DAW_DRUM_NAME_LEN];
  basename_no_ext(path, name, sizeof(name));
  snprintf(k->pad[sound].name, DAW_DRUM_NAME_LEN, "%s", name);
  /* Voices are indexed by drum row, not sound slot: clear every voice in
     this kit still pointing at the freed buffer. */
  for (int d = 0; d < DAW_DRUMS; d++)
    if (k->voice[d].samples == old)
      memset(&k->voice[d], 0, sizeof(k->voice[d]));
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_load_kit_wav(DawEngine *e, int kit, int sound, const char *path,
                            char *err, size_t errlen) {
  return kit_load_sample(e, kit, sound, path, err, errlen);
}

int daw_engine_reset_kits(DawEngine *e, char *err, size_t errlen) {
  const char *env = getenv("SUPRA_DAW_DRUMS");
  const char *home = getenv("HOME");
  char home_dir[1024] = "";
  if (home && *home)
    snprintf(home_dir, sizeof(home_dir), "%s/.local/share/supra-daw/drums",
             home);
  const char *dirs[4];
  int dir_count = 0;
  if (env && *env) dirs[dir_count++] = env;
  if (home_dir[0]) dirs[dir_count++] = home_dir;
  dirs[dir_count++] = "samples";
  dirs[dir_count++] = "./samples";

  int loaded = 0;
  char last_error[DAW_ERR_LEN] = "";
  for (int d = 0; d < DAW_DRUMS; d++) {
    int ok = 0;
    for (int i = 0; i < dir_count && !ok; i++) {
      char path[1200];
      if (drum_path(path, sizeof(path), dirs[i], DEFAULT_DRUM_FILES[d]) < 0)
        continue;
      if (access(path, R_OK) != 0) continue;
      if (kit_load_sample(e, 0, d, path, last_error, sizeof(last_error)) == 0) {
        loaded++;
        ok = 1;
      }
    }
    if (!ok)
      snprintf(last_error, sizeof(last_error), "Missing factory sample %s",
               DEFAULT_DRUM_FILES[d]);
  }

  /* Synthesize placeholder tones for kits 1..4 so every pad has a sound. */
  for (int k = 1; k < DAW_KITS; k++) {
    for (int d = 0; d < DAW_DRUMS; d++) {
      DrumKit *kit = &e->kits[k];
      if (kit->pad[d].samples) continue;
      int64_t len = 0;
      float *tone = synth_drum_tone(d, k, &len);
      if (tone) {
        pthread_mutex_lock(&e->lock);
        free(kit->pad[d].samples);
        kit->pad[d].samples = tone;
        kit->pad[d].len = len;
        pthread_mutex_unlock(&e->lock);
      }
    }
  }

  for (int d = 0; d < DAW_DRUMS; d++) e->pad_last_step[d] = -1;
  if (loaded != DAW_DRUMS) {
    set_error(err, errlen, last_error[0] ? last_error
                                         : "Factory drum samples not found");
    return -1;
  }
  return 0;
}

int daw_engine_move_clip(DawEngine *e, int track, int64_t new_start) {
  if (track < 0 || track >= DAW_MAX_TRACKS) return -1;
  if (new_start < 0 || new_start > MAX_START_FRAMES) return -1;
  pthread_mutex_lock(&e->lock);
  if (track >= e->track_count) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  e->track[track].start = new_start;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_cut_clip(DawEngine *e, int track) {
  if (track < 0 || track >= DAW_MAX_TRACKS) return -1;
  pthread_mutex_lock(&e->lock);
  if (track >= e->track_count || e->track[track].len <= 0 ||
      !e->track[track].samples) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  free(clip_clipboard.samples);
  clip_clipboard = e->track[track];
  clip_clipboard.cap = clip_clipboard.len;
  float *copy =
      malloc((size_t)clip_clipboard.len * sizeof(float));
  if (copy) {
    memcpy(copy, clip_clipboard.samples,
           (size_t)clip_clipboard.len * sizeof(float));
    clip_clipboard.samples = copy;
  } else {
    clip_clipboard.samples = NULL;
    clip_clipboard.len = 0;
  }
  clip_clipboard_has = 1;
  free(e->track[track].samples);
  memset(&e->track[track], 0, sizeof(e->track[track]));
  e->track[track].volume = 0.8f;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_resize_clip(DawEngine *e, int track, int64_t new_len) {
  if (!e || track < 0 || track >= DAW_MAX_TRACKS) return -1;
  if (new_len < 0) return -1;
  pthread_mutex_lock(&e->lock);
  if (track >= e->track_count || !e->track[track].samples) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  int64_t max_len = e->track[track].cap > 0 ? e->track[track].cap
                                            : e->track[track].len;
  if (new_len > max_len) new_len = max_len;
  e->track[track].len = new_len;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_slice_clip(DawEngine *e, int track, int64_t frame) {
  if (!e || track < 0 || track >= DAW_MAX_TRACKS) return -1;
  pthread_mutex_lock(&e->lock);
  if (track >= e->track_count || e->track[track].len <= 0 ||
      !e->track[track].samples) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  DawTrack *tr = &e->track[track];
  int64_t rel = frame - tr->start;
  if (rel <= 0 || rel >= tr->len) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  /* Keep right half: shift samples left, update start/len. */
  int64_t remain = tr->len - rel;
  memmove(tr->samples, tr->samples + rel, (size_t)remain * sizeof(float));
  tr->start = frame;
  tr->len = remain;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_delete_clip(DawEngine *e, int track) {
  if (!e || track < 0 || track >= DAW_MAX_TRACKS) return -1;
  pthread_mutex_lock(&e->lock);
  if (track >= e->track_count || e->track[track].len <= 0) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  free(e->track[track].samples);
  int vol = 0;
  float volume = e->track[track].volume;
  float pan = e->track[track].pan;
  int mute = e->track[track].mute;
  int solo = e->track[track].solo;
  memset(&e->track[track], 0, sizeof(e->track[track]));
  e->track[track].volume = volume > 0 ? volume : 0.8f;
  e->track[track].pan = pan;
  e->track[track].mute = mute;
  e->track[track].solo = solo;
  (void)vol;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_copy_clip(DawEngine *e, int track) {
  if (!e || track < 0 || track >= DAW_MAX_TRACKS) return -1;
  pthread_mutex_lock(&e->lock);
  if (track >= e->track_count || e->track[track].len <= 0 ||
      !e->track[track].samples) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  free(clip_clipboard.samples);
  clip_clipboard = e->track[track];
  clip_clipboard.cap = clip_clipboard.len;
  float *copy = malloc((size_t)clip_clipboard.len * sizeof(float));
  if (copy) {
    memcpy(copy, clip_clipboard.samples,
           (size_t)clip_clipboard.len * sizeof(float));
    clip_clipboard.samples = copy;
  } else {
    clip_clipboard.samples = NULL;
    clip_clipboard.len = 0;
  }
  clip_clipboard_has = clip_clipboard.len > 0;
  pthread_mutex_unlock(&e->lock);
  return clip_clipboard_has ? 0 : -1;
}

int daw_engine_paste_clip(DawEngine *e, int track, int64_t start) {
  if (track < 0 || track >= DAW_MAX_TRACKS) return -1;
  if (!clip_clipboard_has || clip_clipboard.len <= 0 ||
      !clip_clipboard.samples) return -1;
  if (start < 0 || start > MAX_START_FRAMES) return -1;
  pthread_mutex_lock(&e->lock);
  if (track >= e->track_count) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  DawTrack *t = &e->track[track];
  /* Allocate before freeing so an OOM failure can't destroy the clip. */
  float *copy = malloc((size_t)clip_clipboard.len * sizeof(float));
  if (!copy) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  memcpy(copy, clip_clipboard.samples,
         (size_t)clip_clipboard.len * sizeof(float));
  free(t->samples);
  t->samples = copy;
  t->start = start;
  t->len = clip_clipboard.len;
  t->cap = clip_clipboard.len;
  t->volume = clip_clipboard.volume;
  t->pan = clip_clipboard.pan;
  t->mute = clip_clipboard.mute;
  t->solo = clip_clipboard.solo;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_paste_pattern_to_tracks(DawEngine *e) {
  if (daw_engine_is_recording(e)) return -1;
  pthread_mutex_lock(&e->lock);
  int64_t step_frames =
      ((int64_t)DAW_RATE * 60) / ((int64_t)e->bpm * 4);
  if (step_frames < 1) step_frames = 1;
  int64_t pattern_len = step_frames * DAW_STEPS;
  int used = 0;
  for (int d = 0; d < DAW_DRUMS && e->track_count < DAW_MAX_TRACKS; d++) {
    uint16_t pat = e->drum_pat[e->cur_pattern][d];
    if (pat == 0) continue;
    DrumKit *k = pad_kit_ptr(e, d);
    int s = e->pad_sound[d];
    if (!k || s < 0 || s >= DAW_DRUMS) continue;
    DrumPad *pad = &k->pad[s];
    if (!pad->samples || pad->len <= 0) continue;
    int track = e->track_count++;
    memset(&e->track[track], 0, sizeof(e->track[track]));
    e->track[track].volume = 0.8f;
    e->track[track].start = 0;
    e->track[track].len = pattern_len;
    e->track[track].cap = pattern_len;
    float *buf = calloc((size_t)pattern_len, sizeof(float));
    if (!buf) {
      e->track_count--;
      continue;
    }
    e->track[track].samples = buf;
    int64_t cursor = 0;
    for (int step = 0; step < DAW_STEPS; step++) {
      if (pat & (1u << step)) {
        int64_t place = cursor;
        int64_t room = pattern_len - place;
        int64_t copy_len = pad->len;
        if (copy_len > room) copy_len = room;
        if (copy_len > 0) {
          memcpy(buf + place, pad->samples, (size_t)copy_len * sizeof(float));
        }
      }
      cursor += step_frames;
    }
    used++;
  }
  pthread_mutex_unlock(&e->lock);
  return used;
}

static void commit_recording_locked(DawEngine *e) {
  if (e->rec_samples && e->rec_track >= 0 &&
      e->rec_track < e->track_count && e->rec_len > 0) {
    DawTrack *t = &e->track[e->rec_track];
    free(t->samples);
    t->samples = e->rec_samples;
    t->start = e->rec_start;
    t->len = e->rec_len;
    t->cap = e->rec_cap;
    if (e->rec_len < e->rec_cap) {
      float *smaller = realloc(t->samples, (size_t)e->rec_len * sizeof(float));
      if (smaller) {
        t->samples = smaller;
        t->cap = e->rec_len;
      }
    }
    e->rec_samples = NULL;
  } else {
    free(e->rec_samples);
    e->rec_samples = NULL;
  }
  int64_t rec_start = e->rec_start;
  e->rec_len = 0;
  e->rec_cap = 0;
  e->rec_start = 0;
  e->rec_track = -1;
  atomic_store_explicit(&e->recording, 0, memory_order_relaxed);
  atomic_store_explicit(&e->playhead, rec_start, memory_order_relaxed);
}

int daw_engine_record_start(DawEngine *e) {
  pthread_mutex_lock(&e->lock);
  if (atomic_load_explicit(&e->recording, memory_order_relaxed) ||
      e->armed < 0 || e->armed >= e->track_count) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  float *samples = malloc((size_t)DAW_MAX_RECORD_FRAMES * sizeof(float));
  if (!samples) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  free(e->rec_samples);
  e->rec_samples = samples;
  e->rec_len = 0;
  e->rec_cap = DAW_MAX_RECORD_FRAMES;
  e->rec_start = atomic_load_explicit(&e->playhead, memory_order_relaxed);
  e->rec_track = e->armed;
  for (int _d = 0; _d < DAW_DRUMS; _d++) e->pad_last_step[_d] = -1;
  atomic_store_explicit(&e->recording, 1, memory_order_relaxed);
  atomic_store_explicit(&e->playing, 1, memory_order_relaxed);
  pthread_mutex_unlock(&e->lock);
  return 0;
}

void daw_engine_play(DawEngine *e) {
  pthread_mutex_lock(&e->lock);
  if (atomic_load_explicit(&e->recording, memory_order_relaxed)) {
    pthread_mutex_unlock(&e->lock);
    return;
  }
  int64_t end = song_frames_locked(e);
  int64_t pos = atomic_load_explicit(&e->playhead, memory_order_relaxed);
  if (pos >= end) pos = 0;
  atomic_store_explicit(&e->playhead, pos, memory_order_relaxed);
  for (int _d = 0; _d < DAW_DRUMS; _d++) e->pad_last_step[_d] = -1;
  atomic_store_explicit(&e->playing, 1, memory_order_relaxed);
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_pause(DawEngine *e) {
  atomic_store_explicit(&e->playing, 0, memory_order_relaxed);
}

void daw_engine_stop(DawEngine *e, int reset) {
  pthread_mutex_lock(&e->lock);
  commit_recording_locked(e);
  atomic_store_explicit(&e->playing, 0, memory_order_relaxed);
  if (reset) atomic_store_explicit(&e->playhead, 0, memory_order_relaxed);
  for (int _d = 0; _d < DAW_DRUMS; _d++) e->pad_last_step[_d] = -1;
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_seek(DawEngine *e, int64_t frame) {
  if (frame < 0) frame = 0;
  if (frame > MAX_START_FRAMES) frame = MAX_START_FRAMES;
  if (atomic_load_explicit(&e->recording, memory_order_relaxed)) return;
  pthread_mutex_lock(&e->lock);
  atomic_store_explicit(&e->playhead, frame, memory_order_relaxed);
  for (int _d = 0; _d < DAW_DRUMS; _d++) e->pad_last_step[_d] = -1;
  pthread_mutex_unlock(&e->lock);
}

int daw_engine_is_playing(DawEngine *e) {
  return atomic_load_explicit(&e->playing, memory_order_relaxed);
}

int daw_engine_is_recording(DawEngine *e) {
  return atomic_load_explicit(&e->recording, memory_order_relaxed);
}

void daw_engine_set_note_record(DawEngine *e, int on) {
  if (!e) return;
  atomic_store_explicit(&e->note_recording, on ? 1 : 0, memory_order_relaxed);
}

int64_t daw_engine_playhead(DawEngine *e) {
  return atomic_load_explicit(&e->playhead, memory_order_relaxed);
}

int64_t daw_engine_song_frames(DawEngine *e) {
  pthread_mutex_lock(&e->lock);
  int64_t frames = song_frames_locked(e);
  pthread_mutex_unlock(&e->lock);
  return frames;
}

void daw_engine_snapshot(DawEngine *e, DawSnapshot *s) {
  memset(s, 0, sizeof(*s));
  pthread_mutex_lock(&e->lock);
  s->bpm = e->bpm;
  s->armed = e->armed;
  s->playing = atomic_load_explicit(&e->playing, memory_order_relaxed);
  s->recording = atomic_load_explicit(&e->recording, memory_order_relaxed);
  s->rec_track = e->rec_track;
  s->drum_volume = e->drum_volume;
  s->master_volume = e->master_volume;
  s->track_count = e->track_count;
  memcpy(s->pattern, e->drum_pat[e->cur_pattern], sizeof(s->pattern));
  s->pattern_index = e->cur_pattern;
  s->pattern_count = DAW_MAX_PATTERNS;
  s->play_mode = e->play_mode;
  s->midi_clip_count = e->midi_clip_count;
  for (int m = 0; m < e->midi_clip_count && m < DAW_MAX_MIDI_CLIPS; m++) {
    s->midi_clip[m].start_frame = e->midi_clips[m].start_frame;
    s->midi_clip[m].len_frames = e->midi_clips[m].len_frames;
    s->midi_clip[m].instrument = e->midi_clips[m].instrument;
    s->midi_clip[m].track = e->midi_clips[m].track;
    s->midi_clip[m].pattern_idx = e->midi_clips[m].pattern_idx;
    s->midi_clip[m].note_count = e->midi_clips[m].note_count;
  }
  for (int d = 0; d < DAW_DRUMS; d++) {
    int k = e->pad_kit[d];
    int sd = e->pad_sound[d];
    const char *nm = "";
    if (k >= 0 && k < DAW_KITS && sd >= 0 && sd < DAW_DRUMS)
      nm = e->kits[k].pad[sd].name;
    snprintf(s->drum_name[d], DAW_DRUM_NAME_LEN, "%s", nm);
    s->pad_kit[d] = k;
    s->pad_sound[d] = sd;
  }
  for (int k = 0; k < DAW_KITS; k++)
    snprintf(s->kit_names[k], DAW_KIT_NAME_LEN, "%s", e->kits[k].name);
  for (int k = 0; k < DAW_KITS; k++)
    for (int d = 0; d < DAW_DRUMS; d++)
      snprintf(s->sound_names[k][d], DAW_DRUM_NAME_LEN, "%s",
               e->kits[k].pad[d].name);
  for (int t = 0; t < e->track_count; t++) {
    s->track[t].samples = e->track[t].samples;
    s->track[t].start = e->track[t].start;
    s->track[t].len = e->track[t].len;
    s->track[t].volume = e->track[t].volume;
    s->track[t].pan = e->track[t].pan;
    s->track[t].mute = e->track[t].mute;
    s->track[t].solo = e->track[t].solo;
  }
  s->instrument_count = e->instrument_count;
  for (int i = 0; i < e->instrument_count && i < DAW_MAX_INSTR; i++) {
    snprintf(s->instrument_name[i], DAW_DRUM_NAME_LEN, "%s",
             e->instrument_names[i]);
    s->instrument_steps[i] = e->instr_pat_steps[e->cur_pattern][i];
  }
  if (s->recording && e->rec_samples) {
    s->rec_samples = e->rec_samples;
    s->rec_start = e->rec_start;
    s->rec_len = e->rec_len;
  }
  s->playhead = atomic_load_explicit(&e->playhead, memory_order_relaxed);
  s->song_frames = song_frames_locked(e);
  s->audio_state = atomic_load_explicit(&e->audio_state, memory_order_relaxed);
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_take_meters(DawEngine *e, float *input, float *output) {
  if (input)
    *input = atomic_exchange_explicit(&e->input_peak, 0.0f, memory_order_relaxed);
  if (output)
    *output =
        atomic_exchange_explicit(&e->output_peak, 0.0f, memory_order_relaxed);
}

static int write_bytes(FILE *f, const void *data, size_t size) {
  return fwrite(data, 1, size, f) == size ? 0 : -1;
}

static int write_u16(FILE *f, uint16_t value) {
  uint8_t b[2] = {(uint8_t)value, (uint8_t)(value >> 8)};
  return write_bytes(f, b, sizeof(b));
}

static int write_u32(FILE *f, uint32_t value) {
  uint8_t b[4] = {(uint8_t)value, (uint8_t)(value >> 8),
                  (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
  return write_bytes(f, b, sizeof(b));
}

static int write_u64(FILE *f, uint64_t value) {
  if (write_u32(f, (uint32_t)value) < 0) return -1;
  return write_u32(f, (uint32_t)(value >> 32));
}

static int write_f32(FILE *f, float value) {
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  return write_u32(f, bits);
}

static int read_bytes(FILE *f, void *data, size_t size) {
  return fread(data, 1, size, f) == size ? 0 : -1;
}

static int read_u32(FILE *f, uint32_t *value) {
  uint8_t b[4];
  if (read_bytes(f, b, sizeof(b)) < 0) return -1;
  *value = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
  return 0;
}

static int read_u64(FILE *f, uint64_t *value) {
  uint32_t lo, hi;
  if (read_u32(f, &lo) < 0 || read_u32(f, &hi) < 0) return -1;
  *value = (uint64_t)lo | ((uint64_t)hi << 32);
  return 0;
}

static int read_f32(FILE *f, float *value) {
  uint32_t bits;
  if (read_u32(f, &bits) < 0) return -1;
  memcpy(value, &bits, sizeof(bits));
  return 0;
}

static void set_error(char *err, size_t errlen, const char *message) {
  if (err && errlen) snprintf(err, errlen, "%s", message);
}

static float wav_decode_sample(const uint8_t *p, int bits, int is_float) {
  float v = 0.0f;
  if (is_float) {
    uint32_t bits32;
    memcpy(&bits32, p, sizeof(bits32));
    float f;
    memcpy(&f, &bits32, sizeof(f));
    v = f;
  } else if (bits == 8) {
    v = ((int)p[0] - 128) / 128.0f;
  } else if (bits == 16) {
    int16_t s = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
    v = s / 32768.0f;
  } else if (bits == 24) {
    int32_t s = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                          ((uint32_t)p[2] << 16));
    if (s & 0x800000) s |= (int32_t)0xff000000u;
    v = s / 8388608.0f;
  } else {
    int32_t s = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                          ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
    v = s / 2147483648.0f;
  }
  if (!isfinite(v)) return 0.0f;
  return clampf(v, -4.0f, 4.0f);
}

static int load_wav_mono(const char *path, int64_t max_frames, float **out,
                         int64_t *out_len, char *err, size_t errlen) {
  *out = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (!f) {
    snprintf(err, errlen, "Cannot open %s: %s", path, strerror(errno));
    return -1;
  }

  char riff[4], wave[4];
  uint32_t riff_size = 0;
  if (read_bytes(f, riff, 4) < 0 || read_u32(f, &riff_size) < 0 ||
      read_bytes(f, wave, 4) < 0 || memcmp(riff, "RIFF", 4) != 0 ||
      memcmp(wave, "WAVE", 4) != 0) {
    fclose(f);
    set_error(err, errlen, "Not a RIFF/WAVE file");
    return -1;
  }

  int have_fmt = 0;
  uint16_t format = 0, channels = 0, bits = 0, block_align = 0;
  uint32_t rate = 0;
  int is_float = 0;
  int bad = 0;
  while (!bad) {
    char id[4];
    uint32_t size = 0;
    if (read_bytes(f, id, 4) < 0 || read_u32(f, &size) < 0) break;
    if (memcmp(id, "fmt ", 4) == 0) {
      uint8_t fmt[128];
      size_t take = size < sizeof(fmt) ? size : sizeof(fmt);
      if (size < 16 || take < 16 || read_bytes(f, fmt, take) < 0) {
        bad = 1;
        break;
      }
      if (size > take && fseek(f, (long)(size - take), SEEK_CUR) != 0) {
        bad = 1;
        break;
      }
      format = (uint16_t)(fmt[0] | (fmt[1] << 8));
      channels = (uint16_t)(fmt[2] | (fmt[3] << 8));
      rate = (uint32_t)fmt[4] | ((uint32_t)fmt[5] << 8) |
             ((uint32_t)fmt[6] << 16) | ((uint32_t)fmt[7] << 24);
      block_align = (uint16_t)(fmt[12] | (fmt[13] << 8));
      bits = (uint16_t)(fmt[14] | (fmt[15] << 8));
      if (format == 0xfffe && take >= 40) {
        uint16_t sub = (uint16_t)(fmt[24] | (fmt[25] << 8));
        if (sub == 1 || sub == 3) format = sub;
      }
      is_float = format == 3;
      have_fmt = 1;
    } else if (memcmp(id, "data", 4) == 0) {
      if (!have_fmt || channels == 0 || channels > 8 || rate == 0 ||
          (format != 1 && format != 3) ||
          (format == 3 && bits != 32) ||
          (format == 1 && bits != 8 && bits != 16 && bits != 24 &&
           bits != 32)) {
        bad = 1;
        break;
      }
      uint32_t frame_size = (uint32_t)channels * (bits / 8u);
      if (block_align < frame_size || block_align > 64) {
        bad = 1;
        break;
      }
      int64_t max_src =
          ((max_frames * (int64_t)rate) + DAW_RATE - 1) / DAW_RATE + 2;
      int64_t src_frames = (int64_t)(size / block_align);
      if (src_frames > max_src) src_frames = max_src;
      if (src_frames <= 0) {
        bad = 1;
        break;
      }
      float *src = malloc((size_t)src_frames * sizeof(float));
      if (!src) {
        bad = 1;
        break;
      }
      uint8_t frame[64];
      for (int64_t i = 0; i < src_frames; i++) {
        if (read_bytes(f, frame, block_align) < 0) {
          free(src);
          bad = 1;
          break;
        }
        float sum = 0.0f;
        for (uint16_t c = 0; c < channels; c++)
          sum += wav_decode_sample(frame + c * (bits / 8u), bits, is_float);
        src[i] = sum / channels;
      }
      if (bad) break;

      int64_t dst_len = src_frames;
      if ((uint32_t)DAW_RATE != rate) {
        dst_len = (int64_t)((double)src_frames * DAW_RATE / rate);
        if (dst_len > max_frames) dst_len = max_frames;
      } else if (dst_len > max_frames) {
        dst_len = max_frames;
      }
      if (dst_len <= 0) {
        free(src);
        bad = 1;
        break;
      }
      float *dst = malloc((size_t)dst_len * sizeof(float));
      if (!dst) {
        free(src);
        bad = 1;
        break;
      }
      if ((uint32_t)DAW_RATE == rate) {
        memcpy(dst, src, (size_t)dst_len * sizeof(float));
      } else {
        int64_t last = src_frames - 1;
        for (int64_t i = 0; i < dst_len; i++) {
          double pos = (double)i * rate / DAW_RATE;
          int64_t idx = (int64_t)pos;
          double frac = pos - idx;
          if (idx >= last) {
            dst[i] = src[last];
          } else {
            dst[i] = (float)(src[idx] * (1.0 - frac) + src[idx + 1] * frac);
          }
        }
      }
      free(src);
      *out = dst;
      *out_len = dst_len;
      fclose(f);
      return 0;
    } else {
      if (size > 0 && fseek(f, (long)(size + (size & 1u)), SEEK_CUR) != 0) {
        bad = 1;
        break;
      }
    }
  }
  fclose(f);
  set_error(err, errlen, bad ? "Unsupported or corrupt WAV file"
                              : "WAV file has no audio data");
  return -1;
}

static void basename_no_ext(const char *path, char *out, size_t outlen) {
  const char *base = strrchr(path, '/');
  base = base ? base + 1 : path;
  const char *dot = strrchr(base, '.');
  size_t len = dot && dot > base ? (size_t)(dot - base) : strlen(base);
  if (len >= outlen) len = outlen - 1;
  memcpy(out, base, len);
  out[len] = '\0';
}

static int drum_path(char *out, size_t outlen, const char *dir,
                     const char *name) {
  int n = snprintf(out, outlen, "%s/%s", dir, name);
  return n > 0 && (size_t)n < outlen ? 0 : -1;
}

int daw_engine_add_track(DawEngine *e) {
  pthread_mutex_lock(&e->lock);
  if (e->track_count >= DAW_MAX_TRACKS) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  int track = e->track_count++;
  memset(&e->track[track], 0, sizeof(e->track[track]));
  e->track[track].volume = 0.8f;
  pthread_mutex_unlock(&e->lock);
  return track;
}

int daw_engine_import_track_wav(DawEngine *e, int track, const char *path,
                                char *err, size_t errlen) {
  if (track < 0 || track >= DAW_MAX_TRACKS) {
    set_error(err, errlen, "Invalid track");
    return -1;
  }
  if (daw_engine_is_recording(e)) {
    set_error(err, errlen, "Stop recording before importing audio");
    return -1;
  }
  float *samples = NULL;
  int64_t len = 0;
  if (load_wav_mono(path, DAW_MAX_RECORD_FRAMES, &samples, &len, err, errlen) <
      0)
    return -1;

  pthread_mutex_lock(&e->lock);
  if (track >= e->track_count ||
      atomic_load_explicit(&e->recording, memory_order_relaxed)) {
    pthread_mutex_unlock(&e->lock);
    free(samples);
    set_error(err, errlen, "Track is unavailable");
    return -1;
  }
  DawTrack *t = &e->track[track];
  free(t->samples);
  t->samples = samples;
  t->start = atomic_load_explicit(&e->playhead, memory_order_relaxed);
  t->len = len;
  t->cap = len;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_load_drum_wav(DawEngine *e, int drum, const char *path, char *err,
                             size_t errlen) {
  if (drum < 0 || drum >= DAW_DRUMS) {
    set_error(err, errlen, "Invalid drum pad");
    return -1;
  }
  float *samples = NULL;
  int64_t len = 0;
  if (load_wav_mono(path, DAW_MAX_DRUM_FRAMES, &samples, &len, err, errlen) < 0)
    return -1;
  char name[DAW_DRUM_NAME_LEN];
  basename_no_ext(path, name, sizeof(name));
  pthread_mutex_lock(&e->lock);
  DrumKit *k = pad_kit_ptr(e, drum);
  int s = e->pad_sound[drum];
  if (k && s >= 0 && s < DAW_DRUMS) {
    float *old = k->pad[s].samples;
    free(old);
    k->pad[s].samples = samples;
    k->pad[s].len = len;
    snprintf(k->pad[s].name, DAW_DRUM_NAME_LEN, "%s", name);
    /* Clear every row voice still referencing the freed buffer. */
    for (int d = 0; d < DAW_DRUMS; d++)
      if (k->voice[d].samples == old)
        memset(&k->voice[d], 0, sizeof(k->voice[d]));
  }
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_reset_drums(DawEngine *e, char *err, size_t errlen) {
  /* reset_kits takes e->lock itself via kit_load_sample; locking here would
     re-enter the non-recursive mutex and deadlock. */
  return daw_engine_reset_kits(e, err, errlen);
}

int daw_engine_save(DawEngine *e, const char *path, char *err, size_t errlen) {
  size_t plen = strlen(path);
  char *tmp = malloc(plen + 5);
  if (!tmp) {
    set_error(err, errlen, "Out of memory");
    return -1;
  }
  memcpy(tmp, path, plen);
  memcpy(tmp + plen, ".tmp", 5);

  FILE *f = fopen(tmp, "wb");
  if (!f) {
    snprintf(err, errlen, "Cannot write %s: %s", path, strerror(errno));
    free(tmp);
    return -1;
  }

  int bad = 0;
  pthread_mutex_lock(&e->lock);
  bad |= write_bytes(f, "SDAW", 4);
  bad |= write_u32(f, 7);
  bad |= write_u32(f, (uint32_t)e->bpm);
  bad |= write_u32(f, (uint32_t)e->armed);
  bad |= write_f32(f, e->drum_volume);
  bad |= write_f32(f, e->master_volume);
  for (int d = 0; d < DAW_DRUMS; d++)
    bad |= write_u32(f, e->drum_pat[e->cur_pattern][d]);
  bad |= write_u32(f, (uint32_t)e->track_count);
  for (int t = 0; t < e->track_count; t++) {
    DawTrack *tr = &e->track[t];
    bad |= write_u64(f, (uint64_t)tr->start);
    bad |= write_u64(f, (uint64_t)tr->len);
    bad |= write_f32(f, tr->volume);
    bad |= write_f32(f, tr->pan);
    bad |= write_u32(f, (uint32_t)tr->mute);
    bad |= write_u32(f, (uint32_t)tr->solo);
    if (!bad && tr->len > 0)
      bad |= write_bytes(f, tr->samples, (size_t)tr->len * sizeof(float));
  }
  for (int d = 0; d < DAW_DRUMS; d++) bad |= write_u32(f, (uint32_t)e->pad_kit[d]);
  for (int d = 0; d < DAW_DRUMS; d++) bad |= write_u32(f, (uint32_t)e->pad_sound[d]);
  for (int k = 0; k < DAW_KITS; k++) {
    size_t name_len = strnlen(e->kits[k].name, DAW_KIT_NAME_LEN - 1);
    bad |= write_u32(f, (uint32_t)name_len);
    if (!bad && name_len > 0) bad |= write_bytes(f, e->kits[k].name, name_len);
    for (int d = 0; d < DAW_DRUMS; d++) {
      DrumPad *pad = &e->kits[k].pad[d];
      size_t n = strnlen(pad->name, DAW_DRUM_NAME_LEN - 1);
      bad |= write_u32(f, (uint32_t)n);
      if (!bad && n > 0) bad |= write_bytes(f, pad->name, n);
      bad |= write_u64(f, (uint64_t)pad->len);
      if (!bad && pad->len > 0)
        bad |= write_bytes(f, pad->samples, (size_t)pad->len * sizeof(float));
    }
  }
  bad |= write_u32(f, (uint32_t)e->instrument_count);
  for (int i = 0; i < e->instrument_count; i++) {
    DawInstrument *in = &e->instr[i];
    for (int o = 0; o < DAW_OSC; o++) bad |= write_u32(f, (uint32_t)in->wave[o]);
    for (int o = 0; o < DAW_OSC; o++) bad |= write_f32(f, in->level[o]);
    for (int o = 0; o < DAW_OSC; o++)
      bad |= write_u32(f, (uint32_t)(int32_t)in->octave[o]);
    bad |= write_u32(f, (uint32_t)in->note);
    bad |= write_u32(f, in->steps);
  }
  /* v5/v6: pattern note lists (current slot) + MIDI clips */
  {
    int p = e->cur_pattern;
    for (int i = 0; i < DAW_MAX_INSTR; i++) {
      bad |= write_u32(f, (uint32_t)e->pat_note_count[p][i]);
      for (int n = 0; n < e->pat_note_count[p][i]; n++) {
        const DawNote *dn = &e->pat_notes[p][i][n];
        bad |= write_u32(f, dn->tick);
        bad |= write_u32(f, (uint32_t)dn->note);
        bad |= write_u32(f, (uint32_t)dn->velocity);
        bad |= write_u32(f, (uint32_t)dn->length);
      }
    }
  }
  bad |= write_u32(f, (uint32_t)e->midi_clip_count);
  for (int c = 0; c < e->midi_clip_count; c++) {
    const DawMidiClip *mc = &e->midi_clips[c];
    bad |= write_u64(f, (uint64_t)mc->start_frame);
    bad |= write_u64(f, (uint64_t)mc->len_frames);
    bad |= write_u32(f, (uint32_t)(int32_t)mc->instrument);
    bad |= write_u32(f, (uint32_t)mc->track);
    bad |= write_u32(f, (uint32_t)(int32_t)mc->pattern_idx);
    bad |= write_u32(f, (uint32_t)mc->note_count);
    for (int n = 0; n < mc->note_count; n++) {
      const DawNote *dn = &mc->notes[n];
      bad |= write_u32(f, dn->tick);
      bad |= write_u32(f, (uint32_t)dn->note);
      bad |= write_u32(f, (uint32_t)dn->velocity);
      bad |= write_u32(f, (uint32_t)dn->length);
    }
  }
  pthread_mutex_unlock(&e->lock);

  if (fclose(f) != 0) bad = 1;
  if (bad) {
    unlink(tmp);
    set_error(err, errlen, "Failed while writing project");
    free(tmp);
    return -1;
  }
  if (rename(tmp, path) != 0) {
    snprintf(err, errlen, "Cannot replace %s: %s", path, strerror(errno));
    unlink(tmp);
    free(tmp);
    return -1;
  }
  free(tmp);
  return 0;
}

int daw_engine_load(DawEngine *e, const char *path, char *err, size_t errlen) {
  if (daw_engine_is_recording(e)) {
    set_error(err, errlen, "Stop recording before loading a project");
    return -1;
  }
  FILE *f = fopen(path, "rb");
  if (!f) {
    snprintf(err, errlen, "Cannot open %s: %s", path, strerror(errno));
    return -1;
  }

  char magic[4];
  uint32_t version = 0, bpm = 0, armed = 0, tracks = 0;
  uint32_t values[DAW_DRUMS] = {0};
  float drum_volume = 0.85f, master_volume = 0.85f;
  int bad = 0;
  bad |= read_bytes(f, magic, 4);
  bad |= read_u32(f, &version);
  bad |= read_u32(f, &bpm);
  bad |= read_u32(f, &armed);
  bad |= read_f32(f, &drum_volume);
  bad |= read_f32(f, &master_volume);

  if (bad || memcmp(magic, "SDAW", 4) != 0 ||
      (version != 1 && version != 2 && version != 3 && version != 4 &&
       version != 5 && version != 6 && version != 7) ||
      bpm < 40 || bpm > 240) {
    fclose(f);
    set_error(err, errlen, "Not a valid Supra DAW project");
    return -1;
  }
  if (version == 1) {
    for (int d = 0; d < DAW_INITIAL_TRACKS; d++)
      bad |= read_u32(f, &values[d]);
    bad |= read_u32(f, &tracks);
    if (tracks != DAW_INITIAL_TRACKS) bad = 1;
  } else {
    for (int d = 0; d < DAW_DRUMS; d++) bad |= read_u32(f, &values[d]);
    bad |= read_u32(f, &tracks);
    if (tracks < 1 || tracks > DAW_MAX_TRACKS) bad = 1;
  }
  if (bad) {
    fclose(f);
    set_error(err, errlen, "Not a valid Supra DAW project");
    return -1;
  }

  DawTrack loaded[DAW_MAX_TRACKS];
  DrumPad loaded_drums[DAW_DRUMS];
  int loaded_pad_kit[DAW_DRUMS];
  int loaded_pad_sound[DAW_DRUMS];
  char loaded_kit_names[DAW_KITS][DAW_KIT_NAME_LEN];
  char loaded_sound_names[DAW_KITS][DAW_DRUMS][DAW_DRUM_NAME_LEN];
  int64_t loaded_drum_len[DAW_KITS][DAW_DRUMS];
  float *loaded_drum_samples[DAW_KITS][DAW_DRUMS];
  memset(loaded, 0, sizeof(loaded));
  memset(loaded_drums, 0, sizeof(loaded_drums));
  memset(loaded_pad_kit, 0, sizeof(loaded_pad_kit));
  memset(loaded_pad_sound, 0, sizeof(loaded_pad_sound));
  memset(loaded_kit_names, 0, sizeof(loaded_kit_names));
  memset(loaded_sound_names, 0, sizeof(loaded_sound_names));
  memset(loaded_drum_len, 0, sizeof(loaded_drum_len));
  memset(loaded_drum_samples, 0, sizeof(loaded_drum_samples));
  int have_drum_data = (version >= 2);
  for (uint32_t t = 0; t < tracks && !bad; t++) {
    uint64_t start = 0, len = 0;
    uint32_t mute, solo;
    float volume, pan;
    bad |= read_u64(f, &start);
    bad |= read_u64(f, &len);
    bad |= read_f32(f, &volume);
    bad |= read_f32(f, &pan);
    bad |= read_u32(f, &mute);
    bad |= read_u32(f, &solo);
    if (bad || start > (uint64_t)MAX_START_FRAMES ||
        len > (uint64_t)DAW_MAX_RECORD_FRAMES ||
        start > UINT64_MAX - len) {
      bad = 1;
      break;
    }
    loaded[t].start = (int64_t)start;
    loaded[t].len = (int64_t)len;
    loaded[t].cap = (int64_t)len;
    loaded[t].volume = clampf(volume, 0.0f, 1.5f);
    loaded[t].pan = clampf(pan, -1.0f, 1.0f);
    loaded[t].mute = !!mute;
    loaded[t].solo = !!solo;
    if (len > 0) {
      loaded[t].samples = malloc((size_t)len * sizeof(float));
      if (!loaded[t].samples ||
          read_bytes(f, loaded[t].samples, (size_t)len * sizeof(float)) < 0)
        bad = 1;
    }
  }

  if (have_drum_data && version >= 3 && !bad) {
    for (int d = 0; d < DAW_DRUMS && !bad; d++) {
      uint32_t k = 0;
      bad |= read_u32(f, &k);
      if (bad || k >= DAW_KITS) {
        bad = 1;
        break;
      }
      loaded_pad_kit[d] = (int)k;
    }
    for (int d = 0; d < DAW_DRUMS && !bad; d++) {
      uint32_t s = 0;
      bad |= read_u32(f, &s);
      if (bad || s >= DAW_DRUMS) {
        bad = 1;
        break;
      }
      loaded_pad_sound[d] = (int)s;
    }
  }
  if (have_drum_data && !bad) {
    for (int k = 0; k < DAW_KITS && !bad; k++) {
      uint32_t name_len = 0;
      bad |= read_u32(f, &name_len);
      if (bad || name_len >= DAW_KIT_NAME_LEN) {
        bad = 1;
        break;
      }
      if (name_len > 0) {
        bad |= read_bytes(f, loaded_kit_names[k], name_len);
        loaded_kit_names[k][name_len] = '\0';
      }
      for (int d = 0; d < DAW_DRUMS && !bad; d++) {
        uint32_t n = 0;
        uint64_t len = 0;
        bad |= read_u32(f, &n);
        if (bad || n >= DAW_DRUM_NAME_LEN) {
          bad = 1;
          break;
        }
        if (n > 0) {
          bad |= read_bytes(f, loaded_sound_names[k][d], n);
          loaded_sound_names[k][d][n] = '\0';
        }
        bad |= read_u64(f, &len);
        if (bad || len > (uint64_t)DAW_MAX_DRUM_FRAMES) {
          bad = 1;
          break;
        }
        loaded_drum_len[k][d] = (int64_t)len;
        if (len > 0) {
          loaded_drum_samples[k][d] = malloc((size_t)len * sizeof(float));
          if (!loaded_drum_samples[k][d] ||
              read_bytes(f, loaded_drum_samples[k][d],
                         (size_t)len * sizeof(float)) < 0)
            bad = 1;
        }
      }
    }
  } else if (have_drum_data && !bad) {
    for (int d = 0; d < DAW_DRUMS && !bad; d++) {
      uint32_t name_len = 0;
      uint64_t len = 0;
      bad |= read_u32(f, &name_len);
      if (bad || name_len >= DAW_DRUM_NAME_LEN) {
        bad = 1;
        break;
      }
      if (name_len > 0) {
        bad |= read_bytes(f, loaded_drums[d].name, name_len);
        loaded_drums[d].name[name_len] = '\0';
      }
      bad |= read_u64(f, &len);
      if (bad || len > (uint64_t)DAW_MAX_DRUM_FRAMES) {
        bad = 1;
        break;
      }
      loaded_drums[d].len = (int64_t)len;
      if (len > 0) {
        loaded_drums[d].samples = malloc((size_t)len * sizeof(float));
        if (!loaded_drums[d].samples ||
            read_bytes(f, loaded_drums[d].samples,
                       (size_t)len * sizeof(float)) < 0)
          bad = 1;
      }
    }
  }

  int loaded_instr_count = 0;
  DawInstrument loaded_instr[DAW_MAX_INSTR];
  memset(loaded_instr, 0, sizeof(loaded_instr));
  if (version >= 4 && !bad) {
    uint32_t ic = 0;
    bad |= read_u32(f, &ic);
    if (bad || ic > DAW_MAX_INSTR) {
      bad = 1;
    } else {
      loaded_instr_count = (int)ic;
      for (int i = 0; i < loaded_instr_count && !bad; i++) {
        DawInstrument *in = &loaded_instr[i];
        for (int o = 0; o < DAW_OSC && !bad; o++) {
          uint32_t w = 0;
          bad |= read_u32(f, &w);
          if (w > 3) bad = 1;
          in->wave[o] = (int)w;
        }
        for (int o = 0; o < DAW_OSC && !bad; o++)
          bad |= read_f32(f, &in->level[o]);
        for (int o = 0; o < DAW_OSC && !bad; o++) {
          uint32_t v = 0;
          bad |= read_u32(f, &v);
          int oct = (int)(int32_t)v;
          if (oct < -2 || oct > 2) bad = 1;
          in->octave[o] = oct;
        }
        uint32_t note = 0, steps = 0;
        bad |= read_u32(f, &note);
        bad |= read_u32(f, &steps);
        if (note < 36 || note > 84) bad = 1;
        in->note = (int)note;
        in->steps = steps & 0xffffu;
        for (int o = 0; o < DAW_OSC; o++) {
          if (in->level[o] < 0.0f) in->level[o] = 0.0f;
          if (in->level[o] > 1.0f) in->level[o] = 1.0f;
        }
      }
    }
  }

  /* v5: pattern note lists + MIDI clips */
  DawNote loaded_pat_notes[DAW_MAX_INSTR][DAW_MAX_NOTES];
  int loaded_pat_counts[DAW_MAX_INSTR];
  DawMidiClip loaded_clips[DAW_MAX_MIDI_CLIPS];
  int loaded_clip_count = 0;
  memset(loaded_pat_notes, 0, sizeof(loaded_pat_notes));
  memset(loaded_pat_counts, 0, sizeof(loaded_pat_counts));
  memset(loaded_clips, 0, sizeof(loaded_clips));
  if (version >= 5 && !bad) {
    for (int i = 0; i < DAW_MAX_INSTR && !bad; i++) {
      uint32_t nc = 0;
      bad |= read_u32(f, &nc);
      if (bad || nc > DAW_MAX_NOTES) {
        bad = 1;
        break;
      }
      loaded_pat_counts[i] = (int)nc;
      for (uint32_t n = 0; n < nc && !bad; n++) {
        uint32_t tick = 0, note = 0, vel = 0, len = 0;
        bad |= read_u32(f, &tick);
        bad |= read_u32(f, &note);
        bad |= read_u32(f, &vel);
        bad |= read_u32(f, &len);
        if (note > 127 || vel > 127 || len > 64) bad = 1;
        loaded_pat_notes[i][n].tick = tick;
        loaded_pat_notes[i][n].note = (uint8_t)note;
        loaded_pat_notes[i][n].velocity = (uint8_t)(vel ? vel : 100);
        loaded_pat_notes[i][n].length = (uint8_t)(len ? len : 1);
      }
    }
    uint32_t cc = 0;
    bad |= read_u32(f, &cc);
    if (bad || cc > DAW_MAX_MIDI_CLIPS) {
      bad = 1;
    } else {
      loaded_clip_count = (int)cc;
      for (int c = 0; c < loaded_clip_count && !bad; c++) {
        DawMidiClip *mc = &loaded_clips[c];
        uint64_t sf = 0, lf = 0;
        uint32_t inst_u = 0, nc = 0, track_u = 0;
        bad |= read_u64(f, &sf);
        bad |= read_u64(f, &lf);
        bad |= read_u32(f, &inst_u);
        int32_t inst = (int32_t)inst_u;
        if (version >= 6) {
          bad |= read_u32(f, &track_u);
        }
        bad |= read_u32(f, &nc);
        if (bad || nc > DAW_MAX_NOTES || inst >= DAW_MAX_INSTR ||
            inst < -DAW_DRUMS) {
          bad = 1;
          break;
        }
        mc->start_frame = (int64_t)sf;
        mc->len_frames = (int64_t)lf;
        mc->instrument = (int)inst;
        mc->track = (int)track_u;
        if (mc->track < 0 || mc->track >= DAW_MAX_TRACKS) mc->track = 0;
        mc->pattern_idx = -1;
        if (version >= 7) {
          uint32_t pi = 0;
          bad |= read_u32(f, &pi);
          mc->pattern_idx = (int32_t)pi;
        }
        mc->note_count = (int)nc;
        for (uint32_t n = 0; n < nc && !bad; n++) {
          uint32_t tick = 0, note = 0, vel = 0, len = 0;
          bad |= read_u32(f, &tick);
          bad |= read_u32(f, &note);
          bad |= read_u32(f, &vel);
          bad |= read_u32(f, &len);
          if (note > 127 || vel > 127 || len > 64) bad = 1;
          mc->notes[n].tick = tick;
          mc->notes[n].note = (uint8_t)note;
          mc->notes[n].velocity = (uint8_t)(vel ? vel : 100);
          mc->notes[n].length = (uint8_t)(len ? len : 1);
        }
      }
    }
  }
  fclose(f);
  if (bad) {
    for (int t = 0; t < DAW_MAX_TRACKS; t++) free(loaded[t].samples);
    for (int d = 0; d < DAW_DRUMS; d++) free(loaded_drums[d].samples);
    for (int k = 0; k < DAW_KITS; k++)
      for (int d = 0; d < DAW_DRUMS; d++)
        free(loaded_drum_samples[k][d]);
    set_error(err, errlen, "Project file is corrupt");
    return -1;
  }

  pthread_mutex_lock(&e->lock);
  commit_recording_locked(e);
  for (int t = 0; t < DAW_MAX_TRACKS; t++) free(e->track[t].samples);
  memset(e->track, 0, sizeof(e->track));
  for (uint32_t t = 0; t < tracks; t++) e->track[t] = loaded[t];
  e->track_count = (int)tracks;
  e->bpm = (int)bpm;
  e->armed = armed < tracks ? (int)armed : 0;
  e->drum_volume = clampf(drum_volume, 0.0f, 1.5f);
  e->master_volume = clampf(master_volume, 0.0f, 1.5f);
  for (int d = 0; d < DAW_DRUMS; d++)
    e->drum_pat[e->cur_pattern][d] = (uint16_t)(values[d] & 0xffffu);
  drums_free_all(e);
  if (have_drum_data && version >= 3) {
    for (int d = 0; d < DAW_DRUMS; d++) {
      e->pad_kit[d] = loaded_pad_kit[d];
      e->pad_sound[d] = loaded_pad_sound[d];
    }
    for (int k = 0; k < DAW_KITS; k++) {
      {
        size_t kn = strnlen(loaded_kit_names[k], DAW_KIT_NAME_LEN - 1);
        memcpy(e->kits[k].name, loaded_kit_names[k], kn);
        e->kits[k].name[kn] = '\0';
      }
      for (int d = 0; d < DAW_DRUMS; d++) {
        {
          size_t sn = strnlen(loaded_sound_names[k][d],
                              DAW_DRUM_NAME_LEN - 1);
          memcpy(e->kits[k].pad[d].name, loaded_sound_names[k][d], sn);
          e->kits[k].pad[d].name[sn] = '\0';
        }
        free(e->kits[k].pad[d].samples);
        e->kits[k].pad[d].samples = loaded_drum_samples[k][d];
        e->kits[k].pad[d].len = loaded_drum_len[k][d];
        loaded_drum_samples[k][d] = NULL;
      }
    }
  } else if (have_drum_data) {
    for (int d = 0; d < DAW_DRUMS; d++) {
      e->pad_kit[d] = 0;
      e->pad_sound[d] = d;
      snprintf(e->kits[0].pad[d].name, DAW_DRUM_NAME_LEN, "%s",
               loaded_drums[d].name[0] ?                loaded_drums[d].name
                                       : DEFAULT_SOUND_NAMES[d]);
      free(e->kits[0].pad[d].samples);
      e->kits[0].pad[d].samples = loaded_drums[d].samples;
      e->kits[0].pad[d].len = loaded_drums[d].len;
      loaded_drums[d].samples = NULL;
    }
  } else {
    /* reset_kits re-locks e->lock internally; drop it briefly to avoid
       re-entering the non-recursive mutex (deadlock on v1 project open). */
    pthread_mutex_unlock(&e->lock);
    daw_engine_reset_kits(e, NULL, 0);
    pthread_mutex_lock(&e->lock);
  }
  e->instrument_count = loaded_instr_count;
  e->cur_pattern = 0;
  memset(e->drum_pat, 0, sizeof(e->drum_pat));
  memset(e->instr_pat_steps, 0, sizeof(e->instr_pat_steps));
  memset(e->pat_note_count, 0, sizeof(e->pat_note_count));
  for (int i = 0; i < DAW_MAX_INSTR; i++) {
    memset(e->instr_voices[i], 0, sizeof(e->instr_voices[i]));
    e->instr_last_step[i] = -1;
    if (i < loaded_instr_count) {
      e->instr[i] = loaded_instr[i];
      e->instr_pat_steps[0][i] = loaded_instr[i].steps & 0xffffu;
      snprintf(e->instrument_names[i], DAW_DRUM_NAME_LEN, "3x Osc %d", i + 1);
      if (version >= 5) {
        e->pat_note_count[0][i] = loaded_pat_counts[i];
        memcpy(e->pat_notes[0][i], loaded_pat_notes[i],
               sizeof(DawNote) * (size_t)loaded_pat_counts[i]);
      }
    } else {
      memset(&e->instr[i], 0, sizeof(DawInstrument));
    }
  }
  e->midi_clip_count = 0;
  if (version >= 5) {
    e->midi_clip_count = loaded_clip_count;
    memcpy(e->midi_clips, loaded_clips,
           sizeof(DawMidiClip) * (size_t)loaded_clip_count);
  }
  e->active_kind = DAW_CH_INSTRUMENT;
  e->active_index = e->instrument_count > 0 ? 0 : -1;
  atomic_store_explicit(&e->playing, 0, memory_order_relaxed);
  atomic_store_explicit(&e->playhead, 0, memory_order_relaxed);
  for (int _d = 0; _d < DAW_DRUMS; _d++) e->pad_last_step[_d] = -1;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_instrument_count(DawEngine *e) {
  if (!e) return 0;
  return e->instrument_count;
}

/* Installed instrument types shown in the + INSTRUMENT picker (FL-style). */
static const char *const INSTR_TYPE_NAMES[] = {
    "3x Osc",
    "Sub Bass",
};

int daw_engine_instrument_type_count(void) {
  return (int)(sizeof(INSTR_TYPE_NAMES) / sizeof(INSTR_TYPE_NAMES[0]));
}

const char *daw_engine_instrument_type_name(int type) {
  if (type < 0 || type >= daw_engine_instrument_type_count()) return NULL;
  return INSTR_TYPE_NAMES[type];
}

static void instrument_defaults(DawInstrument *in);

static void instrument_defaults_for_type(int type, DawInstrument *in) {
  instrument_defaults(in);
  if (type == DAW_INSTR_TYPE_SUBBASS) {
    /* Sub Bass: sine/triangle low-octave starter. */
    in->wave[0] = 0; /* sine */
    in->wave[1] = 3; /* triangle */
    in->wave[2] = 0;
    in->level[0] = 0.70f;
    in->level[1] = 0.25f;
    in->level[2] = 0.0f;
    in->octave[0] = -1;
    in->octave[1] = -1;
    in->octave[2] = 0;
    in->note = 36; /* C2 */
  }
}

int daw_engine_add_instrument_type(DawEngine *e, int type) {
  if (!e) return -1;
  if (type < 0 || type >= daw_engine_instrument_type_count()) return -1;
  pthread_mutex_lock(&e->lock);
  if (e->instrument_count >= DAW_MAX_INSTR) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  undo_capture(e);
  int idx = e->instrument_count;
  instrument_defaults_for_type(type, &e->instr[idx]);
  memset(e->instr_voices[idx], 0, sizeof(e->instr_voices[idx]));
  e->instr_last_step[idx] = -1;
  snprintf(e->instrument_names[idx], DAW_DRUM_NAME_LEN, "%s %d",
           INSTR_TYPE_NAMES[type], idx + 1);
  e->instrument_count++;
  for (int s = 0; s < DAW_STEPS; s++) e->step_vel[e->cur_pattern][idx][s] = 127;
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
  return idx;
}

int daw_engine_remove_instrument(DawEngine *e, int idx) {
  if (!e || idx < 0 || idx >= e->instrument_count) return -1;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  for (int i = idx; i < e->instrument_count - 1; i++) {
    e->instr[i] = e->instr[i + 1];
    memcpy(e->instr_voices[i], e->instr_voices[i + 1],
           sizeof(e->instr_voices[i]));
    e->instr_last_step[i] = e->instr_last_step[i + 1];
    memcpy(e->instrument_names[i], e->instrument_names[i + 1],
           DAW_DRUM_NAME_LEN);
    memcpy(e->step_vel[e->cur_pattern][i], e->step_vel[e->cur_pattern][i + 1],
           DAW_STEPS);
    /* Also shift step_vel for other pattern slots so undo stays consistent. */
    for (int p = 0; p < DAW_MAX_PATTERNS; p++)
      memcpy(e->step_vel[p][i], e->step_vel[p][i + 1], DAW_STEPS);
  }
  e->instrument_count--;
  memset(&e->instr[e->instrument_count], 0, sizeof(DawInstrument));
  memset(e->instr_voices[e->instrument_count], 0,
         sizeof(e->instr_voices[0]));
  e->instr_last_step[e->instrument_count] = -1;
  e->instrument_names[e->instrument_count][0] = '\0';
  for (int p = 0; p < DAW_MAX_PATTERNS; p++)
    memset(e->step_vel[p][e->instrument_count], 127, DAW_STEPS);
  /* Keep existing display names — do not renumber. */
  for (int i = 0; i < e->instrument_count; i++) e->instr_last_step[i] = -1;
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
  return 0;
}

void daw_engine_instrument_name(DawEngine *e, int idx, char *out, size_t n) {
  if (!out || n == 0) return;
  out[0] = '\0';
  if (!e || idx < 0 || idx >= e->instrument_count) return;
  pthread_mutex_lock(&e->lock);
  snprintf(out, n, "%s", e->instrument_names[idx]);
  pthread_mutex_unlock(&e->lock);
}

static void instrument_defaults(DawInstrument *in) {
  memset(in, 0, sizeof(*in));
  in->wave[0] = 1; /* saw */
  in->wave[1] = 0; /* sine */
  in->wave[2] = 2; /* square */
  in->level[0] = 0.55f;
  in->level[1] = 0.30f;
  in->level[2] = 0.12f;
  in->octave[0] = 0;
  in->octave[1] = 0;
  in->octave[2] = 0;
  in->note = 60; /* C4 */
  in->steps = 0;
}

int daw_engine_add_instrument(DawEngine *e) {
  if (!e) return -1;
  pthread_mutex_lock(&e->lock);
  if (e->instrument_count >= DAW_MAX_INSTR) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  undo_capture(e);
  int idx = e->instrument_count;
  instrument_defaults(&e->instr[idx]);
  memset(e->instr_voices[idx], 0, sizeof(e->instr_voices[idx]));
  e->instr_last_step[idx] = -1;
  snprintf(e->instrument_names[idx], DAW_DRUM_NAME_LEN, "3x Osc %d", idx + 1);
  for (int s = 0; s < DAW_STEPS; s++) e->step_vel[e->cur_pattern][idx][s] = 127;
  e->instrument_count++;
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
  return idx;
}

void daw_engine_get_instrument(DawEngine *e, int idx, DawInstrument *out) {
  if (!e || !out || idx < 0 || idx >= e->instrument_count) return;
  pthread_mutex_lock(&e->lock);
  *out = e->instr[idx];
  out->steps = e->instr_pat_steps[e->cur_pattern][idx];
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_instrument(DawEngine *e, int idx,
                               const DawInstrument *in) {
  if (!e || !in || idx < 0 || idx >= e->instrument_count) return;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  e->instr[idx] = *in;
  e->instr_pat_steps[e->cur_pattern][idx] &= 0xffffu;
  /* steps live in the pattern bank — ignore in->steps for storage */
  for (int o = 0; o < DAW_OSC; o++) {
    if (e->instr[idx].wave[o] < 0 || e->instr[idx].wave[o] > 3)
      e->instr[idx].wave[o] = 0;
    if (e->instr[idx].level[o] < 0.0f) e->instr[idx].level[o] = 0.0f;
    if (e->instr[idx].level[o] > 1.0f) e->instr[idx].level[o] = 1.0f;
    if (e->instr[idx].octave[o] < -2) e->instr[idx].octave[o] = -2;
    if (e->instr[idx].octave[o] > 2) e->instr[idx].octave[o] = 2;
  }
  if (e->instr[idx].note < 36) e->instr[idx].note = 36;
  if (e->instr[idx].note > 84) e->instr[idx].note = 84;
  pthread_mutex_unlock(&e->lock);

  daw_engine_refresh_midi_clips(e);
}

void daw_engine_set_instrument_step(DawEngine *e, int idx, int step, int on) {
  if (!e || idx < 0 || idx >= e->instrument_count || step < 0 ||
      step >= DAW_STEPS)
    return;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  if (on)
    e->instr_pat_steps[e->cur_pattern][idx] |= (1u << step);
  else
    e->instr_pat_steps[e->cur_pattern][idx] &= ~(1u << step);
  e->instr_last_step[idx] = -1;
  pthread_mutex_unlock(&e->lock);

  daw_engine_refresh_midi_clips(e);
}

void daw_engine_preview_instrument(DawEngine *e, int idx) {
  if (!e || idx < 0 || idx >= e->instrument_count) return;
  atomic_fetch_or_explicit(&e->instr_preview, 1u << idx, memory_order_relaxed);
}

void daw_engine_note_on(DawEngine *e, int idx, int note) {
  if (!e || idx < 0 || note < 0 || note > 127) return;
  pthread_mutex_lock(&e->lock);
  if (idx < e->instrument_count)
    poly_note_on(e, idx, note, (int64_t)DAW_RATE * 3600, vel_to_scale(127));
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_note_off(DawEngine *e, int idx) {
  if (!e || idx < 0 || idx >= DAW_MAX_INSTR) return;
  pthread_mutex_lock(&e->lock);
  if (idx < e->instrument_count) poly_all_off(e, idx);
  pthread_mutex_unlock(&e->lock);
}

int daw_engine_active_voices(DawEngine *e, int idx) {
  if (!e || idx < 0 || idx >= e->instrument_count) return 0;
  pthread_mutex_lock(&e->lock);
  int n = 0;
  for (int i = 0; i < DAW_POLY; i++)
    if (e->instr_voices[idx][i].active && e->instr_voices[idx][i].gate)
      n++;
  pthread_mutex_unlock(&e->lock);
  return n;
}

static void midi_ring_push(DawEngine *e, uint8_t on, uint8_t note,
                           uint8_t velocity, uint8_t pad) {
  unsigned head = atomic_load_explicit(&e->midi_ring_head, memory_order_relaxed);
  unsigned tail = atomic_load_explicit(&e->midi_ring_tail, memory_order_acquire);
  if ((head - tail) >= DAW_MIDI_RING) {
    atomic_fetch_add_explicit(&e->midi_ring_drops, 1, memory_order_relaxed);
    return;
  }
  DawMidiEv *slot = &e->midi_ring[head % DAW_MIDI_RING];
  slot->on = on;
  slot->note = note;
  slot->velocity = velocity;
  slot->pad = pad;
  atomic_store_explicit(&e->midi_ring_head, head + 1, memory_order_release);
}

void daw_engine_midi_note_on(DawEngine *e, int note, int velocity) {
  if (!e || note < 0 || note > 127) return;
  if (velocity < 1) velocity = 1;
  if (velocity > 127) velocity = 127;
  uint8_t pad = 0;
  if (e->active_kind == DAW_CH_DRUM && e->active_index >= 0 &&
      e->active_index < DAW_DRUMS)
    pad = (uint8_t)e->active_index;
  midi_ring_push(e, 1, (uint8_t)note, (uint8_t)velocity, pad);
}

void daw_engine_midi_note_off(DawEngine *e, int note) {
  if (!e || note < 0 || note > 127) return;
  midi_ring_push(e, 0, (uint8_t)note, 0, 0);
}

void daw_engine_set_active_channel(DawEngine *e, int kind, int index) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  e->active_kind = kind == DAW_CH_DRUM ? DAW_CH_DRUM : DAW_CH_INSTRUMENT;
  e->active_index = index;
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_active_channel(DawEngine *e, int *kind, int *index) {
  if (!e) return;
  if (kind) *kind = e->active_kind;
  if (index) *index = e->active_index;
}

int daw_engine_pattern_note_count(DawEngine *e, int instr) {
  if (!e || instr < 0 || instr >= DAW_MAX_INSTR) return 0;
  return e->pat_note_count[e->cur_pattern][instr];
}

int daw_engine_pattern_note_get(DawEngine *e, int instr, int i, DawNote *out) {
  if (!e || instr < 0 || instr >= DAW_MAX_INSTR || !out) return -1;
  if (i < 0 || i >= e->pat_note_count[e->cur_pattern][instr]) return -1;
  *out = e->pat_notes[e->cur_pattern][instr][i];
  return 0;
}

int daw_engine_pattern_note_add(DawEngine *e, int instr, const DawNote *n) {
  if (!e || !n || instr < 0 || instr >= DAW_MAX_INSTR) return -1;
  pthread_mutex_lock(&e->lock);
  int p = e->cur_pattern;
  int c = e->pat_note_count[p][instr];
  if (c >= DAW_MAX_NOTES) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  undo_capture(e);
  e->pat_notes[p][instr][c] = *n;
  if (e->pat_notes[p][instr][c].length == 0) e->pat_notes[p][instr][c].length = 1;
  if (e->pat_notes[p][instr][c].velocity == 0)
    e->pat_notes[p][instr][c].velocity = 100;
  e->pat_note_count[p][instr] = c + 1;
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
  return 0;
}

int daw_engine_pattern_note_remove(DawEngine *e, int instr, int i) {
  if (!e || instr < 0 || instr >= DAW_MAX_INSTR) return -1;
  pthread_mutex_lock(&e->lock);
  int p = e->cur_pattern;
  int c = e->pat_note_count[p][instr];
  if (i < 0 || i >= c) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  undo_capture(e);
  memmove(&e->pat_notes[p][instr][i], &e->pat_notes[p][instr][i + 1],
          (size_t)(c - i - 1) * sizeof(DawNote));
  e->pat_note_count[p][instr] = c - 1;
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
  return 0;
}

void daw_engine_pattern_clear_notes(DawEngine *e, int instr) {
  if (!e || instr < 0 || instr >= DAW_MAX_INSTR) return;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  e->pat_note_count[e->cur_pattern][instr] = 0;
  pthread_mutex_unlock(&e->lock);

  daw_engine_refresh_midi_clips(e);
}

uint32_t daw_engine_quantize_tick(uint32_t tick, int mode) {
  uint32_t grid;
  switch (mode) {
  case 1: grid = DAW_PPQ / 4; break; /* 1/16 = 120 */
  case 2: grid = DAW_PPQ / 2; break; /* 1/8  = 240 */
  default: return tick;
  }
  if (grid == 0) return tick;
  return (tick + grid / 2) / grid * grid;
}

int daw_engine_midi_clip_count(DawEngine *e) {
  return e ? e->midi_clip_count : 0;
}

static int midi_clip_overlaps(DawEngine *e, int track, int64_t start,
                              int64_t len, int skip_idx);

int daw_engine_midi_clip_get(DawEngine *e, int i, DawMidiClip *out) {
  if (!e || !out || i < 0 || i >= e->midi_clip_count) return -1;
  *out = e->midi_clips[i];
  return 0;
}

int daw_engine_midi_clip_add(DawEngine *e, const DawMidiClip *c) {
  if (!e || !c) return -1;
  pthread_mutex_lock(&e->lock);
  if (e->midi_clip_count >= DAW_MAX_MIDI_CLIPS) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  /* Overlap reject on add. */
  if (c->track >= 0 && c->track < DAW_MAX_TRACKS &&
      midi_clip_overlaps(e, c->track, c->start_frame, c->len_frames, -1)) {
    pthread_mutex_unlock(&e->lock);
    return -2;
  }
  undo_capture(e);
  e->midi_clips[e->midi_clip_count] = *c;
  if (e->midi_clips[e->midi_clip_count].note_count > DAW_MAX_NOTES)
    e->midi_clips[e->midi_clip_count].note_count = DAW_MAX_NOTES;
  e->midi_clip_count++;
  pthread_mutex_unlock(&e->lock);
  return e->midi_clip_count - 1;
}

int daw_engine_midi_clip_remove(DawEngine *e, int i) {
  if (!e || i < 0 || i >= e->midi_clip_count) return -1;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  memmove(&e->midi_clips[i], &e->midi_clips[i + 1],
          (size_t)(e->midi_clip_count - i - 1) * sizeof(DawMidiClip));
  e->midi_clip_count--;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

void daw_engine_midi_clip_clear(DawEngine *e) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  e->midi_clip_count = 0;
  pthread_mutex_unlock(&e->lock);
}

int daw_engine_pattern_count(void) { return DAW_MAX_PATTERNS; }

int daw_engine_cur_pattern(DawEngine *e) {
  return e ? e->cur_pattern : 0;
}

int daw_engine_set_pattern(DawEngine *e, int idx) {
  if (!e || idx < 0 || idx >= DAW_MAX_PATTERNS) return -1;
  pthread_mutex_lock(&e->lock);
  e->cur_pattern = idx;
  for (int i = 0; i < DAW_MAX_INSTR; i++) e->instr_last_step[i] = -1;
  for (int d = 0; d < DAW_DRUMS; d++) e->pad_last_step[d] = -1;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_copy_pattern(DawEngine *e, int src, int dst) {
  if (!e || src < 0 || src >= DAW_MAX_PATTERNS || dst < 0 ||
      dst >= DAW_MAX_PATTERNS || src == dst)
    return -1;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  memcpy(e->drum_pat[dst], e->drum_pat[src], sizeof(e->drum_pat[0]));
  memcpy(e->instr_pat_steps[dst], e->instr_pat_steps[src],
         sizeof(e->instr_pat_steps[0]));
  memcpy(e->pat_note_count[dst], e->pat_note_count[src],
         sizeof(e->pat_note_count[0]));
  memcpy(e->step_vel[dst], e->step_vel[src], sizeof(e->step_vel[0]));
  for (int i = 0; i < DAW_MAX_INSTR; i++)
    memcpy(e->pat_notes[dst][i], e->pat_notes[src][i],
           sizeof(DawNote) * (size_t)e->pat_note_count[src][i]);
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
  return 0;
}

int daw_engine_clear_pattern_slot(DawEngine *e, int idx) {
  if (!e || idx < 0 || idx >= DAW_MAX_PATTERNS) return -1;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  memset(e->drum_pat[idx], 0, sizeof(e->drum_pat[0]));
  memset(e->instr_pat_steps[idx], 0, sizeof(e->instr_pat_steps[0]));
  memset(e->pat_note_count[idx], 0, sizeof(e->pat_note_count[0]));
  memset(e->step_vel[idx], 127, sizeof(e->step_vel[0]));
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
  return 0;
}

/* Does [start, start+len) overlap another MIDI clip on `track`? */
static int midi_clip_overlaps(DawEngine *e, int track, int64_t start,
                              int64_t len, int skip_idx) {
  int64_t a0 = start;
  int64_t a1 = start + (len > 0 ? len : 1);
  for (int i = 0; i < e->midi_clip_count; i++) {
    if (i == skip_idx) continue;
    if (e->midi_clips[i].track != track) continue;
    int64_t b0 = e->midi_clips[i].start_frame;
    int64_t b1 = b0 + (e->midi_clips[i].len_frames > 0 ? e->midi_clips[i].len_frames : 1);
    if (a0 < b1 && b0 < a1) return 1;
  }
  return 0;
}

/* Rebuild stored notes for a live-linked clip from its source pattern. */
static int fill_clip_notes_from_pattern(DawEngine *e, DawMidiClip *mc, int p) {
  if (p < 0 || p >= DAW_MAX_PATTERNS) return -1;
  int n = 0;
  uint32_t max_tick = 0;
  memset(mc->notes, 0, sizeof(mc->notes));
  for (int i = 0; i < e->instrument_count && n < DAW_MAX_NOTES; i++) {
    int ncount = e->pat_note_count[p][i];
    unsigned steps = e->instr_pat_steps[p][i];
    /* Note lists AND step hits both feed the clip (keeps PAT/playlist
       in sync when the user mixes piano-roll notes and the step grid). */
    for (int k = 0; k < ncount && n < DAW_MAX_NOTES; k++) {
      mc->notes[n] = e->pat_notes[p][i][k];
      mc->notes[n].flags =
          (uint8_t)((mc->notes[n].flags & ~DAW_NOTE_F_CH_MASK) |
                    (i & DAW_NOTE_F_CH_MASK));
      if (mc->notes[n].velocity < 1) mc->notes[n].velocity = 127;
      uint32_t end = mc->notes[n].tick +
                     (uint32_t)(mc->notes[n].length ? mc->notes[n].length : 1) *
                         (DAW_PPQ / 4);
      if (end > max_tick) max_tick = end;
      n++;
    }
    if (steps) {
      int base_note = e->instr[i].note;
      if (base_note < 1) base_note = 60;
      for (int s = 0; s < DAW_STEPS && n < DAW_MAX_NOTES; s++) {
        if (!(steps & (1u << s))) continue;
        int sv = e->step_vel[p][i][s];
        if (sv < 1) sv = 127;
        mc->notes[n].tick = (uint32_t)s * (DAW_PPQ / 4);
        mc->notes[n].note = (uint8_t)base_note;
        mc->notes[n].velocity = (uint8_t)sv;
        mc->notes[n].length = 1;
        mc->notes[n].flags = (uint8_t)(i & DAW_NOTE_F_CH_MASK);
        uint32_t end = mc->notes[n].tick + (uint32_t)(DAW_PPQ / 4);
        if (end > max_tick) max_tick = end;
        n++;
      }
    }
  }
  for (int d = 0; d < DAW_DRUMS && n < DAW_MAX_NOTES; d++) {
    unsigned steps = e->drum_pat[p][d];
    for (int s = 0; s < DAW_STEPS && n < DAW_MAX_NOTES; s++) {
      if (!(steps & (1u << s))) continue;
      mc->notes[n].tick = (uint32_t)s * (DAW_PPQ / 4);
      mc->notes[n].note = (uint8_t)d;
      mc->notes[n].velocity = 127;
      mc->notes[n].length = 1;
      mc->notes[n].flags = (uint8_t)(DAW_NOTE_F_DRUM | (d & DAW_NOTE_F_CH_MASK));
      uint32_t end = mc->notes[n].tick + (uint32_t)(DAW_PPQ / 4);
      if (end > max_tick) max_tick = end;
      n++;
    }
  }
  mc->note_count = n;
  uint32_t bar_ticks = DAW_PPQ * 4;
  if (max_tick < bar_ticks) max_tick = bar_ticks;
  double bpm = e->bpm > 0 ? (double)e->bpm : 120.0;
  mc->len_frames =
      (int64_t)((double)max_tick / DAW_PPQ * (60.0 / bpm) * (double)DAW_RATE);
  if (mc->len_frames < DAW_RATE / 8) mc->len_frames = DAW_RATE / 8;
  return n;
}

/* Paste active pattern as ONE playlist MIDI clip (live-linked to pattern).
   Returns 1 on success, 0 if empty, -1 on error, -2 if it would overlap. */
int daw_engine_paste_pattern_as_midi(DawEngine *e, int64_t start_frame,
                                     int track) {
  if (!e) return -1;
  if (track < 0) track = 0;
  if (track >= DAW_MAX_TRACKS) track = DAW_MAX_TRACKS - 1;
  pthread_mutex_lock(&e->lock);
  int p = e->cur_pattern;

  /* Probe length first so we can reject overlaps (no stacking). */
  DawMidiClip tmp;
  memset(&tmp, 0, sizeof(tmp));
  tmp.start_frame = start_frame;
  tmp.track = track;
  tmp.pattern_idx = p;
  int n = fill_clip_notes_from_pattern(e, &tmp, p);
  if (n <= 0) {
    pthread_mutex_unlock(&e->lock);
    return 0;
  }

  /* Replace a clip that starts at the same frame (re-paste). */
  int replace_idx = -1;
  for (int i = 0; i < e->midi_clip_count; i++) {
    if (e->midi_clips[i].track == track &&
        e->midi_clips[i].start_frame == start_frame) {
      replace_idx = i;
      break;
    }
  }
  if (midi_clip_overlaps(e, track, start_frame, tmp.len_frames, replace_idx)) {
    pthread_mutex_unlock(&e->lock);
    return -2;
  }

  if (replace_idx >= 0) {
    undo_capture(e);
    e->midi_clips[replace_idx] = tmp;
    pthread_mutex_unlock(&e->lock);
    return 1;
  }
  if (e->midi_clip_count >= DAW_MAX_MIDI_CLIPS) {
    pthread_mutex_unlock(&e->lock);
    return -1;
  }
  undo_capture(e);
  e->midi_clips[e->midi_clip_count] = tmp;
  e->midi_clip_count++;
  pthread_mutex_unlock(&e->lock);
  return 1;
}

/* Keep live-linked clips in sync when the source pattern is edited. */
void daw_engine_refresh_midi_clips(DawEngine *e) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  for (int i = 0; i < e->midi_clip_count; i++) {
    DawMidiClip *mc = &e->midi_clips[i];
    if (mc->pattern_idx < 0) continue;
    fill_clip_notes_from_pattern(e, mc, mc->pattern_idx);
  }
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_set_play_mode(DawEngine *e, int mode) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  e->play_mode = mode ? 1 : 0;
  for (int i = 0; i < DAW_MAX_INSTR; i++) e->instr_last_step[i] = -1;
  for (int d = 0; d < DAW_DRUMS; d++) e->pad_last_step[d] = -1;
  pthread_mutex_unlock(&e->lock);
}

int daw_engine_play_mode(DawEngine *e) {
  return e ? e->play_mode : 0;
}

int daw_engine_delete_midi_clip(DawEngine *e, int idx) {
  if (!e || idx < 0 || idx >= e->midi_clip_count) return -1;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  memmove(&e->midi_clips[idx], &e->midi_clips[idx + 1],
          (size_t)(e->midi_clip_count - idx - 1) * sizeof(DawMidiClip));
  e->midi_clip_count--;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

int daw_engine_move_midi_clip(DawEngine *e, int idx, int64_t new_start,
                              int new_track) {
  if (!e || idx < 0 || idx >= e->midi_clip_count) return -1;
  if (new_start < 0) new_start = 0;
  pthread_mutex_lock(&e->lock);
  int track = e->midi_clips[idx].track;
  if (new_track >= 0 && new_track < DAW_MAX_TRACKS) track = new_track;
  /* Overlap reject on move (skip self). */
  if (midi_clip_overlaps(e, track, new_start, e->midi_clips[idx].len_frames,
                         idx)) {
    pthread_mutex_unlock(&e->lock);
    return -2;
  }
  undo_capture(e);
  e->midi_clips[idx].start_frame = new_start;
  e->midi_clips[idx].track = track;
  pthread_mutex_unlock(&e->lock);
  return 0;
}

/* ---------- Undo / redo ---------- */

int daw_engine_can_undo(DawEngine *e) { return e && e->undo_count > 0 ? 1 : 0; }
int daw_engine_can_redo(DawEngine *e) { return e && e->redo_count > 0 ? 1 : 0; }

int daw_engine_undo(DawEngine *e) {
  if (!e) return 0;
  pthread_mutex_lock(&e->lock);
  if (e->undo_count <= 0) {
    pthread_mutex_unlock(&e->lock);
    return 0;
  }
  /* Push current state onto redo. */
  if (e->redo_count < DAW_UNDO_DEPTH) {
    undo_snap_save(&e->redo_stack[e->redo_count], e);
    e->redo_count++;
  }
  e->undo_count--;
  undo_snap_restore(e, &e->undo_stack[e->undo_count]);
  undo_snap_free(&e->undo_stack[e->undo_count]);
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
  return 1;
}

int daw_engine_redo(DawEngine *e) {
  if (!e) return 0;
  pthread_mutex_lock(&e->lock);
  if (e->redo_count <= 0) {
    pthread_mutex_unlock(&e->lock);
    return 0;
  }
  /* Push current state onto undo. */
  if (e->undo_count < DAW_UNDO_DEPTH) {
    undo_snap_save(&e->undo_stack[e->undo_count], e);
    e->undo_count++;
  }
  e->redo_count--;
  undo_snap_restore(e, &e->redo_stack[e->redo_count]);
  undo_snap_free(&e->redo_stack[e->redo_count]);
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
  return 1;
}

/* ---------- Loop region ---------- */

void daw_engine_set_loop(DawEngine *e, int on, int64_t start_frame,
                         int64_t end_frame) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  e->loop_on = !!on;
  e->loop_start = start_frame > 0 ? start_frame : 0;
  e->loop_end = end_frame;
  if (e->loop_end < e->loop_start + 1) e->loop_end = e->loop_start + 1;
  pthread_mutex_unlock(&e->lock);
}

void daw_engine_get_loop(DawEngine *e, int *on, int64_t *start_frame,
                         int64_t *end_frame) {
  if (!e) return;
  if (on) *on = e->loop_on;
  if (start_frame) *start_frame = e->loop_start;
  if (end_frame) *end_frame = e->loop_end;
}

/* ---------- Metronome ---------- */

void daw_engine_set_metronome(DawEngine *e, int on) {
  if (!e) return;
  pthread_mutex_lock(&e->lock);
  e->metronome_on = !!on;
  if (!e->metronome_on) e->metro.active = 0;
  pthread_mutex_unlock(&e->lock);
}

int daw_engine_metronome(DawEngine *e) { return e ? e->metronome_on : 0; }

/* ---------- Per-step velocity ---------- */

void daw_engine_set_step_vel(DawEngine *e, int instr, int step, int vel) {
  if (!e || instr < 0 || instr >= DAW_MAX_INSTR || step < 0 ||
      step >= DAW_STEPS)
    return;
  if (vel < 1) vel = 1;
  if (vel > 127) vel = 127;
  pthread_mutex_lock(&e->lock);
  undo_capture(e);
  e->step_vel[e->cur_pattern][instr][step] = (uint8_t)vel;
  pthread_mutex_unlock(&e->lock);
  daw_engine_refresh_midi_clips(e);
}

int daw_engine_step_vel(DawEngine *e, int instr, int step) {
  if (!e || instr < 0 || instr >= DAW_MAX_INSTR || step < 0 ||
      step >= DAW_STEPS)
    return 127;
  int v = e->step_vel[e->cur_pattern][instr][step];
  return v >= 1 ? v : 127;
}

static int write_wav_header(FILE *f, uint32_t frames) {
  uint32_t data_bytes = frames * DAW_CHANNELS * 2;
  return write_bytes(f, "RIFF", 4) || write_u32(f, 36 + data_bytes) ||
         write_bytes(f, "WAVE", 4) || write_bytes(f, "fmt ", 4) ||
         write_u32(f, 16) || write_u16(f, 1) || write_u16(f, DAW_CHANNELS) ||
         write_u32(f, DAW_RATE) || write_u32(f, DAW_RATE * DAW_CHANNELS * 2) ||
         write_u16(f, DAW_CHANNELS * 2) || write_u16(f, 16) ||
         write_bytes(f, "data", 4) || write_u32(f, data_bytes);
}

int daw_engine_export_wav(DawEngine *e, const char *path, char *err,
                          size_t errlen) {
  DawTrack tracks[DAW_MAX_TRACKS];
  uint16_t pattern[DAW_DRUMS];
  unsigned pat_steps[DAW_MAX_INSTR];
  uint8_t pat_step_vel[DAW_MAX_INSTR][DAW_STEPS];
  int bpm, track_count;
  float drum_volume, master_volume;
  DrumKit kits[DAW_KITS];
  int pad_kit[DAW_DRUMS], pad_sound[DAW_DRUMS], pad_last_step[DAW_DRUMS];
  for (int d = 0; d < DAW_DRUMS; d++) pad_last_step[d] = -1;
  DawInstrument instr[DAW_MAX_INSTR];
  SynthVoice ivoice[DAW_MAX_INSTR][DAW_POLY];
  int ilast[DAW_MAX_INSTR];
  int instr_count;
  DawMidiClip clips[DAW_MAX_MIDI_CLIPS];
  int clip_count;

  pthread_mutex_lock(&e->lock);
  bpm = e->bpm;
  track_count = e->track_count;
  drum_volume = e->drum_volume;
  master_volume = e->master_volume;
  memcpy(pattern, e->drum_pat[e->cur_pattern], sizeof(pattern));
  memcpy(pat_steps, e->instr_pat_steps[e->cur_pattern], sizeof(pat_steps));
  memcpy(pat_step_vel, e->step_vel[e->cur_pattern], sizeof(pat_step_vel));
  memcpy(tracks, e->track, sizeof(tracks));
  memcpy(kits, e->kits, sizeof(kits));
  memcpy(pad_kit, e->pad_kit, sizeof(pad_kit));
  memcpy(pad_sound, e->pad_sound, sizeof(pad_sound));
  instr_count = e->instrument_count;
  memcpy(instr, e->instr, sizeof(instr));
  memcpy(ivoice, e->instr_voices, sizeof(ivoice));
  memcpy(ilast, e->instr_last_step, sizeof(ilast));
  clip_count = e->midi_clip_count;
  memcpy(clips, e->midi_clips, sizeof(DawMidiClip) * (size_t)clip_count);
  pthread_mutex_unlock(&e->lock);
  dsp_flush_denormals();
  for (int i = 0; i < DAW_MAX_INSTR; i++) ilast[i] = -1;

  int64_t song_frames = song_frames_for_settings(bpm, tracks, track_count);
  if (song_frames < 0) song_frames = 0;
  int64_t total_frames = song_frames + WAV_TAIL_FRAMES;
  if (total_frames > (int64_t)UINT32_MAX / (DAW_CHANNELS * 2)) {
    set_error(err, errlen, "Song is too long to export");
    return -1;
  }

  FILE *f = fopen(path, "wb");
  if (!f) {
    snprintf(err, errlen, "Cannot write %s: %s", path, strerror(errno));
    return -1;
  }
  if (write_wav_header(f, (uint32_t)total_frames) < 0) {
    fclose(f);
    unlink(path);
    set_error(err, errlen, "Failed while writing WAV header");
    return -1;
  }

  float pan_l[DAW_MAX_TRACKS], pan_r[DAW_MAX_TRACKS];
  int any_solo = 0;
  for (int t = 0; t < track_count; t++)
    if (tracks[t].solo) any_solo = 1;
  for (int t = 0; t < track_count; t++) {
    float a = (clampf(tracks[t].pan, -1.0f, 1.0f) + 1.0f) * HALF_PI * 0.5f;
    pan_l[t] = cosf(a);
    pan_r[t] = sinf(a);
  }

  int16_t buffer[4096 * DAW_CHANNELS];
  uint32_t buffered = 0;
  int write_error = 0;

  for (int64_t pos = 0; pos < total_frames && !write_error; pos++) {
    float ds = drums_render_ctx(kits, pad_kit, pad_sound, pad_last_step,
                                pattern, bpm, pos, pos < song_frames);
    float left = ds * drum_volume;
    float right = ds * drum_volume;
    int follow = pos < song_frames;
    if (follow && instr_count > 0) {
      int64_t step_frames = ((int64_t)DAW_RATE * 60) / ((int64_t)bpm * 4);
      if (step_frames < 1) step_frames = 1;
      int step = (int)((pos / step_frames) % DAW_STEPS);
      for (int i = 0; i < instr_count; i++) {
        if (step != ilast[i]) {
          if (pat_steps[i] & (1u << step)) {
            SynthVoice *pool = ivoice[i];
            SynthVoice *v = &pool[0];
            for (int vi = 0; vi < DAW_POLY; vi++)
              if (!pool[vi].active) { v = &pool[vi]; break; }
            int sv = pat_step_vel[i][step];
            if (sv < 1) sv = 127;
            synth_voice_trigger(v, step_frames * 7 / 8, instr[i].note);
            v->vel_scale = vel_to_scale(sv);
          }
          ilast[i] = step;
        }
      }
    }
    /* MIDI clips — same note window + gate truncate as live playback. */
    if (follow) {
      for (int c = 0; c < clip_count; c++) {
        const DawMidiClip *mc = &clips[c];
        if (pos < mc->start_frame ||
            pos >= mc->start_frame + mc->len_frames)
          continue;
        int64_t rel = pos - mc->start_frame;
        double bpm_clip = bpm > 0 ? (double)bpm : 120.0;
        double tick_d = (double)rel / DAW_RATE * bpm_clip / 60.0 * DAW_PPQ;
        int64_t prev_rel = rel - 1;
        double prev_tick =
            prev_rel >= 0
                ? (double)prev_rel / DAW_RATE * bpm_clip / 60.0 * DAW_PPQ
                : -1.0;
        for (int n = 0; n < mc->note_count; n++) {
          const DawNote *dn = &mc->notes[n];
          if (!((double)dn->tick > prev_tick && (double)dn->tick <= tick_d))
            continue;
          if (dn->flags & DAW_NOTE_F_DRUM) {
            int pad = dn->flags & DAW_NOTE_F_CH_MASK;
            if (pad >= 0 && pad < DAW_DRUMS)
              atomic_fetch_or_explicit(&e->preview_mask, 1u << pad,
                                       memory_order_relaxed);
            continue;
          }
          int idx;
          if (dn->flags & DAW_NOTE_F_CH_MASK)
            idx = dn->flags & DAW_NOTE_F_CH_MASK;
          else if (mc->instrument >= 0)
            idx = mc->instrument;
          else
            continue;
          if (idx < 0 || idx >= instr_count) continue;
          int64_t gate =
              (int64_t)(dn->length ? dn->length : 1) * (DAW_PPQ / 4);
          double bpm_g = bpm > 0 ? (double)bpm : 120.0;
          int64_t gate_frames = (int64_t)((double)gate / DAW_PPQ *
                                          (60.0 / bpm_g) * (double)DAW_RATE);
          if (gate_frames < 64) gate_frames = 64;
          int64_t remain = mc->start_frame + mc->len_frames - pos;
          if (remain > 0 && gate_frames > remain) gate_frames = remain;
          if (gate_frames < 1) gate_frames = 1;
          SynthVoice *pool = ivoice[idx];
          SynthVoice *v = &pool[0];
          for (int vi = 0; vi < DAW_POLY; vi++)
            if (!pool[vi].active) { v = &pool[vi]; break; }
          synth_voice_trigger(v, gate_frames, dn->note);
          v->vel_scale = vel_to_scale(dn->velocity);
        }
      }
    }
    float is = 0.0f;
    for (int i = 0; i < instr_count; i++)
      for (int vi = 0; vi < DAW_POLY; vi++)
        is += synth_voice_render(&instr[i], &ivoice[i][vi]);
    left += is;
    right += is;
    mix_track_sample(tracks, track_count, pan_l, pan_r, any_solo, pos, &left,
                     &right);
    left = soft_limit(left * master_volume);
    right = soft_limit(right * master_volume);
    buffer[buffered * 2] = (int16_t)(left * 32767.0f);
    buffer[buffered * 2 + 1] = (int16_t)(right * 32767.0f);
    buffered++;
    if (buffered == 4096) {
      if (write_bytes(f, buffer, buffered * DAW_CHANNELS * sizeof(int16_t)) < 0)
        write_error = 1;
      buffered = 0;
    }
  }
  if (!write_error && buffered > 0 &&
      write_bytes(f, buffer, buffered * DAW_CHANNELS * sizeof(int16_t)) < 0)
    write_error = 1;
  if (fclose(f) != 0) write_error = 1;
  if (write_error) {
    unlink(path);
    set_error(err, errlen, "Failed while writing WAV data");
    return -1;
  }
  return 0;
}
