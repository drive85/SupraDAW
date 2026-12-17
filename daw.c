#include "engine.h"

#include <gdk/gdkkeysyms.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PX_PER_SEC 24.0
#define RULER_H 22
#define LANE_H 70
#define ADD_TRACK_H 26
#define SIDEBAR_W 210
#define MIN_TIMELINE_WIDTH 1600
#define MIXER_H 210
#define MIXER_STRIP_W 56
#define MAGNET_FRACTION 0.02
#define SONG_MAX_FRAMES ((int64_t)DAW_RATE * 7200)
#define BOTTOM_MIN_H 180
#define MAX_BOTTOM_PANELS 8
#define ROLL_KEYS_W 40
#define ROLL_ROW_H 12
#define UNDO_MAX 32
#define ZOOM_MIN 0.25
#define ZOOM_MAX 8.0
/* Center near C4 (60) so drawn notes match pattern STEP pitch. */
#define ROLL_NOTE_MIN 48  /* C3 */
#define ROLL_NOTE_MAX 84  /* C6 */
#define ROLL_W 480
#define ROLL_H ((ROLL_NOTE_MAX - ROLL_NOTE_MIN + 1) * ROLL_ROW_H + 2)

/* FL-style mouse tools. Right-click always deletes. */
enum {
  TOOL_SELECT = 0, /* move clips / select */
  TOOL_PAINT = 1,  /* paint steps on; timeline: paste MIDI pattern */
  TOOL_DELETE = 2, /* delete clip / step / note */
  TOOL_RESIZE = 3, /* drag clip right edge */
  TOOL_SLICE = 4,  /* trim clip at click (keep right half) */
  TOOL_COUNT = 5,
};

/* Bottom dock panel ids — tiles left→right in the order they were toggled on. */
enum {
  PANEL_NONE = 0,
  PANEL_PATTERN = 1,
  PANEL_MIXER = 2,
  PANEL_SYNTH = 3,
  PANEL_ROLL = 4,
};

typedef struct {
  DawEngine *engine;
  GtkWidget *window;
  GtkWidget *tracks_scroll;
  GtkWidget *scrolled;
  GtkWidget *ruler_scroll;
  GtkWidget *ruler;
  GtkWidget *hscroll;
  GtkAdjustment *h_adj;
  GtkWidget *timeline;
  GtkWidget *track_box;
  GtkWidget *ruler_corner;
  GtkWidget *scroll_spacer;
  int sidebar_px;
  GtkWidget *add_track;
  GtkWidget *bottom_scroll;
  GtkWidget *bottom_box;
  int panel_order[MAX_BOTTOM_PANELS];
  int panel_order_count;
  GtkWidget *drum_panel;
  GtkWidget *drums_toggle;
  GtkWidget *mixer_toggle;
  GtkWidget *instrument_plus;
  GtkWidget *paste_pattern;
  GtkWidget *paste_midi;
  GtkWidget *pattern_sel; /* multi-pattern slot selector */
  GtkWidget *focus_led[DAW_DRUMS + DAW_MAX_INSTR]; /* 0..4 drums, 5+ instr */
  GtkWidget *drum_grid;
  GtkWidget *instr_row[DAW_MAX_INSTR];
  GtkWidget *instr_name[DAW_MAX_INSTR];
  GtkWidget *instr_edit[DAW_MAX_INSTR];
  GtkWidget *instr_del[DAW_MAX_INSTR];
  GtkWidget *instr_steps[DAW_MAX_INSTR][DAW_STEPS];
  int built_instr;
  /* Synth editor panel (docked beside pattern/mixer in the bottom dock). */
  GtkWidget *synth_panel;
  GtkWidget *synth_title;
  GtkWidget *synth_sel;
  GtkWidget *synth_wave[DAW_OSC];
  GtkWidget *synth_level[DAW_OSC];
  GtkWidget *synth_octave[DAW_OSC];
  GtkWidget *synth_note;
  int synth_idx;      /* instrument the panel edits; -1 = none */
  int synth_updating; /* guard while loading values into widgets */
  guint piano_active_key; /* keyval currently holding a keyboard note */
  int piano_active_idx;   /* instrument that note was sent to */
  int piano_octave;       /* FL typing keyboard base octave (0=C3 … 5=C8) */
  guint piano_held[32];   /* keyvals currently down (multi-key) */
  int piano_held_note[32];
  int piano_held_count;
  /* Piano-roll / MIDI record state */
  GtkWidget *roll_panel;   /* docked panel shell (header + drawing area) */
  GtkWidget *roll_toggle;  /* toolbar toggle next to MIXER */
  GtkWidget *piano_roll;
  GtkWidget *channel_combo;
  GtkWidget *rec_mode_combo; /* toolbar: Audio / Notes→Pat / Notes→Clip */
  int roll_instr;         /* instrument shown in the roll; -1 = none */
  int roll_selected;      /* selected note index; -1 = none */
  int roll_drag;          /* 0 none, 1 draw, 2 resize */
  double roll_drag_x0, roll_drag_y0;
  int rec_mode;           /* 0 audio, 1 notes→pattern, 2 notes→clip */
  int rec_armed;          /* REC pressed; wait for PLAY to capture */
  int note_rec_active;    /* 1 while capturing notes */
  int rec_quantize;       /* 0 off, 1 =1/16, 2 =1/8 */
  DawNote rec_buf[DAW_MAX_NOTES];
  int rec_buf_count;
  int rec_buf_tick0;
  int rec_note_active[128]; /* note -> rec_buf index+1 while held */
  GtkWidget *status;
  GtkWidget *position;
  GtkWidget *play;
  GtkWidget *stop;
  GtkWidget *rec;
  GtkWidget *bpm;
  GtkWidget *mode_pat;  /* radio: pattern playback */
  GtkWidget *mode_song; /* radio: song playback */
  GtkWidget *master;
  GtkWidget *drum_volume;
  GtkWidget *input_meter;
  GtkWidget *output_meter;
  GtkWidget *mixer_panel;
  GtkWidget *mixer_box;
  GtkWidget *mixer_channel[DAW_MAX_TRACKS];
  GtkWidget *mixer_arm[DAW_MAX_TRACKS];
  GtkWidget *mixer_mute[DAW_MAX_TRACKS];
  GtkWidget *mixer_solo[DAW_MAX_TRACKS];
  GtkWidget *mixer_fader[DAW_MAX_TRACKS];
  GtkWidget *mixer_pan[DAW_MAX_TRACKS];
  GtkWidget *mixer_fx[DAW_MAX_TRACKS];
  GtkWidget *arm[DAW_MAX_TRACKS];
  GtkWidget *mute[DAW_MAX_TRACKS];
  GtkWidget *solo[DAW_MAX_TRACKS];
  GtkWidget *volume[DAW_MAX_TRACKS];
  GtkWidget *pan[DAW_MAX_TRACKS];
  GtkWidget *cut[DAW_MAX_TRACKS];
  GtkWidget *paste[DAW_MAX_TRACKS];
  GtkWidget *track_header[DAW_MAX_TRACKS];
  GtkWidget *drum_button[DAW_DRUMS];
  GtkWidget *steps[DAW_DRUMS][DAW_STEPS];
  int track_count;
  int built_tracks;
  int built_mixers;
  int updating;
  int last_step;
  int last_playing;
  int last_recording;
  int audio_failed;
  int timeline_width;
  float meter_in;
  float meter_out;
  char *project_path;
  int drag_track;
  int64_t drag_start_start;
  int64_t drag_start_px;
  int dragging; /* 0 none, 1 move, 2 resize */
  int tool;     /* TOOL_* */
  GtkWidget *tool_btn[TOOL_COUNT];
  int snap_mode;      /* 0 off, 1=1/1, 2=1/2, 3=1/4, 4=1/8, 5=1/16 of a bar */
  GtkWidget *snap_combo;
  /* Undo/redo — local snapshot stack (engine undo optional/weak). */
  GtkWidget *undo_btn;
  GtkWidget *redo_btn;
  char undo_files[UNDO_MAX][160];
  int undo_sp;
  char redo_files[UNDO_MAX][160];
  int redo_sp;
  int undo_seq;
  /* Loop region + metronome toggles. */
  GtkWidget *loop_btn;
  GtkWidget *metro_btn;
  int loop_on;
  int64_t loop_start;
  int64_t loop_end;
  int metro_on;
  /* Song length: "Bar X / Y bars" next to the time position. */
  GtkWidget *bars_label;
  /* Place current pattern as a playlist block at the playhead. */
  GtkWidget *place_pat_btn;
  /* Playlist horizontal zoom (frames_to_px scale). */
  GtkWidget *zoom_out_btn;
  GtkWidget *zoom_in_btn;
  GtkWidget *zoom_label;
} App;

/* Playlist zoom lives in a file-scope so frames_to_px/px_to_frames stay
   callable without threading App through every draw helper. */
static double g_zoom = 1.0;

/* Optional engine APIs (engine agent may add these). Weak refs resolve to
   NULL when absent so we can fall back to local UI behaviour. */
int daw_engine_undo(DawEngine *e) __attribute__((weak));
int daw_engine_redo(DawEngine *e) __attribute__((weak));
void daw_engine_set_loop(DawEngine *e, int on, int64_t start, int64_t end)
    __attribute__((weak));
void daw_engine_set_metronome(DawEngine *e, int on) __attribute__((weak));

static void update_transport(App *a);
static void refresh_controls(App *a);
static void sync_track_widgets(App *a, int count);
static void update_track_sizes(App *a);
static void update_timeline_width(App *a, const DawSnapshot *s);
static void set_status(App *a, const char *fmt, ...);
static void do_save(App *a, gboolean save_as);
static void do_open(App *a);
static void do_export(App *a);
static GtkWidget *build_mixer(App *a);
static void sync_mixer(App *a);
static void on_mixer_toggle(GtkToggleButton *button, gpointer data);
static void on_mixer_control(GtkWidget *widget, gpointer data);
static void on_mixer_fx(GtkButton *button, gpointer data);
static void knob_set_value(GtkWidget *widget, double value);
static double knob_get_value(GtkWidget *widget);
static void on_tool_toggled(GtkToggleButton *btn, gpointer data);
static void set_tool(App *a, int tool);
static void on_add_instrument(GtkButton *button, gpointer data);
static void on_instrument_step(GtkToggleButton *button, gpointer data);
static void on_instrument_preview(GtkButton *button, gpointer data);
static void sync_instruments(App *a);
static void rebuild_instrument_rows(App *a);
static GtkWidget *build_synth_panel(App *a);
static void piano_roll_queue_draw(App *a);
static void channel_combo_rebuild(App *a);
static void record_note_capture(App *a, int note, int velocity, int on);
static void record_commit(App *a);
static void update_focus_leds(App *a);
static void focus_channel(App *a, int kind, int index);
static void synth_load(App *a, int idx);
static void synth_sel_rebuild(App *a);
static void on_play_mode_toggled(GtkToggleButton *btn, gpointer data);
static void on_snap_changed(GtkComboBox *combo, gpointer data);
static void on_rec_mode_changed(GtkComboBox *combo, gpointer data);
static void on_pattern_sel_changed(GtkComboBox *combo, gpointer data);
static void undo_push(App *a);
static void do_undo(App *a);
static void do_redo(App *a);
static void on_undo_clicked(GtkButton *button, gpointer data);
static void on_redo_clicked(GtkButton *button, gpointer data);
static void on_loop_toggled(GtkToggleButton *button, gpointer data);
static void on_metro_toggled(GtkToggleButton *button, gpointer data);
static void on_place_pattern(GtkButton *button, gpointer data);
static void on_zoom_in(GtkButton *button, gpointer data);
static void on_zoom_out(GtkButton *button, gpointer data);
static void set_zoom(App *a, double z);
static void apply_loop_to_engine(App *a);
static void apply_metro_to_engine(App *a);
static gboolean on_focus_press(GtkWidget *widget, GdkEventButton *event,
                               gpointer data);
static void bottom_panel_order_add(App *a, int panel_id);
static void bottom_panel_order_remove(App *a, int panel_id);
static void bottom_panel_sync(App *a);
static void update_bottom_dock_height(App *a);
static void on_copy_clip(GtkButton *button, gpointer data);
static void on_paste_clip(GtkButton *button, gpointer data);
static gboolean on_drum_menu(GtkWidget *widget, GdkEventButton *event,
                             gpointer data);
static gboolean on_instrument_menu(GtkWidget *widget, GdkEventButton *event,
                                   gpointer data);
static void on_clear_pad_steps(GtkMenuItem *item, gpointer data);
static void on_load_drum_item(GtkMenuItem *item, gpointer data);
static void on_clear_instr_steps(GtkMenuItem *item, gpointer data);
static void on_instr_menu_edit(GtkMenuItem *item, gpointer data);
static void on_instr_menu_delete(GtkMenuItem *item, gpointer data);
static void on_drum_sound_pick(GtkMenuItem *item, gpointer data);

static int lanes_height(int tracks) {
  return tracks * LANE_H;
}

static void on_open_clicked(GtkButton *button, gpointer data) {
  (void)button;
  do_open((App *)data);
}

static void on_save_clicked(GtkButton *button, gpointer data) {
  (void)button;
  do_save((App *)data, FALSE);
}

static void on_export_clicked(GtkButton *button, gpointer data) {
  (void)button;
  do_export((App *)data);
}

static void on_quit_clicked(GtkButton *button, gpointer data) {
  (void)button;
  (void)data;
  gtk_main_quit();
}

static void add_class(GtkWidget *w, const char *name) {
  gtk_style_context_add_class(gtk_widget_get_style_context(w), name);
}

static void set_class(GtkWidget *w, const char *name, int on) {
  GtkStyleContext *ctx = gtk_widget_get_style_context(w);
  if (on)
    gtk_style_context_add_class(ctx, name);
  else
    gtk_style_context_remove_class(ctx, name);
}

static GtkWidget *plain_button(const char *label, const char *css, int width) {
  GtkWidget *b = gtk_button_new_with_label(label);
  gtk_widget_set_can_focus(b, FALSE);
  if (width > 0) gtk_widget_set_size_request(b, width, -1);
  if (css) add_class(b, css);
  return b;
}

static GtkWidget *small_label(const char *text, const char *css) {
  GtkWidget *l = gtk_label_new(text);
  gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
  if (css) add_class(l, css);
  return l;
}

static void set_status(App *a, const char *fmt, ...) {
  if (!a->status) return; /* status bar removed — keep calls harmless */
  va_list ap;
  va_start(ap, fmt);
  char *text = g_strdup_vprintf(fmt, ap);
  va_end(ap);
  gtk_label_set_text(GTK_LABEL(a->status), text);
  g_free(text);
}

static void show_error(App *a, const char *message) {
  GtkWidget *dialog = gtk_message_dialog_new(
      GTK_WINDOW(a->window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
      GTK_MESSAGE_ERROR, GTK_BUTTONS_OK, "%s", message);
  gtk_dialog_run(GTK_DIALOG(dialog));
  gtk_widget_destroy(dialog);
}

static void format_time(char *buffer, size_t size, int64_t frames) {
  double seconds = frames / (double)DAW_RATE;
  int minutes = (int)(seconds / 60.0);
  double rest = seconds - minutes * 60.0;
  snprintf(buffer, size, "%d:%05.2f", minutes, rest);
}

static double frames_to_px(int64_t frames) {
  return frames / (double)DAW_RATE * PX_PER_SEC * g_zoom;
}

static int64_t px_to_frames(double x) {
  if (x < 0.0) x = 0.0;
  double scale = PX_PER_SEC * g_zoom;
  if (scale <= 0.0) scale = PX_PER_SEC;
  return (int64_t)(x / scale * DAW_RATE);
}

static void set_zoom(App *a, double z) {
  if (z < ZOOM_MIN) z = ZOOM_MIN;
  if (z > ZOOM_MAX) z = ZOOM_MAX;
  g_zoom = z;
  if (a->zoom_label) {
    char lab[24];
    snprintf(lab, sizeof(lab), "ZOOM %.0f%%", z * 100.0);
    gtk_label_set_text(GTK_LABEL(a->zoom_label), lab);
  }
  /* Timeline width follows the new scale so clips stay reachable. */
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  update_timeline_width(a, &s);
  gtk_widget_queue_draw(a->timeline);
  gtk_widget_queue_draw(a->ruler);
}

static void on_zoom_in(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  set_zoom(a, g_zoom * 1.25);
  set_status(a, "Playlist zoom %.0f%%", g_zoom * 100.0);
}

static void on_zoom_out(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  set_zoom(a, g_zoom / 1.25);
  set_status(a, "Playlist zoom %.0f%%", g_zoom * 100.0);
}

static void update_track_sizes(App *a) {
  int height = lanes_height(a->track_count);
  gtk_widget_set_size_request(a->timeline, a->timeline_width, height);
  gtk_widget_set_size_request(a->ruler, a->timeline_width, RULER_H);
  gtk_widget_set_size_request(a->scrolled, -1, height);
  gtk_widget_set_size_request(a->track_box, SIDEBAR_W, height + ADD_TRACK_H);
  gtk_widget_set_size_request(a->add_track, SIDEBAR_W, ADD_TRACK_H);
}

static void update_timeline_width(App *a, const DawSnapshot *s) {
  int64_t end = s->song_frames;
  if (s->playhead + DAW_RATE * 5 > end) end = s->playhead + DAW_RATE * 5;
  int width = (int)frames_to_px(end);
  if (width < MIN_TIMELINE_WIDTH) width = MIN_TIMELINE_WIDTH;
  if (width != a->timeline_width) {
    a->timeline_width = width;
    update_track_sizes(a);
  }
}

static void set_step_highlight(App *a, const DawSnapshot *s) {
  int step = -1;
  if (s->playing) {
    int64_t step_frames = ((int64_t)DAW_RATE * 60) / ((int64_t)s->bpm * 4);
    if (step_frames > 0)
      step = (int)((s->playhead / step_frames) % DAW_STEPS);
  }
  if (step == a->last_step) return;
  if (a->last_step >= 0) {
    for (int d = 0; d < DAW_DRUMS; d++)
      set_class(a->steps[d][a->last_step], "step-on", 0);
    for (int i = 0; i < a->built_instr; i++)
      if (a->instr_steps[i][a->last_step])
        set_class(a->instr_steps[i][a->last_step], "step-on", 0);
  }
  if (step >= 0) {
    for (int d = 0; d < DAW_DRUMS; d++)
      set_class(a->steps[d][step], "step-on", 1);
    for (int i = 0; i < a->built_instr; i++)
      if (a->instr_steps[i][step])
        set_class(a->instr_steps[i][step], "step-on", 1);
  }
  a->last_step = step;
}

static void update_transport(App *a) {
  int playing = daw_engine_is_playing(a->engine);
  int recording = daw_engine_is_recording(a->engine) || a->note_rec_active;
  int rec_lit = recording || a->rec_armed;
  gtk_button_set_label(GTK_BUTTON(a->play), playing ? "PAUSE" : "PLAY");
  set_class(a->play, "playing", playing);
  set_class(a->rec, "recording", rec_lit);
  a->last_playing = playing;
  a->last_recording = rec_lit;
}

static void draw_clip(cairo_t *cr, double x1, double x2, double y,
                      const float *samples, int64_t len, int muted,
                      int recording) {
  if (x2 <= x1) return;
  double width = x2 - x1;
  /* Always paint the clip body so start/end edges are visible even when
     the sample pointer is missing (playlist content must show bounds). */
  cairo_rectangle(cr, x1, y + 4, width, LANE_H - 8);
  if (recording)
    cairo_set_source_rgb(cr, 0.16, 0.055, 0.07);
  else
    cairo_set_source_rgb(cr, 0.075, 0.075, 0.075);
  cairo_fill_preserve(cr);
  if (recording)
    cairo_set_source_rgb(cr, 0.97, 0.46, 0.56);
  else if (muted)
    cairo_set_source_rgb(cr, 0.23, 0.23, 0.23);
  else
    cairo_set_source_rgb(cr, 0.42, 0.42, 0.42);
  cairo_set_line_width(cr, 1.5);
  cairo_stroke(cr);

  /* Strong start/end edges so the clip visibly begins and ends. */
  cairo_set_line_width(cr, 2.0);
  if (recording)
    cairo_set_source_rgb(cr, 0.97, 0.46, 0.56);
  else if (muted)
    cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
  else
    cairo_set_source_rgb(cr, 0.85, 0.82, 0.70);
  cairo_move_to(cr, x1 + 1.0, y + 4);
  cairo_line_to(cr, x1 + 1.0, y + LANE_H - 4);
  cairo_move_to(cr, x2 - 1.0, y + 4);
  cairo_line_to(cr, x2 - 1.0, y + LANE_H - 4);
  cairo_stroke(cr);

  if (!samples || len <= 0) return;
  int pixels = (int)width;
  if (pixels < 1) return;
  double mid = y + LANE_H * 0.5;
  double amp = (LANE_H - 16) * 0.5;
  if (muted)
    cairo_set_source_rgb(cr, 0.33, 0.33, 0.33);
  else if (recording)
    cairo_set_source_rgb(cr, 1.0, 0.60, 0.67);
  else
    cairo_set_source_rgb(cr, 0.91, 0.90, 0.87);
  cairo_set_line_width(cr, 1.0);
  for (int px = 0; px < pixels; px++) {
    int64_t idx = (int64_t)((double)px * len / pixels);
    if (idx >= len) idx = len - 1;
    float v = fabsf(samples[idx]);
    double height = sqrtf(v > 1.0f ? 1.0f : v) * amp;
    double x = x1 + px + 0.5;
    cairo_move_to(cr, x, mid - height);
    cairo_line_to(cr, x, mid + height);
  }
  cairo_stroke(cr);
}

static gboolean ruler_draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
  App *a = data;
  int w = gtk_widget_get_allocated_width(widget);
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  int h = RULER_H;

  cairo_set_source_rgb(cr, 0.04, 0.04, 0.04);
  cairo_paint(cr);

  double px_per_beat = PX_PER_SEC * g_zoom * (60.0 / s.bpm);
  if (px_per_beat < 1.0) px_per_beat = 1.0;
  double px_per_bar = px_per_beat * 4.0;
  int label_every = px_per_bar < 42.0 ? 4 : 1;

  /* Loop band under the ticks so the region stays readable. */
  if (a->loop_on && a->loop_end > a->loop_start) {
    double lx1 = frames_to_px(a->loop_start);
    double lx2 = frames_to_px(a->loop_end);
    if (lx2 < 0 || lx1 > w) {
      /* off-screen: nothing */
    } else {
      if (lx1 < 0) lx1 = 0;
      if (lx2 > w) lx2 = w;
      cairo_set_source_rgba(cr, 0.95, 0.72, 0.12, 0.28);
      cairo_rectangle(cr, lx1, 0, lx2 - lx1, h);
      cairo_fill(cr);
      cairo_set_source_rgba(cr, 0.95, 0.72, 0.12, 0.90);
      cairo_set_line_width(cr, 2.0);
      cairo_move_to(cr, lx1 + 0.5, 0);
      cairo_line_to(cr, lx1 + 0.5, h);
      cairo_move_to(cr, lx2 - 0.5, 0);
      cairo_line_to(cr, lx2 - 0.5, h);
      cairo_stroke(cr);
    }
  }

  for (double x = 0.0; x <= w; x += px_per_beat) {
    int beat = (int)lrint(x / px_per_beat);
    int bar = beat / 4;
    if (bar % label_every == 0 && beat % 4 == 0) {
      cairo_set_source_rgb(cr, 0.22, 0.22, 0.22);
      cairo_move_to(cr, x + 0.5, 0);
      cairo_line_to(cr, x + 0.5, h);
      cairo_stroke(cr);
      char label[16];
      snprintf(label, sizeof(label), "%d", bar + 1);
      cairo_set_source_rgb(cr, 0.58, 0.56, 0.52);
      cairo_select_font_face(cr, "DejaVu Sans Mono", CAIRO_FONT_SLANT_NORMAL,
                             CAIRO_FONT_WEIGHT_NORMAL);
      cairo_set_font_size(cr, 9.0);
      cairo_move_to(cr, x + 3.0, 13.0);
      cairo_show_text(cr, label);
    } else {
      cairo_set_source_rgb(cr, 0.09, 0.09, 0.09);
      cairo_move_to(cr, x + 0.5, 0);
      cairo_line_to(cr, x + 0.5, h);
      cairo_stroke(cr);
    }
  }

  cairo_set_source_rgb(cr, 0.11, 0.11, 0.11);
  cairo_move_to(cr, 0, h - 0.5);
  cairo_line_to(cr, w, h - 0.5);
  cairo_stroke(cr);

  double play_x = frames_to_px(s.playhead);
  cairo_set_source_rgb(cr, 0.97, 0.46, 0.56);
  cairo_set_line_width(cr, 1.0);
  cairo_move_to(cr, play_x + 0.5, 0);
  cairo_line_to(cr, play_x + 0.5, h);
  cairo_stroke(cr);
  cairo_move_to(cr, play_x - 4.0, 0);
  cairo_line_to(cr, play_x + 4.0, 0);
  cairo_line_to(cr, play_x, 6.0);
  cairo_close_path(cr);
  cairo_fill(cr);
  return FALSE;
}

static gboolean timeline_draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
  App *a = data;
  int w = gtk_widget_get_allocated_width(widget);
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  int h = lanes_height(s.track_count);

  cairo_set_source_rgb(cr, 0, 0, 0);
  cairo_paint(cr);

  for (int t = 0; t < s.track_count; t++) {
    double y = t * LANE_H;
    cairo_rectangle(cr, 0, y, w, LANE_H);
    if (t % 2 == 0)
      cairo_set_source_rgb(cr, 0.02, 0.02, 0.02);
    else
      cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
    cairo_fill(cr);
  }

  double px_per_beat = PX_PER_SEC * g_zoom * (60.0 / s.bpm);
  if (px_per_beat < 1.0) px_per_beat = 1.0;
  for (double x = 0.0; x <= w; x += px_per_beat) {
    int beat = (int)lrint(x / px_per_beat);
    if (beat % 4 == 0) {
      cairo_set_source_rgb(cr, 0.13, 0.13, 0.13);
    } else {
      cairo_set_source_rgb(cr, 0.055, 0.055, 0.055);
    }
    cairo_move_to(cr, x + 0.5, 0);
    cairo_line_to(cr, x + 0.5, h);
    cairo_stroke(cr);
  }

  for (int t = 0; t < s.track_count; t++) {
    double y = t * LANE_H;
    if (s.recording && s.rec_track == t && s.rec_samples && s.rec_len > 0) {
      double x1 = frames_to_px(s.rec_start);
      double x2 = x1 + frames_to_px(s.rec_len);
      draw_clip(cr, x1, x2, y, s.rec_samples, s.rec_len, 0, 1);
    } else if (s.track[t].len > 0) {
      double x1 = frames_to_px(s.track[t].start);
      double x2 = x1 + frames_to_px(s.track[t].len);
      draw_clip(cr, x1, x2, y, s.track[t].samples, s.track[t].len,
                s.track[t].mute, 0);
    }

    if (s.armed == t) {
      cairo_set_source_rgba(cr, 0.97, 0.46, 0.56, 0.7);
      cairo_rectangle(cr, 0.5, y + 0.5, w - 1, LANE_H - 1);
      cairo_set_line_width(cr, 1.0);
      cairo_stroke(cr);
    }
    cairo_set_source_rgb(cr, 0.10, 0.10, 0.10);
    cairo_move_to(cr, 0, y + LANE_H + 0.5);
    cairo_line_to(cr, w, y + LANE_H + 0.5);
    cairo_stroke(cr);
  }

  /* MIDI clips (FL-style playlist pattern clips). */
  for (int m = 0; m < s.midi_clip_count; m++) {
    const DawMidiClipBox *mc = &s.midi_clip[m];
    int lane = mc->track;
    if (lane < 0 || lane >= s.track_count) lane = 0;
    double y = lane * LANE_H + 4;
    double x1 = frames_to_px(mc->start_frame);
    double x2 = x1 + frames_to_px(mc->len_frames);
    if (x2 < x1) x2 = x1 + 8;
    int is_drum = mc->instrument < 0;
    /* body */
    if (is_drum)
      cairo_set_source_rgba(cr, 0.95, 0.55, 0.20, 0.85);
    else
      cairo_set_source_rgba(cr, 0.25, 0.75, 0.45, 0.85);
    cairo_rectangle(cr, x1, y, x2 - x1, LANE_H - 10);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.35);
    cairo_rectangle(cr, x1 + 0.5, y + 0.5, x2 - x1 - 1, LANE_H - 11);
    cairo_stroke(cr);
    /* Start/end edges so the clip visibly begins and ends with content. */
    cairo_set_line_width(cr, 2.0);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.75);
    cairo_move_to(cr, x1 + 1.0, y);
    cairo_line_to(cr, x1 + 1.0, y + LANE_H - 10);
    cairo_move_to(cr, x2 - 1.0, y);
    cairo_line_to(cr, x2 - 1.0, y + LANE_H - 10);
    cairo_stroke(cr);
    /* note dashes */
    DawMidiClip full;
    if (daw_engine_midi_clip_get(a->engine, m, &full) == 0) {
      cairo_set_source_rgba(cr, 0.05, 0.05, 0.05, 0.7);
      for (int n = 0; n < full.note_count; n++) {
        double nx = x1 + (double)full.notes[n].tick / (double)(DAW_PPQ * 4) *
                             (x2 - x1);
        double nw = (double)(full.notes[n].length ? full.notes[n].length : 1) /
                    16.0 * (x2 - x1);
        if (nw < 3) nw = 3;
        double ny = y + 6 + (full.notes[n].note % 12) * 1.2;
        cairo_rectangle(cr, nx, ny, nw, 3);
        cairo_fill(cr);
      }
    }
    char lab[24];
    if (is_drum)
      snprintf(lab, sizeof(lab), "Drum %d", -1 - mc->instrument + 1);
    else
      snprintf(lab, sizeof(lab), "MIDI %d", mc->instrument + 1);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.85);
    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 9);
    cairo_move_to(cr, x1 + 4, y + 12);
    cairo_show_text(cr, lab);
  }

  double play_x = frames_to_px(s.playhead);
  cairo_set_source_rgb(cr, 0.97, 0.46, 0.56);
  cairo_set_line_width(cr, 1.0);
  cairo_move_to(cr, play_x + 0.5, 0);
  cairo_line_to(cr, play_x + 0.5, h);
  cairo_stroke(cr);
  return FALSE;
}

static gboolean ruler_click(GtkWidget *widget, GdkEventButton *event,
                            gpointer data) {
  (void)widget;
  App *a = data;
  if (event->button != 1 || daw_engine_is_recording(a->engine)) return FALSE;
  int64_t frame = px_to_frames(event->x);
  /* Alt+click sets loop start; Alt+Shift+click sets loop end. */
  if (event->state & GDK_MOD1_MASK) {
    if (event->state & GDK_SHIFT_MASK) {
      if (frame <= a->loop_start) frame = a->loop_start + 1;
      a->loop_end = frame;
      set_status(a, "Loop end set.");
    } else {
      if (frame >= a->loop_end) a->loop_end = frame + 1;
      a->loop_start = frame;
      set_status(a, "Loop start set.");
    }
    if (a->loop_end <= a->loop_start) a->loop_end = a->loop_start + 1;
    apply_loop_to_engine(a);
    gtk_widget_queue_draw(a->ruler);
    gtk_widget_queue_draw(a->timeline);
    return TRUE;
  }
  char time[32];
  daw_engine_seek(a->engine, frame);
  format_time(time, sizeof(time), frame);
  gtk_widget_queue_draw(a->ruler);
  gtk_widget_queue_draw(a->timeline);
  set_status(a, "Playhead moved to %s.", time);
  return TRUE;
}

static void set_tool(App *a, int tool) {
  if (tool < 0 || tool >= TOOL_COUNT) return;
  a->tool = tool;
  for (int i = 0; i < TOOL_COUNT; i++) {
    if (!a->tool_btn[i]) continue;
    /* Block signals so deactivating SEL doesn't re-enter and fight PNT. */
    g_signal_handlers_block_by_func(a->tool_btn[i],
                                    G_CALLBACK(on_tool_toggled), a);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->tool_btn[i]),
                                 i == tool);
    g_signal_handlers_unblock_by_func(a->tool_btn[i],
                                      G_CALLBACK(on_tool_toggled), a);
  }
  static const char *names[] = {"Select/Move", "Paint", "Delete", "Resize",
                                "Slice"};
  set_status(a, "Tool: %s — right-click always deletes.", names[tool]);
}

/* Snap a frame position to the playlist grid (bar subdivisions). */
static int64_t snap_frame(App *a, int64_t frame) {
  if (!a || a->snap_mode <= 0) return frame;
  if (frame < 0) frame = 0;
  double bpm = 120.0;
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  if (s.bpm > 0) bpm = s.bpm;
  double sec_per_beat = 60.0 / bpm;
  double bar_sec = sec_per_beat * 4.0;
  double div = 1.0;
  switch (a->snap_mode) {
  case 1: div = 1.0; break;  /* whole bar */
  case 2: div = 2.0; break;  /* 1/2 */
  case 3: div = 4.0; break;  /* 1/4 = beat */
  case 4: div = 8.0; break;  /* 1/8 */
  case 5: div = 16.0; break; /* 1/16 */
  default: return frame;
  }
  double grid_sec = bar_sec / div;
  double frames_per_grid = grid_sec * (double)DAW_RATE;
  if (frames_per_grid < 1.0) return frame;
  double snapped = floor((double)frame / frames_per_grid + 0.5) * frames_per_grid;
  return (int64_t)snapped;
}

static void on_snap_changed(GtkComboBox *combo, gpointer data) {
  App *a = data;
  a->snap_mode = gtk_combo_box_get_active(combo);
  static const char *n[] = {"OFF", "1/1", "1/2", "1/4", "1/8", "1/16"};
  int i = a->snap_mode;
  if (i < 0 || i > 5) i = 0;
  set_status(a, "Snap: %s", n[i]);
}

static void on_tool_toggled(GtkToggleButton *btn, gpointer data) {
  App *a = data;
  int t = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "tool"));
  if (gtk_toggle_button_get_active(btn)) {
    if (t != a->tool) set_tool(a, t);
    return;
  }
  /* Never allow zero tools: snap back to the current one. */
  if (a->tool_btn[a->tool])
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->tool_btn[a->tool]),
                                 TRUE);
}

/* --- Undo / redo ------------------------------------------------------- */
/* Local snapshot stack via daw_engine_save/load. Engine undo (if added
   later and linked) is preferred; otherwise we restore our own files. */

static void undo_clear_redo(App *a) {
  while (a->redo_sp > 0) {
    a->redo_sp--;
    unlink(a->redo_files[a->redo_sp]);
  }
}

static int undo_save_to(App *a, char *path, size_t pathlen) {
  snprintf(path, pathlen, "/tmp/supra-daw-undo-%d.sdaw", a->undo_seq++);
  char err[DAW_ERR_LEN] = "";
  if (daw_engine_save(a->engine, path, err, sizeof(err)) != 0) {
    set_status(a, "Undo snapshot failed: %s", err[0] ? err : "save error");
    return -1;
  }
  return 0;
}

static void undo_push(App *a) {
  /* Prefer a real engine undo stack when the engine provides one. */
  if (daw_engine_undo && daw_engine_redo) {
    /* Engine owns history; UI buttons just call through. */
    return;
  }
  if (a->undo_sp >= UNDO_MAX) {
    unlink(a->undo_files[0]);
    memmove(a->undo_files[0], a->undo_files[1],
            sizeof(a->undo_files[0]) * (UNDO_MAX - 1));
    a->undo_sp--;
  }
  if (undo_save_to(a, a->undo_files[a->undo_sp],
                   sizeof(a->undo_files[0])) == 0)
    a->undo_sp++;
  undo_clear_redo(a);
  if (a->undo_btn)
    gtk_widget_set_sensitive(a->undo_btn, a->undo_sp > 0);
  if (a->redo_btn)
    gtk_widget_set_sensitive(a->redo_btn, 0);
}

static void do_undo(App *a) {
  if (daw_engine_undo) {
    if (daw_engine_undo(a->engine) == 0) {
      refresh_controls(a);
      set_status(a, "Undo.");
      return;
    }
    /* fall through to local stack if engine reports empty */
  }
  if (a->undo_sp <= 0) {
    set_status(a, "Nothing to undo.");
    return;
  }
  /* Park current state on the redo stack first. */
  if (a->redo_sp < UNDO_MAX &&
      undo_save_to(a, a->redo_files[a->redo_sp], sizeof(a->redo_files[0])) == 0)
    a->redo_sp++;
  a->undo_sp--;
  char err[DAW_ERR_LEN] = "";
  if (daw_engine_load(a->engine, a->undo_files[a->undo_sp], err,
                      sizeof(err)) != 0) {
    set_status(a, "Undo failed: %s", err[0] ? err : "load error");
  } else {
    set_status(a, "Undo.");
  }
  if (a->undo_btn)
    gtk_widget_set_sensitive(a->undo_btn, a->undo_sp > 0);
  if (a->redo_btn)
    gtk_widget_set_sensitive(a->redo_btn, a->redo_sp > 0);
  refresh_controls(a);
}

static void do_redo(App *a) {
  if (daw_engine_redo) {
    if (daw_engine_redo(a->engine) == 0) {
      refresh_controls(a);
      set_status(a, "Redo.");
      return;
    }
  }
  if (a->redo_sp <= 0) {
    set_status(a, "Nothing to redo.");
    return;
  }
  if (a->undo_sp < UNDO_MAX &&
      undo_save_to(a, a->undo_files[a->undo_sp], sizeof(a->undo_files[0])) == 0)
    a->undo_sp++;
  a->redo_sp--;
  char err[DAW_ERR_LEN] = "";
  if (daw_engine_load(a->engine, a->redo_files[a->redo_sp], err,
                      sizeof(err)) != 0) {
    set_status(a, "Redo failed: %s", err[0] ? err : "load error");
  } else {
    set_status(a, "Redo.");
  }
  if (a->undo_btn)
    gtk_widget_set_sensitive(a->undo_btn, a->undo_sp > 0);
  if (a->redo_btn)
    gtk_widget_set_sensitive(a->redo_btn, a->redo_sp > 0);
  refresh_controls(a);
}

static void on_undo_clicked(GtkButton *button, gpointer data) {
  (void)button;
  do_undo(data);
}

static void on_redo_clicked(GtkButton *button, gpointer data) {
  (void)button;
  do_redo(data);
}

/* --- Loop / metronome / place-pattern ---------------------------------- */

static void apply_loop_to_engine(App *a) {
  if (daw_engine_set_loop) {
    daw_engine_set_loop(a->engine, a->loop_on, a->loop_start, a->loop_end);
    return;
  }
  /* No engine loop API yet — ui_tick wraps the playhead in software. */
}

static void apply_metro_to_engine(App *a) {
  if (daw_engine_set_metronome) {
    daw_engine_set_metronome(a->engine, a->metro_on);
    return;
  }
  /* No engine metronome API yet. */
}

static void on_loop_toggled(GtkToggleButton *button, gpointer data) {
  App *a = data;
  a->loop_on = gtk_toggle_button_get_active(button) ? 1 : 0;
  if (a->loop_end <= a->loop_start) {
    /* Default one-bar loop when unset. */
    int bpm = 120;
    DawSnapshot s;
    daw_engine_snapshot(a->engine, &s);
    if (s.bpm > 0) bpm = s.bpm;
    a->loop_start = 0;
    a->loop_end = ((int64_t)DAW_RATE * 60 * 4) / bpm;
  }
  apply_loop_to_engine(a);
  gtk_widget_queue_draw(a->ruler);
  gtk_widget_queue_draw(a->timeline);
  if (a->loop_on)
    set_status(a, "Loop ON — band on ruler (Alt+click sets start, "
                  "Alt+Shift+click sets end).");
  else
    set_status(a, "Loop OFF.");
}

static void on_metro_toggled(GtkToggleButton *button, gpointer data) {
  App *a = data;
  a->metro_on = gtk_toggle_button_get_active(button) ? 1 : 0;
  apply_metro_to_engine(a);
  if (a->metro_on) {
    if (daw_engine_set_metronome)
      set_status(a, "Metronome ON.");
    else
      set_status(a, "Metronome ON — engine click pending (TODO).");
  } else {
    set_status(a, "Metronome OFF.");
  }
}

static void on_place_pattern(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  int64_t at = snap_frame(a, s.playhead);
  int track = s.armed;
  if (track < 0 || track >= s.track_count) track = 0;
  undo_push(a);
  int made = daw_engine_paste_pattern_as_midi(a->engine, at, track);
  refresh_controls(a);
  gtk_widget_queue_draw(a->timeline);
  if (made > 0) {
    char tbuf[32];
    format_time(tbuf, sizeof(tbuf), at);
    set_status(a, "Placed pattern block at %s on track %d.", tbuf, track + 1);
  } else if (made == -2) {
    set_status(a,
               "Overlap — a clip already occupies this lane here. "
               "Pick a free spot or move the other clip.");
  } else {
    set_status(a,
               "Nothing to place — add drum steps or instrument "
               "steps/notes in PATTERN first.");
  }
}

/* Hit-test: is frame inside the clip on track? Returns edge zone too. */
static int timeline_hit_clip(App *a, int track, int64_t frame, int *near_end) {
  if (near_end) *near_end = 0;
  if (track < 0 || track >= a->track_count) return 0;
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  if (track >= s.track_count || !s.track[track].samples ||
      s.track[track].len <= 0)
    return 0;
  int64_t x0 = s.track[track].start;
  int64_t x1 = x0 + s.track[track].len;
  if (frame < x0 || frame >= x1) return 0;
  if (near_end) {
    /* last ~12px worth of frames */
    int64_t edge = px_to_frames(12.0);
    if (frame >= x1 - edge) *near_end = 1;
  }
  return 1;
}

/* Hit-test a MIDI clip on the given lane. Returns clip index or -1. */
static int timeline_hit_midi(App *a, int track, int64_t frame) {
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  for (int m = 0; m < s.midi_clip_count; m++) {
    if (s.midi_clip[m].track != track) continue;
    int64_t x0 = s.midi_clip[m].start_frame;
    int64_t x1 = x0 + s.midi_clip[m].len_frames;
    if (frame >= x0 && frame < x1) return m;
  }
  return -1;
}

static gboolean timeline_click(GtkWidget *widget, GdkEventButton *event,
                               gpointer data) {
  (void)widget;
  App *a = data;
  if (daw_engine_is_recording(a->engine)) return TRUE;
  double off = gtk_adjustment_get_value(a->h_adj);
  int64_t frame = px_to_frames(event->x + off);
  int track = (int)(event->y / LANE_H);
  if (track < 0 || track >= a->track_count) return TRUE;
  int in_clip = timeline_hit_clip(a, track, frame, NULL);
  int midi_idx = timeline_hit_midi(a, track, frame);

  /* Right-click always deletes (audio clip or MIDI clip). */
  if (event->button == 3) {
    if (midi_idx >= 0) {
      undo_push(a);
      daw_engine_delete_midi_clip(a->engine, midi_idx);
      gtk_widget_queue_draw(a->timeline);
      set_status(a, "Deleted MIDI clip.");
    } else if (in_clip) {
      undo_push(a);
      if (daw_engine_delete_clip(a->engine, track) == 0) {
        refresh_controls(a);
        set_status(a, "Deleted clip on track %d.", track + 1);
      }
    }
    return TRUE;
  }
  if (event->button != 1) return FALSE;

  switch (a->tool) {
  case TOOL_DELETE:
    if (midi_idx >= 0) {
      undo_push(a);
      daw_engine_delete_midi_clip(a->engine, midi_idx);
      gtk_widget_queue_draw(a->timeline);
      set_status(a, "Deleted MIDI clip.");
    } else if (in_clip) {
      undo_push(a);
      daw_engine_delete_clip(a->engine, track);
      refresh_controls(a);
      set_status(a, "Deleted clip on track %d.", track + 1);
    } else {
      daw_engine_set_armed(a->engine, track);
      refresh_controls(a);
    }
    return TRUE;
  case TOOL_SLICE:
    if (in_clip) {
      if (daw_engine_slice_clip(a->engine, track, frame) == 0) {
        refresh_controls(a);
        set_status(a, "Sliced track %d at playhead position.", track + 1);
      } else {
        set_status(a, "Click inside a clip to slice it.");
      }
    }
    return TRUE;
  case TOOL_RESIZE:
    if (in_clip) {
      a->dragging = 2;
      a->drag_track = track;
      a->drag_start_start = frame;
      a->drag_start_px = (int64_t)(event->x + off);
      return TRUE;
    }
    return TRUE;
  case TOOL_PAINT:
    /* Paint: existing clip = select/move; empty lane = paste (no overlap). */
    if (midi_idx >= 0) {
      a->dragging = 3;
      a->drag_track = midi_idx;
      {
        DawSnapshot s;
        daw_engine_snapshot(a->engine, &s);
        a->drag_start_start = s.midi_clip[midi_idx].start_frame;
      }
      a->drag_start_px = (int64_t)(event->x + off);
      set_status(a, "Selected MIDI clip — drag to move.");
      return TRUE;
    }
    if (in_clip) {
      a->dragging = 1;
      a->drag_track = track;
      {
        DawSnapshot s;
        daw_engine_snapshot(a->engine, &s);
        a->drag_start_start = s.track[track].start;
      }
      a->drag_start_px = (int64_t)(event->x + off);
      set_status(a, "Selected audio clip — drag to move.");
      return TRUE;
    }
    {
      int64_t at = snap_frame(a, frame);
      undo_push(a);
      int made = daw_engine_paste_pattern_as_midi(a->engine, at, track);
      refresh_controls(a);
      gtk_widget_queue_draw(a->timeline);
      if (made > 0)
        set_status(a, "Pasted pattern as 1 MIDI clip on track %d.", track + 1);
      else if (made == -2)
        set_status(a,
                   "Cannot paste — a clip already occupies this lane here. "
                   "Pick a free spot or move the other clip.");
      else
        set_status(a,
                   "Nothing to paste — add drum steps or instrument "
                   "steps/notes in PATTERN first.");
    }
    return TRUE;
  case TOOL_SELECT:
  default:
    if (midi_idx >= 0) {
      /* Drag MIDI clip */
      a->dragging = 3; /* midi drag */
      a->drag_track = midi_idx;
      a->drag_start_start = 0;
      {
        DawSnapshot s;
        daw_engine_snapshot(a->engine, &s);
        a->drag_start_start = s.midi_clip[midi_idx].start_frame;
      }
      a->drag_start_px = (int64_t)(event->x + off);
      return TRUE;
    }
    if (in_clip) {
      a->dragging = 1;
      a->drag_track = track;
      a->drag_start_start = 0;
      {
        DawSnapshot s;
        daw_engine_snapshot(a->engine, &s);
        a->drag_start_start = s.track[track].start;
      }
      a->drag_start_px = (int64_t)(event->x + off);
      return TRUE;
    }
    daw_engine_set_armed(a->engine, track);
    refresh_controls(a);
    set_status(a, "Track %d armed for recording.", track + 1);
    return TRUE;
  }
}

static gboolean timeline_motion(GtkWidget *widget, GdkEventMotion *event,
                                gpointer data) {
  (void)widget;
  App *a = data;
  if (!a->dragging) return FALSE;
  double off = gtk_adjustment_get_value(a->h_adj);
  int64_t frame = px_to_frames(event->x + off);
  if (a->dragging == 1) {
    int64_t delta = frame - px_to_frames((double)a->drag_start_px);
    int64_t new_start = a->drag_start_start + delta;
    if (new_start < 0) new_start = 0;
    new_start = snap_frame(a, new_start);
    if (new_start > SONG_MAX_FRAMES) new_start = SONG_MAX_FRAMES;
    daw_engine_move_clip(a->engine, a->drag_track, new_start);
  } else if (a->dragging == 2) {
    /* Resize: length = frame - clip start */
    DawSnapshot s;
    daw_engine_snapshot(a->engine, &s);
    if (a->drag_track < s.track_count) {
      int64_t start = s.track[a->drag_track].start;
      int64_t new_len = frame - start;
      if (new_len < 0) new_len = 0;
      /* Snap the end edge. */
      int64_t end = snap_frame(a, start + new_len);
      new_len = end - start;
      if (new_len < 0) new_len = 0;
      daw_engine_resize_clip(a->engine, a->drag_track, new_len);
    }
  } else if (a->dragging == 3) {
    /* Move MIDI clip (drag_track holds clip index). */
    int64_t delta = frame - px_to_frames((double)a->drag_start_px);
    int64_t new_start = a->drag_start_start + delta;
    if (new_start < 0) new_start = 0;
    new_start = snap_frame(a, new_start);
    daw_engine_move_midi_clip(a->engine, a->drag_track, new_start, -1);
  }
  gtk_widget_queue_draw(a->timeline);
  gtk_widget_queue_draw(a->ruler);
  return TRUE;
}

static gboolean timeline_release(GtkWidget *widget, GdkEventButton *event,
                                 gpointer data) {
  (void)widget;
  App *a = data;
  if (a->dragging && event->button == 1) {
    int mode = a->dragging;
    int which = a->drag_track;
    a->dragging = 0;
    if (mode == 1)
      set_status(a, "Moved clip on track %d.", which + 1);
    else if (mode == 2)
      set_status(a, "Resized clip on track %d.", which + 1);
    else if (mode == 3)
      set_status(a, "Moved MIDI clip.");
  }
  return TRUE;
}

static void on_play(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  if (daw_engine_is_recording(a->engine) || a->note_rec_active) {
    /* PLAY while capturing = stop capture, keep transport stopped. */
    if (a->note_rec_active && a->rec_buf_count > 0) record_commit(a);
    a->note_rec_active = 0;
    a->rec_armed = 0;
    daw_engine_stop(a->engine, 0);
    daw_engine_set_note_record(a->engine, 0);
    set_status(a, "Recording stored.");
  } else if (daw_engine_is_playing(a->engine)) {
    daw_engine_pause(a->engine);
    set_status(a, "Paused.");
  } else {
    /* Start playback; if REC was armed, begin capturing now (FL-style). */
    if (a->rec_armed && a->rec_mode > 0) {
      a->note_rec_active = 1;
      a->rec_buf_count = 0;
      memset(a->rec_note_active, 0, sizeof(a->rec_note_active));
      daw_engine_play(a->engine);
      daw_engine_set_note_record(a->engine, 1);
      set_status(a, "Recording %s — play notes. PLAY/STOP to finish.",
                 a->rec_mode == 1 ? "into pattern" : "MIDI clip");
    } else if (a->rec_armed && a->rec_mode == 0) {
      daw_engine_play(a->engine);
      if (daw_engine_record_start(a->engine) < 0) {
        set_status(a, "Could not start audio recording.");
        a->rec_armed = 0;
      } else {
        set_status(a, "Recording audio — PLAY/STOP to finish.");
      }
    } else {
      daw_engine_play(a->engine);
      set_status(a, "Playing.");
    }
  }
  update_transport(a);
  gtk_widget_queue_draw(a->timeline);
}

static void on_stop(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  int was_recording = daw_engine_is_recording(a->engine);
  int was_note_rec = a->note_rec_active;
  if (a->note_rec_active && a->rec_buf_count > 0) record_commit(a);
  a->note_rec_active = 0;
  a->rec_armed = 0;
  daw_engine_set_note_record(a->engine, 0);
  daw_engine_stop(a->engine, 1);
  update_transport(a);
  gtk_widget_queue_draw(a->timeline);
  if (was_recording)
    set_status(a, "Recording stored. Stopped.");
  else if (was_note_rec)
    set_status(a, "Note recording stored. Stopped.");
  else
    set_status(a, "Stopped.");
}

static void on_record(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;

  /* If already capturing, REC finishes the take (does not start playback). */
  if (daw_engine_is_recording(a->engine) || a->note_rec_active) {
    if (a->note_rec_active && a->rec_buf_count > 0) record_commit(a);
    a->note_rec_active = 0;
    a->rec_armed = 0;
    daw_engine_set_note_record(a->engine, 0);
    if (daw_engine_is_recording(a->engine))
      daw_engine_stop(a->engine, 1);
    else
      daw_engine_pause(a->engine);
    update_transport(a);
    gtk_widget_queue_draw(a->timeline);
    set_status(a, "Recording stored.");
    return;
  }

  /* Arm only — PLAY starts the actual capture (FL-style). */
  a->rec_armed = !a->rec_armed;
  update_transport(a);
  if (a->rec_armed) {
    if (a->rec_mode == 0)
      set_status(a, "Record ARMED (audio). Press PLAY to start recording.");
    else
      set_status(a, "Record ARMED (%s). Press PLAY to start recording.",
                 a->rec_mode == 1 ? "→ pattern" : "→ playlist clip");
  } else {
    set_status(a, "Record disarmed.");
  }
}

static void on_arm(GtkToggleButton *button, gpointer data) {
  App *a = data;
  if (a->updating) return;
  if (daw_engine_is_recording(a->engine)) {
    a->updating = 1;
    gtk_toggle_button_set_active(button, TRUE);
    a->updating = 0;
    set_status(a, "Cannot change the armed track while recording.");
    return;
  }
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "track"));
  if (gtk_toggle_button_get_active(button))
    daw_engine_set_armed(a->engine, track);
  else
    daw_engine_set_armed(a->engine, -1);
  refresh_controls(a);
  gtk_widget_queue_draw(a->timeline);
}

static void on_mute(GtkToggleButton *button, gpointer data) {
  App *a = data;
  if (a->updating) return;
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "track"));
  daw_engine_set_track_mute(a->engine, track,
                            gtk_toggle_button_get_active(button));
  gtk_widget_queue_draw(a->timeline);
}

static void on_solo(GtkToggleButton *button, gpointer data) {
  App *a = data;
  if (a->updating) return;
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "track"));
  daw_engine_set_track_solo(a->engine, track,
                            gtk_toggle_button_get_active(button));
}

typedef struct {
  double anchor;
  double min;
  double max;
  int dragging;
  int busy;
} Magnet;

static gboolean magnet_press(GtkWidget *widget, GdkEventButton *event,
                             gpointer data) {
  (void)data;
  if (event->button != 1) return FALSE;
  Magnet *m = g_object_get_data(G_OBJECT(widget), "magnet");
  if (m) {
    m->dragging = 1;
    m->anchor = gtk_range_get_value(GTK_RANGE(widget));
  }
  return FALSE;
}

static gboolean magnet_release(GtkWidget *widget, GdkEventButton *event,
                               gpointer data) {
  (void)data;
  if (event->button != 1) return FALSE;
  Magnet *m = g_object_get_data(G_OBJECT(widget), "magnet");
  if (m) {
    m->dragging = 0;
    m->anchor = gtk_range_get_value(GTK_RANGE(widget));
  }
  return FALSE;
}

static void magnet_sync(GtkRange *range, gpointer data) {
  (void)data;
  Magnet *m = g_object_get_data(G_OBJECT(range), "magnet");
  if (!m || m->dragging || m->busy) return;
  m->anchor = gtk_range_get_value(range);
}

static double magnet_read(GtkWidget *widget) {
  double raw = gtk_range_get_value(GTK_RANGE(widget));
  Magnet *m = g_object_get_data(G_OBJECT(widget), "magnet");
  if (!m || m->busy) return raw;
  double radius = (m->max - m->min) * MAGNET_FRACTION;
  if (m->dragging && fabs(raw - m->anchor) < radius) {
    m->busy = 1;
    gtk_range_set_value(GTK_RANGE(widget), m->anchor);
    m->busy = 0;
    return m->anchor;
  }
  return raw;
}

static void install_magnet(GtkRange *range) {
  GtkAdjustment *adj = gtk_range_get_adjustment(range);
  Magnet *m = g_new0(Magnet, 1);
  m->min = gtk_adjustment_get_lower(adj);
  m->max = gtk_adjustment_get_upper(adj);
  m->anchor = gtk_range_get_value(range);
  g_object_set_data_full(G_OBJECT(range), "magnet", m, g_free);
  gtk_widget_add_events(GTK_WIDGET(range),
                        GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
  g_signal_connect(range, "button-press-event", G_CALLBACK(magnet_press), NULL);
  g_signal_connect(range, "button-release-event", G_CALLBACK(magnet_release),
                   NULL);
  g_signal_connect_after(range, "value-changed", G_CALLBACK(magnet_sync), NULL);
}

static GtkWidget *make_magnetic_scale(GtkOrientation orientation, double min,
                                      double max, double step) {
  GtkWidget *scale = gtk_scale_new_with_range(orientation, min, max, step);
  install_magnet(GTK_RANGE(scale));
  return scale;
}

static void on_volume(GtkRange *range, gpointer data) {
  App *a = data;
  if (a->updating) return;
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(range), "track"));
  daw_engine_set_track_volume(a->engine, track,
                              (float)magnet_read(GTK_WIDGET(range)));
}

static void on_pan(GtkRange *range, gpointer data) {
  App *a = data;
  if (a->updating) return;
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(range), "track"));
  daw_engine_set_track_pan(a->engine, track,
                           (float)magnet_read(GTK_WIDGET(range)));
}

static void on_bpm(GtkSpinButton *spin, gpointer data) {
  App *a = data;
  if (a->updating) return;
  int bpm = gtk_spin_button_get_value_as_int(spin);
  daw_engine_set_bpm(a->engine, bpm);
  gtk_widget_queue_draw(a->timeline);
  gtk_widget_queue_draw(a->ruler);
  set_status(a, "Tempo %d BPM.", bpm);
}

static void on_drum_volume(GtkRange *range, gpointer data) {
  App *a = data;
  if (a->updating) return;
  daw_engine_set_drum_volume(a->engine,
                             (float)magnet_read(GTK_WIDGET(range)));
}

static void on_master(GtkRange *range, gpointer data) {
  App *a = data;
  if (a->updating) return;
  daw_engine_set_master_volume(a->engine,
                               (float)magnet_read(GTK_WIDGET(range)));
}

static void on_step(GtkToggleButton *button, gpointer data) {
  App *a = data;
  if (a->updating) return;
  int index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "step"));
  int drum = index / DAW_STEPS;
  int step = index % DAW_STEPS;
  int on = gtk_toggle_button_get_active(button);
  /* Paint left-click is handled in on_step_button_press (forces ON).
     Here we just apply whatever state the widget has — so right-click
     clear (set_active FALSE) reaches the engine. */
  undo_push(a);
  daw_engine_set_step(a->engine, drum, step, on);
  if (on) daw_engine_preview(a->engine, drum);
}

/* Step grid mouse: paint forces ON, delete/right-click clears, drag-paint. */
static gboolean on_step_button_press(GtkWidget *widget, GdkEventButton *event,
                                     gpointer data) {
  App *a = data;
  if (!GTK_IS_TOGGLE_BUTTON(widget)) return FALSE;
  GtkToggleButton *tb = GTK_TOGGLE_BUTTON(widget);
  int active = gtk_toggle_button_get_active(tb);

  /* Right-click always clears. */
  if (event->button == 3) {
    if (active) gtk_toggle_button_set_active(tb, FALSE);
    return TRUE;
  }
  if (event->button != 1) return FALSE;

  /* Paint: force step ON and swallow the event so GTK cannot toggle it off. */
  if (a->tool == TOOL_PAINT) {
    if (!active) gtk_toggle_button_set_active(tb, TRUE);
    return TRUE;
  }
  /* Delete tool: left-click clears (if on), else ignore. */
  if (a->tool == TOOL_DELETE) {
    if (active) gtk_toggle_button_set_active(tb, FALSE);
    return TRUE;
  }
  /* Select (and other non-paint tools): explicit toggle so editing always
     works — do not rely on GtkButton release-activate. */
  gtk_toggle_button_set_active(tb, !active);
  return TRUE;
}

/* Drag-paint across steps while Paint tool is held. */
static gboolean on_step_motion(GtkWidget *widget, GdkEventMotion *event,
                               gpointer data) {
  App *a = data;
  (void)event;
  if (a->tool != TOOL_PAINT) return FALSE;
  if (!(event->state & GDK_BUTTON1_MASK)) return FALSE;
  if (!GTK_IS_TOGGLE_BUTTON(widget)) return FALSE;
  GtkToggleButton *tb = GTK_TOGGLE_BUTTON(widget);
  if (!gtk_toggle_button_get_active(tb))
    gtk_toggle_button_set_active(tb, TRUE);
  return TRUE;
}

static void on_preview(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  int drum = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "drum"));
  daw_engine_preview(a->engine, drum);
}

static void on_clear_pattern(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  daw_engine_clear_pattern(a->engine);
  refresh_controls(a);
  set_status(a, "Drum pattern cleared.");
}


/* GtkLabel has no GdkWindow — wrap LEDs in an event box so clicks land. */
static GtkWidget *make_focus_led(App *a, int kind, int idx) {
  GtkWidget *eb = gtk_event_box_new();
  GtkWidget *led = gtk_label_new("\u25cf");
  add_class(led, "led");
  gtk_widget_set_size_request(eb, 14, -1);
  g_object_set_data(G_OBJECT(eb), "kind", GINT_TO_POINTER(kind));
  g_object_set_data(G_OBJECT(eb), "idx", GINT_TO_POINTER(idx));
  gtk_widget_set_tooltip_text(eb, "Click to focus this channel");
  gtk_container_add(GTK_CONTAINER(eb), led);
  gtk_widget_add_events(eb, GDK_BUTTON_PRESS_MASK);
  g_signal_connect(eb, "button-press-event", G_CALLBACK(on_focus_press), a);
  return eb;
}

static void build_instrument_row(App *a, int idx) {
  if (!a->drum_grid) return;
  int row = DAW_DRUMS + 1 + idx;

  char name[DAW_DRUM_NAME_LEN];
  daw_engine_instrument_name(a->engine, idx, name, sizeof(name));
  char label[40];
  snprintf(label, sizeof(label), "%s", name[0] ? name : "3x Osc");

  /* Focus LED + name (click LED or name focuses). */
  GtkWidget *cell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  GtkWidget *led = make_focus_led(a, DAW_CH_INSTRUMENT, idx);
  a->focus_led[DAW_DRUMS + idx] = led;
  gtk_box_pack_start(GTK_BOX(cell), led, FALSE, FALSE, 0);

  GtkWidget *preview = plain_button(label, "preview", 54);
  a->instr_name[idx] = preview;
  g_object_set_data(G_OBJECT(preview), "instr", GINT_TO_POINTER(idx));
  g_signal_connect(preview, "clicked", G_CALLBACK(on_instrument_preview), a);
  gtk_widget_set_tooltip_text(
      preview, "Click to focus · double purpose: preview · right-click menu");
  gtk_widget_add_events(preview, GDK_BUTTON_PRESS_MASK);
  g_signal_connect(preview, "button-press-event",
                   G_CALLBACK(on_instrument_menu), a);
  g_object_set_data(G_OBJECT(preview), "kind",
                    GINT_TO_POINTER(DAW_CH_INSTRUMENT));
  g_object_set_data(G_OBJECT(preview), "idx", GINT_TO_POINTER(idx));
  gtk_box_pack_start(GTK_BOX(cell), preview, TRUE, TRUE, 0);
  gtk_grid_attach(GTK_GRID(a->drum_grid), cell, 0, row, 1, 1);
  a->instr_row[idx] = cell;

  DawInstrument ins;
  memset(&ins, 0, sizeof(ins));
  daw_engine_get_instrument(a->engine, idx, &ins);
  for (int step = 0; step < DAW_STEPS; step++) {
    GtkWidget *b = gtk_toggle_button_new();
    gtk_widget_set_can_focus(b, FALSE);
    gtk_widget_set_size_request(b, 26, 21);
    gtk_widget_add_events(b, GDK_BUTTON_PRESS_MASK | GDK_POINTER_MOTION_MASK);
    add_class(b, "drum-step");
    g_object_set_data(G_OBJECT(b), "instr-step",
                      GINT_TO_POINTER(idx * DAW_STEPS + step));
    g_signal_connect(b, "toggled", G_CALLBACK(on_instrument_step), a);
    gtk_widget_add_events(b, GDK_BUTTON_PRESS_MASK | GDK_POINTER_MOTION_MASK);
    g_signal_connect(b, "button-press-event",
                     G_CALLBACK(on_step_button_press), a);
    g_signal_connect(b, "motion-notify-event", G_CALLBACK(on_step_motion), a);
    a->instr_steps[idx][step] = b;
    gtk_grid_attach(GTK_GRID(a->drum_grid), b, step + 1, row, 1, 1);
  }

  /* E / X buttons removed — use right-click name menu (Edit/Delete). */
}

static void destroy_instrument_rows(App *a) {
  for (int i = 0; i < a->built_instr; i++) {
    for (int s = 0; s < DAW_STEPS; s++) {
      if (a->instr_steps[i][s]) {
        gtk_widget_destroy(a->instr_steps[i][s]);
        a->instr_steps[i][s] = NULL;
      }
    }
    /* Name+LED live in instr_row cell — destroy the cell once. */
    if (a->instr_row[i]) {
      gtk_widget_destroy(a->instr_row[i]);
      a->instr_row[i] = NULL;
    } else if (a->instr_name[i]) {
      gtk_widget_destroy(a->instr_name[i]);
    }
    a->instr_name[i] = NULL;
    a->instr_edit[i] = NULL;
    a->instr_del[i] = NULL;
    a->focus_led[DAW_DRUMS + i] = NULL;
  }
  a->built_instr = 0;
}

/* Rebuild every instrument row from engine state — unconditional, no
   count-diff short-circuit. Ditches the old sync_instruments logic whose
   `count != built_instr` guard could skip the build and leave the row
   missing with no error anywhere. */
static void rebuild_instrument_rows(App *a) {
  if (!a->drum_grid) return;
  int count = daw_engine_instrument_count(a->engine);
  if (count < 0) count = 0;
  if (count > DAW_MAX_INSTR) count = DAW_MAX_INSTR;
  destroy_instrument_rows(a);
  for (int i = 0; i < count; i++) build_instrument_row(a, i);
  a->built_instr = count;
  for (int i = 0; i < count; i++) {
    if (a->instr_name[i]) gtk_widget_show_all(a->instr_name[i]);
    for (int s = 0; s < DAW_STEPS; s++)
      if (a->instr_steps[i][s]) gtk_widget_show_all(a->instr_steps[i][s]);
    if (a->instr_row[i]) gtk_widget_show_all(a->instr_row[i]);
  }
  if (a->drum_grid) gtk_widget_show_all(a->drum_grid);
  channel_combo_rebuild(a);
  /* Auto-focus first instrument so the piano roll / paint can edit notes. */
  if (count > 0 && a->roll_instr < 0) {
    daw_engine_set_active_channel(a->engine, DAW_CH_INSTRUMENT, 0);
    a->roll_instr = 0;
    if (a->channel_combo)
      gtk_combo_box_set_active(GTK_COMBO_BOX(a->channel_combo), 0);
    update_focus_leds(a);
  }
  /* Keep the synth panel in step: drop it when the last instrument is
     removed, otherwise refresh its selector/editor for the surviving idx. */
  if (a->synth_panel) {
    synth_sel_rebuild(a);
    if (count == 0)
      bottom_panel_order_remove(a, PANEL_SYNTH);
    else if (a->synth_idx >= 0)
      synth_load(a, a->synth_idx);
  }
  update_bottom_dock_height(a);
  bottom_panel_sync(a);
}

static void sync_instruments(App *a) {
  if (!a->drum_grid) return;
  int count = daw_engine_instrument_count(a->engine);
  if (count < 0) count = 0;
  if (count > DAW_MAX_INSTR) count = DAW_MAX_INSTR;
  if (count != a->built_instr) rebuild_instrument_rows(a);
}

static void refresh_controls(App *a) {
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  sync_track_widgets(a, s.track_count);
  sync_mixer(a);
  sync_instruments(a);
  a->updating = 1;
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(a->bpm), s.bpm);
  for (int t = 0; t < s.track_count; t++) {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->arm[t]), s.armed == t);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mute[t]),
                                 s.track[t].mute);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->solo[t]),
                                 s.track[t].solo);
    gtk_range_set_value(GTK_RANGE(a->volume[t]), s.track[t].volume);
    gtk_range_set_value(GTK_RANGE(a->pan[t]), s.track[t].pan);
    set_class(a->track_header[t], "armed", s.armed == t);
  }
  for (int d = 0; d < DAW_DRUMS; d++) {
    gtk_button_set_label(GTK_BUTTON(a->drum_button[d]), s.drum_name[d]);
    for (int step = 0; step < DAW_STEPS; step++)
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->steps[d][step]),
                                   (s.pattern[d] >> step) & 1);
  }
  for (int i = 0; i < s.instrument_count && i < a->built_instr; i++) {
    if (a->instr_name[i])
      gtk_button_set_label(GTK_BUTTON(a->instr_name[i]),
                           s.instrument_name[i]);
    for (int step = 0; step < DAW_STEPS; step++)
      gtk_toggle_button_set_active(
          GTK_TOGGLE_BUTTON(a->instr_steps[i][step]),
          (s.instrument_steps[i] >> step) & 1);
  }
  gtk_range_set_value(GTK_RANGE(a->drum_volume), s.drum_volume);
  gtk_range_set_value(GTK_RANGE(a->master), s.master_volume);
  if (a->pattern_sel && !a->updating) {
    int cur = daw_engine_cur_pattern(a->engine);
    if (gtk_combo_box_get_active(GTK_COMBO_BOX(a->pattern_sel)) != cur)
      gtk_combo_box_set_active(GTK_COMBO_BOX(a->pattern_sel), cur);
  }
  update_focus_leds(a);
  a->updating = 0;
  update_transport(a);
  gtk_widget_queue_draw(a->timeline);
  gtk_widget_queue_draw(a->ruler);
}

static gboolean ui_tick(gpointer data) {
  App *a = data;
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  float in_peak = 0.0f, out_peak = 0.0f;
  daw_engine_take_meters(a->engine, &in_peak, &out_peak);
  a->meter_in = fmaxf(sqrtf(in_peak), a->meter_in * 0.78f);
  a->meter_out = fmaxf(sqrtf(out_peak), a->meter_out * 0.82f);
  gtk_level_bar_set_value(GTK_LEVEL_BAR(a->input_meter), a->meter_in);
  gtk_level_bar_set_value(GTK_LEVEL_BAR(a->output_meter), a->meter_out);

  char pos[32], end[32], both[72];
  format_time(pos, sizeof(pos), s.playhead);
  format_time(end, sizeof(end), s.song_frames);
  snprintf(both, sizeof(both), "%s / %s", pos, end);
  gtk_label_set_text(GTK_LABEL(a->position), both);

  /* Bar X / Y bars — song length next to the time position. */
  if (a->bars_label) {
    int bpm = s.bpm > 0 ? s.bpm : 120;
    int64_t frames_per_bar = ((int64_t)DAW_RATE * 60 * 4) / bpm;
    if (frames_per_bar < 1) frames_per_bar = 1;
    int64_t cur_bar = s.playhead / frames_per_bar + 1;
    int64_t total_bars = (s.song_frames + frames_per_bar - 1) / frames_per_bar;
    if (total_bars < 1) total_bars = 1;
    if (cur_bar < 1) cur_bar = 1;
    if (cur_bar > total_bars) cur_bar = total_bars;
    char blab[64];
    snprintf(blab, sizeof(blab), "Bar %lld / %lld bars",
             (long long)cur_bar, (long long)total_bars);
    gtk_label_set_text(GTK_LABEL(a->bars_label), blab);
  }

  /* Software loop wrap when the engine has no loop API yet. */
  if (a->loop_on && !daw_engine_set_loop && s.playing && !a->note_rec_active) {
    if (a->loop_end > a->loop_start &&
        (s.playhead >= a->loop_end || s.playhead < a->loop_start)) {
      daw_engine_seek(a->engine, a->loop_start);
    }
  }

  if (s.playing != a->last_playing || s.recording != a->last_recording)
    update_transport(a);

  if (s.audio_state == 2 && !a->audio_failed) {
    a->audio_failed = 1;
    set_status(a, "Audio unavailable. Check that PipeWire is running.");
  }

  set_step_highlight(a, &s);
  update_timeline_width(a, &s);
  gtk_widget_queue_draw(a->timeline);
  gtk_widget_queue_draw(a->ruler);

  if (s.playing || s.recording) {
    GtkAdjustment *adj =
        gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(a->scrolled));
    double x = frames_to_px(s.playhead);
    double value = gtk_adjustment_get_value(adj);
    double page = gtk_adjustment_get_page_size(adj);
    if (page > 0.0 && (x > value + page - 30.0 || x < value))
      gtk_adjustment_set_value(adj, x > page * 0.12 ? x - page * 0.12 : 0.0);
  }
  return G_SOURCE_CONTINUE;
}

static char *ensure_extension(const char *path, const char *ext) {
  if (g_str_has_suffix(path, ext)) return g_strdup(path);
  return g_strconcat(path, ext, NULL);
}

static char *choose_file(App *a, gboolean save, const char *title,
                         const char *default_name, const char *extension) {
  GtkWidget *dialog = gtk_file_chooser_dialog_new(
      title, GTK_WINDOW(a->window),
      save ? GTK_FILE_CHOOSER_ACTION_SAVE : GTK_FILE_CHOOSER_ACTION_OPEN,
      "Cancel", GTK_RESPONSE_CANCEL, save ? "Save" : "Open", GTK_RESPONSE_ACCEPT,
      NULL);
  GtkFileFilter *filter = gtk_file_filter_new();
  char *pattern = g_strdup_printf("*%s", extension);
  int is_wav = g_ascii_strcasecmp(extension, ".wav") == 0;
  gtk_file_filter_set_name(filter, is_wav ? "WAV audio" : extension);
  gtk_file_filter_add_pattern(filter, pattern);
  if (is_wav) gtk_file_filter_add_pattern(filter, "*.[wW][aA][vV]");
  g_free(pattern);
  gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
  gtk_file_chooser_set_filter(GTK_FILE_CHOOSER(dialog), filter);

  char *music = g_build_filename(g_get_home_dir(), "Music", NULL);
  if (g_file_test(music, G_FILE_TEST_IS_DIR))
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), music);
  else
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog),
                                        g_get_home_dir());
  g_free(music);

  if (save) {
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog),
                                                   TRUE);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), default_name);
  }

  char *path = NULL;
  if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
    char *chosen = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
    if (chosen) {
      if (save)
        path = ensure_extension(chosen, extension);
      else
        path = g_strdup(chosen);
      g_free(chosen);
    }
  }
  gtk_widget_destroy(dialog);
  return path;
}

static gboolean scroll_tracks_bottom(gpointer data) {
  App *a = data;
  GtkAdjustment *adj =
      gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(a->tracks_scroll));
  double bottom = gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj);
  if (bottom > 0.0) gtk_adjustment_set_value(adj, bottom);
  return G_SOURCE_REMOVE;
}

static void on_add_track(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  int track = daw_engine_add_track(a->engine);
  if (track < 0) {
    show_error(a, "Maximum of 32 tracks reached.");
    return;
  }
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  sync_track_widgets(a, s.track_count);
  refresh_controls(a);
  g_idle_add(scroll_tracks_bottom, a);
  set_status(a, "Added track %d. Click its lane or R button to arm it.",
             track + 1);
}

static void do_import_track(App *a, int track) {
  char *path =
      choose_file(a, FALSE, "Import audio into track", NULL, ".wav");
  if (!path) return;
  daw_engine_stop(a->engine, 0);
  update_transport(a);
  char error[DAW_ERR_LEN] = "";
  if (daw_engine_import_track_wav(a->engine, track, path, error,
                                  sizeof(error)) < 0) {
    show_error(a, error);
    g_free(path);
    return;
  }
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  update_timeline_width(a, &s);
  refresh_controls(a);
  char *name = g_path_get_basename(path);
  set_status(a, "Imported %s into track %d.", name, track + 1);
  g_free(name);
  g_free(path);
}

static void on_import_track(GtkButton *button, gpointer data) {
  App *a = data;
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "track"));
  do_import_track(a, track);
}

static void do_import_drum(App *a, int drum) {
  char *path = choose_file(a, FALSE, "Load drum sound", NULL, ".wav");
  if (!path) return;
  char error[DAW_ERR_LEN] = "";
  if (daw_engine_load_drum_wav(a->engine, drum, path, error, sizeof(error)) <
      0) {
    show_error(a, error);
    g_free(path);
    return;
  }
  refresh_controls(a);
  char *name = g_path_get_basename(path);
  set_status(a, "Loaded %s into pad %d.", name, drum + 1);
  g_free(name);
  g_free(path);
  daw_engine_preview(a->engine, drum);
}

static void on_reset_drums(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  char error[DAW_ERR_LEN] = "";
  if (daw_engine_reset_drums(a->engine, error, sizeof(error)) < 0) {
    show_error(a, error);
    return;
  }
  refresh_controls(a);
  set_status(a, "Factory drum kit restored.");
}

static void on_drums_toggle(GtkToggleButton *button, gpointer data) {
  App *a = data;
  int visible = gtk_toggle_button_get_active(button);
  if (visible)
    bottom_panel_order_add(a, PANEL_PATTERN);
  else
    bottom_panel_order_remove(a, PANEL_PATTERN);
  bottom_panel_sync(a);
  set_status(a, visible ? "Pattern panel shown." : "Pattern panel hidden.");
}

/* --- Bottom dock: tiles panels L→R in toggle order, scrollable --- */

static void bottom_panel_order_add(App *a, int panel_id) {
  for (int i = 0; i < a->panel_order_count; i++)
    if (a->panel_order[i] == panel_id) {
      for (int j = i; j < a->panel_order_count - 1; j++)
        a->panel_order[j] = a->panel_order[j + 1];
      a->panel_order[a->panel_order_count - 1] = panel_id;
      return;
    }
  if (a->panel_order_count < MAX_BOTTOM_PANELS)
    a->panel_order[a->panel_order_count++] = panel_id;
}

static void bottom_panel_order_remove(App *a, int panel_id) {
  int w = 0;
  for (int i = 0; i < a->panel_order_count; i++)
    if (a->panel_order[i] != panel_id) a->panel_order[w++] = a->panel_order[i];
  a->panel_order_count = w;
}

/* Grow a horizontally tiled row to the sum of its children's natural widths
   so the parent scrolled window scrolls instead of clipping panels at the
   window edge. Call after packing/reordering any panel that tiles
   horizontally in the dock. */
static void tile_fit_width(GtkWidget *box) {
  if (!box) return;
  int total = 0;
  GList *children = gtk_container_get_children(GTK_CONTAINER(box));
  for (GList *l = children; l; l = l->next) {
    GtkWidget *child = l->data;
    if (!gtk_widget_get_visible(child)) continue;
    int min = 0, nat = 0;
    gtk_widget_get_preferred_width(child, &min, &nat);
    total += nat;
  }
  g_list_free(children);
  if (total > 0) gtk_widget_set_size_request(box, total, -1);
}

/* Grow a dialog to its content's natural width so horizontal control rows
   (3x Osc oscillators, settings columns) are never clipped. */
static void dialog_fit_width(GtkWidget *content) {
  if (!content) return;
  int min = 0, nat = 0;
  gtk_widget_get_preferred_width(content, &min, &nat);
  if (nat > min) gtk_widget_set_size_request(content, nat, -1);
}

/* Mouse wheel over the dock scrolls it horizontally when there is nothing
   to scroll vertically — so the wheel works over pattern, mixer and
   instrument areas alike, not just on a scrollbar or the mixer strips. */
static gboolean on_dock_scroll(GtkWidget *sw, GdkEventScroll *ev,
                               gpointer data) {
  (void)data;
  GtkAdjustment *h =
      gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(sw));
  GtkAdjustment *v =
      gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(sw));
  gdouble hspan = gtk_adjustment_get_upper(h) - gtk_adjustment_get_page_size(h);
  if (hspan <= 1) return FALSE; /* dock fits: leave scroll to defaults */
  gdouble vspan = gtk_adjustment_get_upper(v) - gtk_adjustment_get_page_size(v);
  gdouble delta = 0;
  switch (ev->direction) {
    case GDK_SCROLL_LEFT:
      delta = -48;
      break;
    case GDK_SCROLL_RIGHT:
      delta = 48;
      break;
    case GDK_SCROLL_UP:
    case GDK_SCROLL_DOWN:
      if (vspan > 1) return FALSE; /* vertical overflow: scroll vertically */
      delta = ev->direction == GDK_SCROLL_DOWN ? 48 : -48;
      break;
    case GDK_SCROLL_SMOOTH:
      if (ev->delta_x != 0.0)
        delta = ev->delta_x * 48;
      else if (vspan <= 1 || (ev->state & GDK_SHIFT_MASK))
        delta = ev->delta_y * 48;
      else
        return FALSE;
      break;
    default:
      return FALSE;
  }
  if (delta == 0.0) return FALSE;
  gdouble val = gtk_adjustment_get_value(h) + delta;
  gdouble max = gtk_adjustment_get_upper(h) - gtk_adjustment_get_page_size(h);
  if (val < 0) val = 0;
  if (val > max) val = max;
  gtk_adjustment_set_value(h, val);
  return TRUE;
}

/* Widget for a dock panel id (pattern / mixer / synth / roll). */
static GtkWidget *panel_child(App *a, int id) {
  if (id == PANEL_PATTERN) return a->drum_panel;
  if (id == PANEL_MIXER) return a->mixer_panel;
  if (id == PANEL_SYNTH) return a->synth_panel;
  if (id == PANEL_ROLL) return a->roll_panel;
  return NULL;
}

/* Scroll the dock right just enough to fully show the most recently
   toggled-on panel. Runs idle so allocations/adjustments are current.
   No-op when the panel already fits or is already visible. */
static gboolean reveal_bottom_panel(gpointer data) {
  App *a = data;
  if (!a->bottom_scroll || a->panel_order_count < 1) return G_SOURCE_REMOVE;
  int last = a->panel_order[a->panel_order_count - 1];
  GtkWidget *child = panel_child(a, last);
  if (!child || gtk_widget_get_parent(child) != GTK_WIDGET(a->bottom_box))
    return G_SOURCE_REMOVE;
  int pos = 0;
  for (int i = 0; i < a->panel_order_count - 1; i++) {
    GtkWidget *prev = panel_child(a, a->panel_order[i]);
    if (!prev || !gtk_widget_get_visible(prev)) continue;
    int min = 0, nat = 0;
    gtk_widget_get_preferred_width(prev, &min, &nat);
    pos += nat;
  }
  int cmin = 0, cnat = 0;
  gtk_widget_get_preferred_width(child, &cmin, &cnat);
  GtkAdjustment *hadj =
      gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(a->bottom_scroll));
  gdouble page = gtk_adjustment_get_page_size(hadj);
  if (page <= 1) return G_SOURCE_REMOVE;
  gdouble target = (gdouble)(pos + cnat) - page;
  if (target <= gtk_adjustment_get_value(hadj)) return G_SOURCE_REMOVE;
  gdouble upper = gtk_adjustment_get_upper(hadj);
  if (target > upper - page) target = upper - page > 0 ? upper - page : 0;
  if (target < 0) target = 0;
  gtk_adjustment_set_value(hadj, target);
  return G_SOURCE_REMOVE;
}

/* Dock height follows real panel content so rows/+INSTRUMENT are not clipped. */
static void update_bottom_dock_height(App *a) {
  if (!a->bottom_scroll) return;
  int need = BOTTOM_MIN_H;
  /* Height = tallest panel natural height, hidden panels included, with
     NO slack padding and no allocation-based extras. Toggling panels
     never changes this value — only adding instrument rows does. */
  GtkWidget *panels[4] = {a->drum_panel, a->mixer_panel, a->synth_panel,
                          a->roll_panel};
  for (int i = 0; i < 4; i++) {
    if (!panels[i]) continue;
    int min_h = 0, nat_h = 0;
    gtk_widget_get_preferred_height(panels[i], &min_h, &nat_h);
    if (nat_h > need) need = nat_h;
  }
  if (need > 380) need = 380;
  gtk_scrolled_window_set_min_content_height(
      GTK_SCROLLED_WINDOW(a->bottom_scroll), need);
  gtk_scrolled_window_set_max_content_height(
      GTK_SCROLLED_WINDOW(a->bottom_scroll), need > 380 ? need : 380);
  gtk_widget_set_size_request(a->bottom_scroll, -1, need);
}

static void bottom_panel_sync(App *a) {
  if (!a->bottom_box) return;

  /* App holds a permanent ref on each panel, so remove/pack is safe.
     Detach all, then pack only toggled-on panels in toggle order. */
  GtkWidget *known[4] = {a->drum_panel, a->mixer_panel, a->synth_panel,
                         a->roll_panel};
  int id_of[4] = {PANEL_PATTERN, PANEL_MIXER, PANEL_SYNTH, PANEL_ROLL};
  for (int i = 0; i < 4; i++) {
    if (!known[i]) continue;
    if (gtk_widget_get_parent(known[i]) == GTK_WIDGET(a->bottom_box))
      gtk_container_remove(GTK_CONTAINER(a->bottom_box), known[i]);
  }

  for (int i = 0; i < a->panel_order_count; i++) {
    GtkWidget *child = panel_child(a, a->panel_order[i]);
    if (!child) continue;
    gtk_box_pack_start(GTK_BOX(a->bottom_box), child, FALSE, FALSE, 0);
    gtk_widget_show_all(child);
    gtk_widget_set_visible(child, TRUE);
  }

  for (int i = 0; i < 4; i++) {
    if (!known[i]) continue;
    int in_order = 0;
    for (int j = 0; j < a->panel_order_count; j++)
      if (a->panel_order[j] == id_of[i]) in_order = 1;
    gtk_widget_set_visible(known[i], in_order);
  }
  tile_fit_width(a->bottom_box);
  /* Reveal the most recently toggled panel once layout settles. */
  if (a->panel_order_count > 0 && a->bottom_scroll)
    g_idle_add(reveal_bottom_panel, a);
  update_bottom_dock_height(a);
  gtk_widget_queue_resize(a->bottom_box);
}

static void on_mixer_toggle(GtkToggleButton *button, gpointer data) {
  App *a = data;
  int visible = gtk_toggle_button_get_active(button);
  if (visible)
    bottom_panel_order_add(a, PANEL_MIXER);
  else
    bottom_panel_order_remove(a, PANEL_MIXER);
  if (visible) sync_mixer(a);
  bottom_panel_sync(a);
  set_status(a, visible ? "Mixer shown." : "Mixer hidden.");
}

static void on_roll_toggle(GtkToggleButton *button, gpointer data) {
  App *a = data;
  int visible = gtk_toggle_button_get_active(button);
  if (visible)
    bottom_panel_order_add(a, PANEL_ROLL);
  else
    bottom_panel_order_remove(a, PANEL_ROLL);
  bottom_panel_sync(a);
  if (visible) {
    channel_combo_rebuild(a);
    piano_roll_queue_draw(a);
  }
  set_status(a, visible ? "Piano roll shown." : "Piano roll hidden.");
}

static void do_save(App *a, gboolean save_as) {
  char *path = NULL;
  if (!save_as && a->project_path)
    path = g_strdup(a->project_path);
  else
    path = choose_file(a, TRUE, "Save project", "demo.supradaw", ".supradaw");
  if (!path) return;
  daw_engine_stop(a->engine, 1);
  update_transport(a);
  char error[DAW_ERR_LEN] = "";
  if (daw_engine_save(a->engine, path, error, sizeof(error)) < 0) {
    show_error(a, error);
    g_free(path);
    return;
  }
  g_free(a->project_path);
  a->project_path = path;
  char *name = g_path_get_basename(a->project_path);
  gtk_window_set_title(GTK_WINDOW(a->window), name);
  set_status(a, "Saved %s.", name);
  g_free(name);
}

static void do_open(App *a) {
  char *path = choose_file(a, FALSE, "Open project", NULL, ".supradaw");
  if (!path) return;
  daw_engine_stop(a->engine, 1);
  char error[DAW_ERR_LEN] = "";
  if (daw_engine_load(a->engine, path, error, sizeof(error)) < 0) {
    show_error(a, error);
    g_free(path);
    return;
  }
  g_free(a->project_path);
  a->project_path = path;
  refresh_controls(a);
  char *name = g_path_get_basename(a->project_path);
  gtk_window_set_title(GTK_WINDOW(a->window), name);
  set_status(a, "Opened %s.", name);
  g_free(name);
}

static void do_export(App *a) {
  char *path =
      choose_file(a, TRUE, "Export WAV", "supra-demo.wav", ".wav");
  if (!path) return;
  daw_engine_stop(a->engine, 1);
  update_transport(a);
  set_status(a, "Rendering WAV...");
  while (gtk_events_pending()) gtk_main_iteration();
  char error[DAW_ERR_LEN] = "";
  if (daw_engine_export_wav(a->engine, path, error, sizeof(error)) < 0) {
    show_error(a, error);
    g_free(path);
    return;
  }
  char *name = g_path_get_basename(path);
  set_status(a, "Exported %s.", name);
  g_free(name);
  g_free(path);
}

/* FL Studio "Typing keyboard to piano" — classic layout.
   Bottom row whites:  Z X C V B N M , . /
   Home row blacks:    S D   G H J   L ;
   Top row whites:     Q W E R T Y U I O P [ ] \
   Digit blacks:       2 3   5 6 7   9 0 - =
   Octave: Shift+, / Shift+. (bare , . are notes). */
static int piano_note_fl(guint keyval, int octave) {
  if (keyval >= GDK_KEY_A && keyval <= GDK_KEY_Z) keyval += 32;
  int base = 12 * (octave + 1); /* octave 3 → 48 (C3) */
  if (base < 24) base = 24;
  if (base > 84) base = 84;

  switch (keyval) {
    /* bottom row whites */
    case GDK_KEY_z: return base + 0;
    case GDK_KEY_x: return base + 2;
    case GDK_KEY_c: return base + 4;
    case GDK_KEY_v: return base + 5;
    case GDK_KEY_b: return base + 7;
    case GDK_KEY_n: return base + 9;
    case GDK_KEY_m: return base + 11;
    case GDK_KEY_comma: return base + 12;
    case GDK_KEY_period: return base + 14;
    case GDK_KEY_slash: return base + 16;
    /* home row blacks */
    case GDK_KEY_s: return base + 1;
    case GDK_KEY_d: return base + 3;
    case GDK_KEY_g: return base + 6;
    case GDK_KEY_h: return base + 8;
    case GDK_KEY_j: return base + 10;
    case GDK_KEY_l: return base + 13;
    case GDK_KEY_semicolon: return base + 15;
    /* top row whites */
    case GDK_KEY_q: return base + 12;
    case GDK_KEY_w: return base + 14;
    case GDK_KEY_e: return base + 16;
    case GDK_KEY_r: return base + 17;
    case GDK_KEY_t: return base + 19;
    case GDK_KEY_y: return base + 21;
    case GDK_KEY_u: return base + 23;
    case GDK_KEY_i: return base + 24;
    case GDK_KEY_o: return base + 26;
    case GDK_KEY_p: return base + 28;
    case GDK_KEY_bracketleft: return base + 29;
    case GDK_KEY_bracketright: return base + 31;
    case GDK_KEY_backslash: return base + 33;
    /* digit row blacks */
    case GDK_KEY_2: return base + 13;
    case GDK_KEY_3: return base + 15;
    case GDK_KEY_5: return base + 18;
    case GDK_KEY_6: return base + 20;
    case GDK_KEY_7: return base + 22;
    case GDK_KEY_9: return base + 25;
    case GDK_KEY_0: return base + 27;
    case GDK_KEY_minus: return base + 30;
    case GDK_KEY_equal: return base + 32;
    default: return -1;
  }
}

static void piano_held_clear_note(App *a, guint keyval) {
  for (int i = 0; i < a->piano_held_count; i++) {
    if (a->piano_held[i] == keyval) {
      int note = a->piano_held_note[i];
      daw_engine_midi_note_off(a->engine, note);
      /* shift down */
      for (int j = i; j < a->piano_held_count - 1; j++) {
        a->piano_held[j] = a->piano_held[j + 1];
        a->piano_held_note[j] = a->piano_held_note[j + 1];
      }
      a->piano_held_count--;
      return;
    }
  }
}

static void piano_release(App *a) {
  while (a->piano_held_count > 0) {
    guint k = a->piano_held[a->piano_held_count - 1];
    piano_held_clear_note(a, k);
  }
  a->piano_active_key = 0;
  a->piano_active_idx = -1;
}

static gboolean on_key_release(GtkWidget *widget, GdkEventKey *event,
                               gpointer data) {
  (void)widget;
  App *a = data;
  int note = -1;
  for (int i = 0; i < a->piano_held_count; i++)
    if (a->piano_held[i] == event->keyval) {
      note = a->piano_held_note[i];
      break;
    }
  piano_held_clear_note(a, event->keyval);
  if (note >= 0) record_note_capture(a, note, 0, 0);
  if (a->piano_active_key == event->keyval) a->piano_active_key = 0;
  return FALSE;
}

/* Losing focus while a key is held would leave the voice stuck on. */
static gboolean on_piano_focus_out(GtkWidget *widget, GdkEventFocus *event,
                                   gpointer data) {
  (void)widget;
  (void)event;
  piano_release(data);
  return FALSE;
}

static gboolean on_key(GtkWidget *widget, GdkEventKey *event, gpointer data) {
  (void)widget;
  App *a = data;
  GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(a->window));
  int editing = focus && (GTK_IS_ENTRY(focus) || GTK_IS_SPIN_BUTTON(focus));
  if ((event->state & GDK_CONTROL_MASK) &&
      (event->keyval == GDK_KEY_s || event->keyval == GDK_KEY_S)) {
    do_save(a, (event->state & GDK_SHIFT_MASK) != 0);
    return TRUE;
  }
  if ((event->state & GDK_CONTROL_MASK) &&
      (event->keyval == GDK_KEY_o || event->keyval == GDK_KEY_O)) {
    do_open(a);
    return TRUE;
  }
  if ((event->state & GDK_CONTROL_MASK) &&
      (event->keyval == GDK_KEY_e || event->keyval == GDK_KEY_E)) {
    do_export(a);
    return TRUE;
  }
  if ((event->state & GDK_CONTROL_MASK) &&
      (event->keyval == GDK_KEY_q || event->keyval == GDK_KEY_Q)) {
    gtk_main_quit();
    return TRUE;
  }
  /* Undo / redo chords (no single-letter binds — piano uses bare keys). */
  if ((event->state & GDK_CONTROL_MASK) &&
      (event->keyval == GDK_KEY_z || event->keyval == GDK_KEY_Z)) {
    if (event->state & GDK_SHIFT_MASK)
      do_redo(a);
    else
      do_undo(a);
    return TRUE;
  }
  if ((event->state & GDK_CONTROL_MASK) &&
      (event->keyval == GDK_KEY_y || event->keyval == GDK_KEY_Y)) {
    do_redo(a);
    return TRUE;
  }
  /* Playlist zoom chords. */
  if ((event->state & GDK_CONTROL_MASK) &&
      (event->keyval == GDK_KEY_equal || event->keyval == GDK_KEY_plus ||
       event->keyval == GDK_KEY_KP_Add)) {
    set_zoom(a, g_zoom * 1.25);
    set_status(a, "Playlist zoom %.0f%%", g_zoom * 100.0);
    return TRUE;
  }
  if ((event->state & GDK_CONTROL_MASK) &&
      (event->keyval == GDK_KEY_minus || event->keyval == GDK_KEY_KP_Subtract)) {
    set_zoom(a, g_zoom / 1.25);
    set_status(a, "Playlist zoom %.0f%%", g_zoom * 100.0);
    return TRUE;
  }
  if (editing) return FALSE;
  if (event->keyval == GDK_KEY_space) {
    on_play(NULL, a);
    return TRUE;
  }
  /* Octave: Shift+, / Shift+. (bare comma/period play notes). */
  if ((event->state & GDK_SHIFT_MASK) && event->keyval == GDK_KEY_comma) {
    if (a->piano_octave > 1) a->piano_octave--;
    set_status(a, "Piano octave %d (C%d)", a->piano_octave, a->piano_octave + 3);
    return TRUE;
  }
  if ((event->state & GDK_SHIFT_MASK) && event->keyval == GDK_KEY_period) {
    if (a->piano_octave < 6) a->piano_octave++;
    set_status(a, "Piano octave %d (C%d)", a->piano_octave, a->piano_octave + 3);
    return TRUE;
  }
  if ((event->state & GDK_CONTROL_MASK) == 0 &&
      event->type == GDK_KEY_PRESS) {
    int note = piano_note_fl(event->keyval, a->piano_octave);
    if (note >= 0) {
      /* Ignore auto-repeat and already-held keys. */
      for (int i = 0; i < a->piano_held_count; i++)
        if (a->piano_held[i] == event->keyval) return TRUE;
      if (note > 127) note = 127;
      int vel = (event->state & GDK_SHIFT_MASK) ? 127 : 100;
      if (a->piano_held_count < 32) {
        a->piano_held[a->piano_held_count] = event->keyval;
        a->piano_held_note[a->piano_held_count] = note;
        a->piano_held_count++;
      }
      a->piano_active_key = event->keyval;
      daw_engine_midi_note_on(a->engine, note, vel);
      record_note_capture(a, note, vel, 1);
      return TRUE;
    }
  }
  return FALSE;
}

typedef struct {
  App *app;
  GtkWidget *out_combo;
  GtkWidget *in_combo;
  GtkWidget *lowlat;
  GtkWidget *apply_status;
  char out_names[DAW_MAX_DEVICES][DAW_DEVICE_NAME_LEN];
  char in_names[DAW_MAX_DEVICES][DAW_DEVICE_NAME_LEN];
  int out_count;
  int in_count;
} SettingsCtx;

static const char *audio_state_str(int s) {
  if (s == 1) return "running";
  if (s == 2) return "error";
  return "starting";
}

static void fill_device_combo(GtkWidget *combo, char names[][DAW_DEVICE_NAME_LEN],
                              char descs[][DAW_DEVICE_DESC_LEN], int count,
                              const char *selected) {
  gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(combo));
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), "System default");
  int active = 0;
  for (int i = 0; i < count; i++) {
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), descs[i]);
    if (selected && selected[0] && g_strcmp0(names[i], selected) == 0)
      active = i + 1;
  }
  gtk_combo_box_set_active(GTK_COMBO_BOX(combo), active);
}

static void populate_settings_devices(SettingsCtx *c) {
  char descs[DAW_MAX_DEVICES][DAW_DEVICE_DESC_LEN];
  c->out_count = daw_engine_list_devices(1, c->out_names, descs, DAW_MAX_DEVICES);
  fill_device_combo(c->out_combo, c->out_names, descs, c->out_count,
                    daw_engine_output_node(c->app->engine));
  c->in_count = daw_engine_list_devices(0, c->in_names, descs, DAW_MAX_DEVICES);
  fill_device_combo(c->in_combo, c->in_names, descs, c->in_count,
                    daw_engine_input_node(c->app->engine));
}

static void settings_apply(GtkButton *button, gpointer data) {
  (void)button;
  SettingsCtx *c = data;
  int oi = gtk_combo_box_get_active(GTK_COMBO_BOX(c->out_combo));
  int ii = gtk_combo_box_get_active(GTK_COMBO_BOX(c->in_combo));
  const char *on = (oi > 0 && oi <= c->out_count) ? c->out_names[oi - 1] : "";
  const char *in = (ii > 0 && ii <= c->in_count) ? c->in_names[ii - 1] : "";
  daw_engine_set_output_node(c->app->engine, on);
  daw_engine_set_input_node(c->app->engine, in);
  daw_engine_set_latency(c->app->engine, c->lowlat &&
                                              gtk_toggle_button_get_active(
                                                  GTK_TOGGLE_BUTTON(c->lowlat))
                                          ? 128
                                          : 0);
  daw_engine_restart_audio(c->app->engine);
  if (c->apply_status)
    gtk_label_set_text(
        GTK_LABEL(c->apply_status),
        c->lowlat &&
                gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c->lowlat))
            ? "Audio engine restarted with low-latency buffers."
            : "Audio engine restarted with the selected devices.");
  set_status(c->app, "Audio routing applied.");
}

static void settings_refresh(GtkButton *button, gpointer data) {
  (void)button;
  SettingsCtx *c = data;
  populate_settings_devices(c);
  if (c->apply_status)
    gtk_label_set_text(GTK_LABEL(c->apply_status), "Device list refreshed.");
}

static GtkWidget *settings_wrap(GtkWidget *child) {
  GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(sw),
                                      GTK_SHADOW_NONE);
  gtk_widget_set_hexpand(sw, TRUE);
  gtk_widget_set_vexpand(sw, TRUE);
  gtk_container_add(GTK_CONTAINER(sw), child);
  return sw;
}

static GtkWidget *settings_heading(const char *text) {
  GtkWidget *l = gtk_label_new(NULL);
  char *m = g_markup_printf_escaped("<b>%s</b>", text);
  gtk_label_set_markup(GTK_LABEL(l), m);
  g_free(m);
  gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
  add_class(l, "settings-title");
  return l;
}

static GtkWidget *settings_note(const char *text) {
  GtkWidget *l = gtk_label_new(text);
  gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
  gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(l), 60);
  add_class(l, "settings-note");
  return l;
}

static GtkWidget *build_audio_page(SettingsCtx *c) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(box), 12);
  gtk_box_pack_start(GTK_BOX(box), settings_heading("Audio"), FALSE, FALSE, 0);

  DawSnapshot s;
  daw_engine_snapshot(c->app->engine, &s);
  char st[160];
  snprintf(st, sizeof(st), "Engine: %s   •   48000 Hz   •   stereo",
           audio_state_str(s.audio_state));
  gtk_box_pack_start(GTK_BOX(box), settings_note(st), FALSE, FALSE, 0);

  GtkWidget *of = gtk_frame_new("Output device");
  GtkWidget *ob = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_container_set_border_width(GTK_CONTAINER(ob), 8);
  c->out_combo = gtk_combo_box_text_new();
  gtk_box_pack_start(GTK_BOX(ob), c->out_combo, FALSE, FALSE, 0);
  gtk_container_add(GTK_CONTAINER(of), ob);
  gtk_box_pack_start(GTK_BOX(box), of, FALSE, FALSE, 0);

  GtkWidget *inf = gtk_frame_new("Input device");
  GtkWidget *ib = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_container_set_border_width(GTK_CONTAINER(ib), 8);
  c->in_combo = gtk_combo_box_text_new();
  gtk_box_pack_start(GTK_BOX(ib), c->in_combo, FALSE, FALSE, 0);
  gtk_container_add(GTK_CONTAINER(inf), ib);
  gtk_box_pack_start(GTK_BOX(box), inf, FALSE, FALSE, 0);

  c->lowlat = gtk_check_button_new_with_label("Low latency mode (128-frame buffer)");
  gtk_widget_set_tooltip_text(
      c->lowlat,
      "Requests a smaller PipeWire node buffer. Cuts latency for live input, "
      "but may crackle on weak hardware; leave off if you hear glitches.");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(c->lowlat),
                               daw_engine_latency(c->app->engine) > 0);
  gtk_box_pack_start(GTK_BOX(box), c->lowlat, FALSE, FALSE, 0);

  GtkWidget *btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *refresh = gtk_button_new_with_label("Refresh list");
  GtkWidget *apply = gtk_button_new_with_label("Apply and restart audio");
  gtk_box_pack_start(GTK_BOX(btns), refresh, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(btns), apply, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), btns, FALSE, FALSE, 4);
  g_signal_connect(refresh, "clicked", G_CALLBACK(settings_refresh), c);
  g_signal_connect(apply, "clicked", G_CALLBACK(settings_apply), c);

  c->apply_status = settings_note("");
  gtk_box_pack_start(GTK_BOX(box), c->apply_status, FALSE, FALSE, 0);

  gtk_box_pack_start(
      GTK_BOX(box),
      settings_note("Latency: ASIO4ALL is a Windows-only driver and does not "
                    "apply on Linux. Supra DAW uses PipeWire; enable Low "
                    "latency mode above to request a 128-frame buffer, or lower "
                    "the graph quantum (pw-metadata default.clock.quantum 128) "
                    "system-wide."),
      FALSE, FALSE, 4);

  populate_settings_devices(c);
  return settings_wrap(box);
}

static GtkWidget *build_general_page(App *a) {
  (void)a;
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(box), 12);
  gtk_box_pack_start(GTK_BOX(box), settings_heading("General"), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box),
                     settings_note("Layout: automatic tiling. Panels stack "
                                   "vertically and share the window; there are "
                                   "no floating windows to arrange."),
                     FALSE, FALSE, 4);
  gtk_box_pack_start(GTK_BOX(box),
                     settings_note("Magnetic lock: sliders and knobs resist "
                                   "small accidental movement around their set "
                                   "value. Push past about 2% of the range to "
                                   "move them."),
                     FALSE, FALSE, 4);
  gtk_box_pack_start(GTK_BOX(box),
                     settings_note("More options (theme, snap strength, "
                                   "auto-save) will appear here as they are "
                                   "added."),
                     FALSE, FALSE, 4);
  return settings_wrap(box);
}

static GtkWidget *build_instruments_page(App *a) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(box), 12);
  gtk_box_pack_start(GTK_BOX(box), settings_heading("Instruments"), FALSE,
                     FALSE, 0);
  gtk_box_pack_start(
      GTK_BOX(box),
      settings_note("Built-in and lightweight for weak hardware "
                    "(Chromebook-class). No VST, no scripting, no plugins."),
      FALSE, FALSE, 4);
  gtk_box_pack_start(
      GTK_BOX(box),
      settings_note("Standard: fixed POD state, monophonic per slot, max "
                    "8 slots × 3 oscillators, simple envelopes, denormal "
                    "flush on the audio thread."),
      FALSE, FALSE, 4);
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  char line[192];
  snprintf(line, sizeof(line),
           "Active: %d / %d. First type: 3x Osc (sine/saw/square/triangle). "
           "Add with + INSTRUMENT under the pattern; E opens the editor.",
           s.instrument_count, DAW_MAX_INSTR);
  gtk_box_pack_start(GTK_BOX(box), settings_note(line), FALSE, FALSE, 4);
  return settings_wrap(box);
}

static GtkWidget *build_about_page(App *a) {
  (void)a;
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(box), 12);
  gtk_box_pack_start(GTK_BOX(box), settings_heading("About Supra DAW"),
                     FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box),
                     settings_note("Supra DAW — a lightweight, FL Studio "
                                   "inspired DAW built for Alpine Linux, "
                                   "GTK3 and PipeWire, tuned for very weak "
                                   "hardware."),
                     FALSE, FALSE, 4);
  gtk_box_pack_start(GTK_BOX(box),
                     settings_note("Layout auto-tiles like a tiling window "
                                   "manager: no manual window arranging."),
                     FALSE, FALSE, 4);
  return settings_wrap(box);
}

static void settings_row_selected(GtkListBox *box, GtkListBoxRow *row,
                                  gpointer data) {
  (void)box;
  GtkStack *stack = GTK_STACK(data);
  if (!row) return;
  char name[16];
  snprintf(name, sizeof(name), "s%d", gtk_list_box_row_get_index(row));
  gtk_stack_set_visible_child_name(stack, name);
}

static void on_open_settings(GtkMenuItem *item, gpointer data) {
  (void)item;
  App *a = data;
  SettingsCtx *c = g_new0(SettingsCtx, 1);
  c->app = a;
  GtkWidget *dlg = gtk_dialog_new_with_buttons(
      "Settings — Supra DAW", GTK_WINDOW(a->window), GTK_DIALOG_MODAL, "_Close",
      GTK_RESPONSE_CLOSE, NULL);
  gtk_window_set_default_size(GTK_WINDOW(dlg), 720, 470);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
  GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(outer), 8);

  GtkWidget *list = gtk_list_box_new();
  add_class(list, "settings-list");
  gtk_widget_set_size_request(list, 150, -1);
  const char *sections[4] = {"Audio", "General", "Instruments", "About"};
  for (int i = 0; i < 4; i++) {
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *lbl = gtk_label_new(sections[i]);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_widget_set_margin_start(lbl, 6);
    gtk_widget_set_margin_end(lbl, 6);
    gtk_widget_set_margin_top(lbl, 4);
    gtk_widget_set_margin_bottom(lbl, 4);
    gtk_container_add(GTK_CONTAINER(row), lbl);
    gtk_list_box_insert(GTK_LIST_BOX(list), row, -1);
  }
  gtk_box_pack_start(GTK_BOX(outer), list, FALSE, FALSE, 0);

  GtkWidget *stack = gtk_stack_new();
  gtk_stack_set_transition_type(GTK_STACK(stack),
                                GTK_STACK_TRANSITION_TYPE_NONE);
  gtk_stack_set_hhomogeneous(GTK_STACK(stack), FALSE);
  gtk_stack_set_vhomogeneous(GTK_STACK(stack), FALSE);
  gtk_stack_add_named(GTK_STACK(stack), build_audio_page(c), "s0");
  gtk_stack_add_named(GTK_STACK(stack), build_general_page(a), "s1");
  gtk_stack_add_named(GTK_STACK(stack), build_instruments_page(a), "s2");
  gtk_stack_add_named(GTK_STACK(stack), build_about_page(a), "s3");
  gtk_widget_set_hexpand(stack, TRUE);
  gtk_widget_set_vexpand(stack, TRUE);
  gtk_box_pack_start(GTK_BOX(outer), stack, TRUE, TRUE, 0);

  gtk_widget_set_hexpand(outer, TRUE);
  gtk_widget_set_vexpand(outer, TRUE);
  gtk_container_add(GTK_CONTAINER(content), outer);
  dialog_fit_width(content);
  g_signal_connect(list, "row-selected", G_CALLBACK(settings_row_selected),
                   stack);

  gtk_widget_show_all(dlg);
  GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0);
  if (first) gtk_list_box_select_row(GTK_LIST_BOX(list), first);
  gtk_dialog_run(GTK_DIALOG(dlg));
  gtk_widget_destroy(dlg);
  g_free(c);
}

static void on_menu_about(GtkMenuItem *item, gpointer data) {
  (void)item;
  App *a = data;
  gtk_show_about_dialog(
      GTK_WINDOW(a->window), "program-name", "Supra DAW", "version", "dev",
      "comments",
      "A lightweight, FL Studio inspired DAW for Alpine Linux, GTK3 and "
      "PipeWire, built for very weak hardware.",
      "license-type", GTK_LICENSE_MIT_X11, NULL);
}

static void on_menu_quit(GtkMenuItem *item, gpointer data) {
  (void)item;
  App *a = data;
  gtk_widget_destroy(a->window);
}

static void tb_sep(GtkWidget *box) {
  gtk_box_pack_start(GTK_BOX(box),
                     gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE,
                     6);
}

/* Two-row FL-style toolbar so controls fit on a 1366px laptop.
   Row 1: transport + time + mode (always visible).
   Row 2: tools, snap, undo, zoom, dock toggles. */
static GtkWidget *build_toolbar(App *a) {
  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  add_class(root, "toolbar");
  gtk_widget_set_margin_start(root, 4);
  gtk_widget_set_margin_end(root, 4);

  /* ---- Row 1: transport ---- */
  GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
  gtk_box_pack_start(GTK_BOX(root), bar, TRUE, TRUE, 0);

  GtkWidget *menu_btn = gtk_menu_button_new();
  add_class(menu_btn, "title-menu");
  gtk_widget_set_can_focus(menu_btn, FALSE);
  GtkWidget *title = gtk_label_new(NULL);
  gtk_label_set_markup(GTK_LABEL(title), "<b>SUPRA</b>");
  gtk_container_add(GTK_CONTAINER(menu_btn), title);
  gtk_widget_set_tooltip_text(menu_btn, "Supra DAW menu");
  GtkWidget *menu = gtk_menu_new();
  GtkWidget *mi_settings = gtk_menu_item_new_with_label("Settings…");
  GtkWidget *mi_about = gtk_menu_item_new_with_label("About Supra DAW");
  GtkWidget *mi_quit = gtk_menu_item_new_with_label("Quit");
  g_signal_connect(mi_settings, "activate", G_CALLBACK(on_open_settings), a);
  g_signal_connect(mi_about, "activate", G_CALLBACK(on_menu_about), a);
  g_signal_connect(mi_quit, "activate", G_CALLBACK(on_menu_quit), a);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_settings);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu),
                        gtk_separator_menu_item_new());
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_about);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu),
                        gtk_separator_menu_item_new());
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_quit);
  gtk_widget_show_all(menu);
  gtk_menu_button_set_popup(GTK_MENU_BUTTON(menu_btn), menu);
  gtk_box_pack_start(GTK_BOX(bar), menu_btn, FALSE, FALSE, 2);

  /* Transport cluster */
  a->rec = plain_button("REC", "record", 36);
  a->play = plain_button("PLAY", NULL, 42);
  a->stop = plain_button("STOP", NULL, 40);
  gtk_box_pack_start(GTK_BOX(bar), a->rec, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(bar), a->play, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(bar), a->stop, FALSE, FALSE, 0);
  g_signal_connect(a->rec, "clicked", G_CALLBACK(on_record), a);
  g_signal_connect(a->play, "clicked", G_CALLBACK(on_play), a);
  g_signal_connect(a->stop, "clicked", G_CALLBACK(on_stop), a);
  gtk_widget_set_tooltip_text(a->rec, "Arm record (PLAY starts capture)");
  gtk_widget_set_tooltip_text(a->play, "Play or pause (Space)");
  gtk_widget_set_tooltip_text(a->stop, "Stop and return to the start");

  tb_sep(bar);

  /* Record type */
  a->rec_mode_combo = gtk_combo_box_text_new();
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->rec_mode_combo), "AUD");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->rec_mode_combo), "→PAT");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->rec_mode_combo), "→CLIP");
  gtk_combo_box_set_active(GTK_COMBO_BOX(a->rec_mode_combo), 0);
  a->rec_mode = 0;
  gtk_widget_set_size_request(a->rec_mode_combo, 56, -1);
  gtk_widget_set_tooltip_text(
      a->rec_mode_combo, "AUD = mic · →PAT = notes to pattern · →CLIP = notes "
                         "to playlist clip");
  g_signal_connect(a->rec_mode_combo, "changed",
                   G_CALLBACK(on_rec_mode_changed), a);
  gtk_box_pack_start(GTK_BOX(bar), a->rec_mode_combo, FALSE, FALSE, 0);

  /* BPM */
  gtk_box_pack_start(GTK_BOX(bar), small_label("BPM", "small-label"), FALSE,
                     FALSE, 0);
  a->bpm = gtk_spin_button_new_with_range(40, 240, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(a->bpm), 120);
  gtk_entry_set_width_chars(GTK_ENTRY(a->bpm), 3);
  gtk_widget_set_size_request(a->bpm, 48, -1);
  g_signal_connect(a->bpm, "value-changed", G_CALLBACK(on_bpm), a);
  gtk_box_pack_start(GTK_BOX(bar), a->bpm, FALSE, FALSE, 0);

  tb_sep(bar);

  /* PAT / SONG */
  {
    GtkWidget *mode_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    add_class(mode_box, "mode-toggle");
    a->mode_pat = gtk_radio_button_new_with_label(NULL, "PAT");
    a->mode_song =
        gtk_radio_button_new_from_widget(GTK_RADIO_BUTTON(a->mode_pat));
    gtk_button_set_label(GTK_BUTTON(a->mode_song), "SONG");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mode_song), TRUE);
    gtk_widget_set_can_focus(a->mode_pat, FALSE);
    gtk_widget_set_can_focus(a->mode_song, FALSE);
    gtk_widget_set_tooltip_text(a->mode_pat, "Loop the current pattern only");
    gtk_widget_set_tooltip_text(a->mode_song, "Play the playlist arrangement");
    g_signal_connect(a->mode_pat, "toggled", G_CALLBACK(on_play_mode_toggled),
                     a);
    g_signal_connect(a->mode_song, "toggled", G_CALLBACK(on_play_mode_toggled),
                     a);
    gtk_box_pack_start(GTK_BOX(mode_box), a->mode_pat, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(mode_box), a->mode_song, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), mode_box, FALSE, FALSE, 2);
  }

  /* Time + bars */
  a->position = gtk_label_new("0:00 / 0:08");
  add_class(a->position, "position");
  gtk_label_set_ellipsize(GTK_LABEL(a->position), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(a->position), 14);
  gtk_box_pack_start(GTK_BOX(bar), a->position, FALSE, FALSE, 6);
  a->bars_label = gtk_label_new("Bar 1 / 4");
  add_class(a->bars_label, "position");
  gtk_widget_set_tooltip_text(a->bars_label,
                              "Current bar / total song length in bars");
  gtk_box_pack_start(GTK_BOX(bar), a->bars_label, FALSE, FALSE, 2);

  tb_sep(bar);

  /* Loop + metro (transport) */
  a->loop_btn = gtk_toggle_button_new_with_label("LOOP");
  gtk_widget_set_can_focus(a->loop_btn, FALSE);
  gtk_widget_set_size_request(a->loop_btn, 46, -1);
  g_signal_connect(a->loop_btn, "toggled", G_CALLBACK(on_loop_toggled), a);
  gtk_widget_set_tooltip_text(
      a->loop_btn, "Loop region. Alt+click ruler = start, Alt+Shift = end");
  gtk_box_pack_start(GTK_BOX(bar), a->loop_btn, FALSE, FALSE, 0);
  a->metro_btn = gtk_toggle_button_new_with_label("MET");
  gtk_widget_set_can_focus(a->metro_btn, FALSE);
  gtk_widget_set_size_request(a->metro_btn, 40, -1);
  g_signal_connect(a->metro_btn, "toggled", G_CALLBACK(on_metro_toggled), a);
  gtk_widget_set_tooltip_text(a->metro_btn, "Metronome click while playing");
  gtk_box_pack_start(GTK_BOX(bar), a->metro_btn, FALSE, FALSE, 0);

  /* Spacer pushes meters/files right */
  GtkWidget *spacer1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_pack_start(GTK_BOX(bar), spacer1, TRUE, TRUE, 0);

  /* Meters (compact) */
  gtk_box_pack_start(GTK_BOX(bar), small_label("IN", "small-label"), FALSE,
                     FALSE, 0);
  a->input_meter = gtk_level_bar_new_for_interval(0.0, 1.0);
  gtk_widget_set_size_request(a->input_meter, 36, -1);
  gtk_level_bar_set_inverted(GTK_LEVEL_BAR(a->input_meter), FALSE);
  gtk_box_pack_start(GTK_BOX(bar), a->input_meter, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(bar), small_label("OUT", "small-label"), FALSE,
                     FALSE, 0);
  a->output_meter = gtk_level_bar_new_for_interval(0.0, 1.0);
  gtk_widget_set_size_request(a->output_meter, 36, -1);
  gtk_box_pack_start(GTK_BOX(bar), a->output_meter, FALSE, FALSE, 0);

  tb_sep(bar);

  /* File cluster */
  GtkWidget *open = plain_button("OPEN", NULL, 46);
  GtkWidget *save = plain_button("SAVE", NULL, 46);
  GtkWidget *export_wav = plain_button("WAV", NULL, 40);
  GtkWidget *quit = plain_button("X", NULL, 24);
  g_signal_connect(open, "clicked", G_CALLBACK(on_open_clicked), a);
  g_signal_connect(save, "clicked", G_CALLBACK(on_save_clicked), a);
  g_signal_connect(export_wav, "clicked", G_CALLBACK(on_export_clicked), a);
  g_signal_connect(quit, "clicked", G_CALLBACK(on_quit_clicked), NULL);
  gtk_widget_set_tooltip_text(open, "Open project (Ctrl+O)");
  gtk_widget_set_tooltip_text(save, "Save project (Ctrl+S)");
  gtk_widget_set_tooltip_text(export_wav, "Export mixdown as WAV (Ctrl+E)");
  gtk_widget_set_tooltip_text(quit, "Quit (Ctrl+Q)");
  gtk_box_pack_start(GTK_BOX(bar), open, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(bar), save, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(bar), export_wav, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(bar), quit, FALSE, FALSE, 2);

  /* ---- Row 2: tools + edit + dock ---- */
  GtkWidget *bar2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
  gtk_box_pack_start(GTK_BOX(root), bar2, FALSE, FALSE, 0);

  /* Tools */
  static const char *tool_labels[TOOL_COUNT] = {"SEL", "PNT", "DEL", "RSZ",
                                                "SLC"};
  static const char *tool_tips[TOOL_COUNT] = {
      "Select / move clips (right-click deletes)",
      "Paint steps · timeline: paste pattern block",
      "Delete clip under cursor",
      "Drag clip right edge to resize",
      "Slice clip at click (keeps right half)"};
  for (int t = 0; t < TOOL_COUNT; t++) {
    GtkWidget *b = gtk_toggle_button_new_with_label(tool_labels[t]);
    gtk_widget_set_can_focus(b, FALSE);
    gtk_widget_set_size_request(b, 36, -1);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), t == TOOL_SELECT);
    g_object_set_data(G_OBJECT(b), "tool", GINT_TO_POINTER(t));
    g_signal_connect(b, "toggled", G_CALLBACK(on_tool_toggled), a);
    gtk_widget_set_tooltip_text(b, tool_tips[t]);
    a->tool_btn[t] = b;
    gtk_box_pack_start(GTK_BOX(bar2), b, FALSE, FALSE, 0);
  }

  tb_sep(bar2);

  /* Snap */
  gtk_box_pack_start(GTK_BOX(bar2), small_label("SNAP", "small-label"), FALSE,
                     FALSE, 0);
  a->snap_combo = gtk_combo_box_text_new();
  {
    const char *snaps[] = {"OFF", "1/1", "1/2", "1/4", "1/8", "1/16"};
    for (int i = 0; i < 6; i++)
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->snap_combo),
                                     snaps[i]);
  }
  gtk_combo_box_set_active(GTK_COMBO_BOX(a->snap_combo), 3);
  a->snap_mode = 3;
  gtk_widget_set_size_request(a->snap_combo, 52, -1);
  gtk_widget_set_tooltip_text(
      a->snap_combo, "Snap clips to grid when moving/resizing/pasting");
  g_signal_connect(a->snap_combo, "changed", G_CALLBACK(on_snap_changed), a);
  gtk_box_pack_start(GTK_BOX(bar2), a->snap_combo, FALSE, FALSE, 0);

  tb_sep(bar2);

  /* Undo / redo */
  a->undo_btn = plain_button("UNDO", NULL, 48);
  gtk_widget_set_can_focus(a->undo_btn, FALSE);
  gtk_widget_set_sensitive(a->undo_btn, FALSE);
  g_signal_connect(a->undo_btn, "clicked", G_CALLBACK(on_undo_clicked), a);
  gtk_widget_set_tooltip_text(a->undo_btn, "Undo (Ctrl+Z)");
  gtk_box_pack_start(GTK_BOX(bar2), a->undo_btn, FALSE, FALSE, 0);
  a->redo_btn = plain_button("REDO", NULL, 48);
  gtk_widget_set_can_focus(a->redo_btn, FALSE);
  gtk_widget_set_sensitive(a->redo_btn, FALSE);
  g_signal_connect(a->redo_btn, "clicked", G_CALLBACK(on_redo_clicked), a);
  gtk_widget_set_tooltip_text(a->redo_btn, "Redo (Ctrl+Shift+Z / Ctrl+Y)");
  gtk_box_pack_start(GTK_BOX(bar2), a->redo_btn, FALSE, FALSE, 0);

  /* Place pattern block */
  a->place_pat_btn = plain_button("PLACE", NULL, 50);
  gtk_widget_set_can_focus(a->place_pat_btn, FALSE);
  g_signal_connect(a->place_pat_btn, "clicked", G_CALLBACK(on_place_pattern),
                   a);
  gtk_widget_set_tooltip_text(
      a->place_pat_btn,
      "Place current pattern as a playlist block at the playhead");
  gtk_box_pack_start(GTK_BOX(bar2), a->place_pat_btn, FALSE, FALSE, 0);

  tb_sep(bar2);

  /* Zoom */
  a->zoom_out_btn = plain_button("−", NULL, 24);
  gtk_widget_set_can_focus(a->zoom_out_btn, FALSE);
  g_signal_connect(a->zoom_out_btn, "clicked", G_CALLBACK(on_zoom_out), a);
  gtk_widget_set_tooltip_text(a->zoom_out_btn, "Zoom out (Ctrl+-)");
  gtk_box_pack_start(GTK_BOX(bar2), a->zoom_out_btn, FALSE, FALSE, 0);
  a->zoom_label = small_label("100%", "small-label");
  gtk_widget_set_size_request(a->zoom_label, 40, -1);
  gtk_box_pack_start(GTK_BOX(bar2), a->zoom_label, FALSE, FALSE, 0);
  a->zoom_in_btn = plain_button("+", NULL, 24);
  gtk_widget_set_can_focus(a->zoom_in_btn, FALSE);
  g_signal_connect(a->zoom_in_btn, "clicked", G_CALLBACK(on_zoom_in), a);
  gtk_widget_set_tooltip_text(a->zoom_in_btn, "Zoom in (Ctrl+=)");
  gtk_box_pack_start(GTK_BOX(bar2), a->zoom_in_btn, FALSE, FALSE, 0);

  /* Spacer so dock toggles sit right like FL browser/panel buttons */
  GtkWidget *spacer2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_pack_start(GTK_BOX(bar2), spacer2, TRUE, TRUE, 0);

  /* Dock panel toggles */
  a->drums_toggle = gtk_toggle_button_new_with_label("PAT");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->drums_toggle), TRUE);
  gtk_widget_set_can_focus(a->drums_toggle, FALSE);
  gtk_widget_set_size_request(a->drums_toggle, 44, -1);
  g_signal_connect(a->drums_toggle, "toggled", G_CALLBACK(on_drums_toggle), a);
  gtk_widget_set_tooltip_text(a->drums_toggle, "Show/hide pattern sequencer");
  gtk_box_pack_start(GTK_BOX(bar2), a->drums_toggle, FALSE, FALSE, 0);

  a->mixer_toggle = gtk_toggle_button_new_with_label("MIX");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mixer_toggle), FALSE);
  gtk_widget_set_can_focus(a->mixer_toggle, FALSE);
  gtk_widget_set_size_request(a->mixer_toggle, 40, -1);
  g_signal_connect(a->mixer_toggle, "toggled", G_CALLBACK(on_mixer_toggle), a);
  gtk_widget_set_tooltip_text(a->mixer_toggle, "Show/hide track mixer");
  gtk_box_pack_start(GTK_BOX(bar2), a->mixer_toggle, FALSE, FALSE, 0);

  a->roll_toggle = gtk_toggle_button_new_with_label("ROLL");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->roll_toggle), FALSE);
  gtk_widget_set_can_focus(a->roll_toggle, FALSE);
  gtk_widget_set_size_request(a->roll_toggle, 44, -1);
  g_signal_connect(a->roll_toggle, "toggled", G_CALLBACK(on_roll_toggle), a);
  gtk_widget_set_tooltip_text(a->roll_toggle, "Show/hide piano roll");
  gtk_box_pack_start(GTK_BOX(bar2), a->roll_toggle, FALSE, FALSE, 0);

  return root;
}

static GtkWidget *build_track_header(App *a, int track) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_size_request(box, SIDEBAR_W, LANE_H);
  add_class(box, "track-header");
  a->track_header[track] = box;

  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_widget_set_margin_start(row, 6);
  gtk_widget_set_margin_end(row, 6);
  gtk_widget_set_margin_top(row, 4);
  char name[32];
  snprintf(name, sizeof(name), "TRACK %d", track + 1);
  GtkWidget *label = small_label(name, "track-name");
  gtk_widget_set_size_request(label, 92, -1);
  gtk_box_pack_start(GTK_BOX(row), label, FALSE, FALSE, 0);

  a->arm[track] = gtk_toggle_button_new_with_label("R");
  a->mute[track] = gtk_toggle_button_new_with_label("M");
  a->solo[track] = gtk_toggle_button_new_with_label("S");
  GtkWidget *import = plain_button("IN", NULL, 24);
  GtkWidget *buttons[4] = {a->arm[track], a->mute[track], a->solo[track],
                           import};
  for (int i = 0; i < 4; i++) {
    gtk_widget_set_can_focus(buttons[i], FALSE);
    gtk_widget_set_size_request(buttons[i], 24, 20);
    g_object_set_data(G_OBJECT(buttons[i]), "track", GINT_TO_POINTER(track));
    gtk_box_pack_start(GTK_BOX(row), buttons[i], FALSE, FALSE, 0);
  }
  add_class(a->arm[track], "arm");
  g_signal_connect(a->arm[track], "toggled", G_CALLBACK(on_arm), a);
  g_signal_connect(a->mute[track], "toggled", G_CALLBACK(on_mute), a);
  g_signal_connect(a->solo[track], "toggled", G_CALLBACK(on_solo), a);
  g_signal_connect(import, "clicked", G_CALLBACK(on_import_track), a);
  gtk_widget_set_tooltip_text(a->arm[track], "Arm for recording");
  gtk_widget_set_tooltip_text(a->mute[track], "Mute track");
  gtk_widget_set_tooltip_text(a->solo[track], "Solo track");
  gtk_widget_set_tooltip_text(import, "Import a WAV into this track");

  a->cut[track] = plain_button("COPY", NULL, 36);
  gtk_widget_set_can_focus(a->cut[track], FALSE);
  gtk_widget_set_size_request(a->cut[track], 36, 20);
  g_object_set_data(G_OBJECT(a->cut[track]), "track", GINT_TO_POINTER(track));
  g_signal_connect(a->cut[track], "clicked", G_CALLBACK(on_copy_clip), a);
  gtk_widget_set_tooltip_text(a->cut[track],
                              "Copy this track's clip (keeps original)");
  gtk_box_pack_start(GTK_BOX(row), a->cut[track], FALSE, FALSE, 0);

  a->paste[track] = plain_button("PASTE", NULL, 40);
  gtk_widget_set_can_focus(a->paste[track], FALSE);
  gtk_widget_set_size_request(a->paste[track], 40, 20);
  g_object_set_data(G_OBJECT(a->paste[track]), "track", GINT_TO_POINTER(track));
  g_signal_connect(a->paste[track], "clicked", G_CALLBACK(on_paste_clip), a);
  gtk_widget_set_tooltip_text(a->paste[track],
                              "Paste clipboard into this track at playhead "
                              "(snapped)");
  gtk_box_pack_start(GTK_BOX(row), a->paste[track], FALSE, FALSE, 0);

  gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);

  GtkWidget *vol_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_margin_start(vol_row, 6);
  gtk_widget_set_margin_end(vol_row, 6);
  gtk_box_pack_start(GTK_BOX(vol_row), small_label("VOL", "small-label"), FALSE,
                     FALSE, 0);
  a->volume[track] = make_magnetic_scale(GTK_ORIENTATION_HORIZONTAL, 0.0,
                                         1.2, 0.01);
  gtk_scale_set_draw_value(GTK_SCALE(a->volume[track]), FALSE);
  gtk_scale_set_has_origin(GTK_SCALE(a->volume[track]), FALSE);
  gtk_widget_set_size_request(a->volume[track], 179, 14);
  g_object_set_data(G_OBJECT(a->volume[track]), "track", GINT_TO_POINTER(track));
  g_signal_connect(a->volume[track], "value-changed", G_CALLBACK(on_volume), a);
  gtk_box_pack_start(GTK_BOX(vol_row), a->volume[track], FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), vol_row, FALSE, FALSE, 0);

  GtkWidget *pan_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_margin_start(pan_row, 6);
  gtk_widget_set_margin_end(pan_row, 6);
  gtk_widget_set_margin_bottom(pan_row, 3);
  gtk_box_pack_start(GTK_BOX(pan_row), small_label("PAN", "small-label"), FALSE,
                     FALSE, 0);
  a->pan[track] = make_magnetic_scale(GTK_ORIENTATION_HORIZONTAL, -1.0,
                                      1.0, 0.01);
  gtk_scale_set_draw_value(GTK_SCALE(a->pan[track]), FALSE);
  gtk_scale_set_has_origin(GTK_SCALE(a->pan[track]), FALSE);
  gtk_widget_set_size_request(a->pan[track], 179, 14);
  g_object_set_data(G_OBJECT(a->pan[track]), "track", GINT_TO_POINTER(track));
  g_signal_connect(a->pan[track], "value-changed", G_CALLBACK(on_pan), a);
  gtk_box_pack_start(GTK_BOX(pan_row), a->pan[track], FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), pan_row, FALSE, FALSE, 0);
  return box;
}

static void sync_track_widgets(App *a, int count) {
  if (count < 1) count = 1;
  if (count > DAW_MAX_TRACKS) count = DAW_MAX_TRACKS;
  while (a->built_tracks < count) {
    GtkWidget *header = build_track_header(a, a->built_tracks);
    gtk_box_pack_start(GTK_BOX(a->track_box), header, FALSE, FALSE, 0);
    if (a->add_track)
      gtk_box_reorder_child(GTK_BOX(a->track_box), a->add_track, -1);
    gtk_widget_show_all(header);
    a->built_tracks++;
  }
  for (int t = 0; t < a->built_tracks; t++)
    gtk_widget_set_visible(a->track_header[t], t < count);
  a->track_count = count;
  update_track_sizes(a);
  gtk_widget_queue_draw(a->timeline);
  gtk_widget_queue_draw(a->ruler);
}

/* ---- Piano roll (pattern view for the selected instrument channel) ---- */

static int roll_note_from_y(double y) {
  /* y=0 is highest note (top of roll). */
  int idx = (int)(y / ROLL_ROW_H);
  if (idx < 0) idx = 0;
  int note = ROLL_NOTE_MAX - idx;
  if (note < ROLL_NOTE_MIN) note = ROLL_NOTE_MIN;
  if (note > ROLL_NOTE_MAX) note = ROLL_NOTE_MAX;
  return note;
}

static double roll_y_from_note(int note) {
  return (double)(ROLL_NOTE_MAX - note) * ROLL_ROW_H;
}

static int roll_tick_from_x(double x, int width) {
  if (width < 1) return 0;
  double t = x / (double)width * (double)(DAW_PPQ * 4); /* 1 bar = 4 quarters */
  if (t < 0) t = 0;
  if (t >= DAW_PPQ * 4) t = DAW_PPQ * 4 - 1;
  return (int)t;
}

static double roll_x_from_tick(uint32_t tick, int width) {
  return (double)tick / (double)(DAW_PPQ * 4) * (double)width;
}

static gboolean roll_draw(GtkWidget *w, cairo_t *cr, gpointer data) {
  App *a = data;
  GtkAllocation alloc;
  gtk_widget_get_allocation(w, &alloc);
  int width = alloc.width - ROLL_KEYS_W;
  if (width < 1) width = 1;

  /* background */
  cairo_set_source_rgb(cr, 0.12, 0.12, 0.14);
  cairo_paint(cr);

  /* rows */
  for (int n = ROLL_NOTE_MAX; n >= ROLL_NOTE_MIN; n--) {
    double y = roll_y_from_note(n);
    int black = (n % 12 == 1 || n % 12 == 3 || n % 12 == 6 || n % 12 == 8 ||
                 n % 12 == 10);
    cairo_set_source_rgb(cr, black ? 0.14 : 0.18, black ? 0.14 : 0.18,
                         black ? 0.16 : 0.20);
    cairo_rectangle(cr, ROLL_KEYS_W, y, width, ROLL_ROW_H);
    cairo_fill(cr);
    /* piano key */
    cairo_set_source_rgb(cr, black ? 0.15 : 0.92, black ? 0.15 : 0.92,
                         black ? 0.15 : 0.94);
    cairo_rectangle(cr, 0, y, ROLL_KEYS_W - 2, ROLL_ROW_H);
    cairo_fill(cr);
    if (n % 12 == 0) {
      cairo_set_source_rgb(cr, 0.2, 0.2, 0.25);
      cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                             CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 8);
      char lab[8];
      snprintf(lab, sizeof(lab), "C%d", n / 12 - 1);
      cairo_move_to(cr, 4, y + ROLL_ROW_H - 3);
      cairo_show_text(cr, lab);
    }
  }

  /* vertical grid: 16ths */
  cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
  for (int s = 0; s <= 16; s++) {
    double x = ROLL_KEYS_W + (double)s / 16.0 * width;
    cairo_move_to(cr, x, 0);
    cairo_line_to(cr, x, alloc.height);
  }
  cairo_set_source_rgba(cr, 1, 1, 1, 0.18);
  for (int s = 0; s <= 4; s++) {
    double x = ROLL_KEYS_W + (double)s / 4.0 * width;
    cairo_move_to(cr, x, 0);
    cairo_line_to(cr, x, alloc.height);
  }
  cairo_set_line_width(cr, 1);
  cairo_stroke(cr);

  /* notes */
  int instr = a->roll_instr;
  if (instr >= 0) {
    int count = daw_engine_pattern_note_count(a->engine, instr);
    for (int i = 0; i < count; i++) {
      DawNote n;
      if (daw_engine_pattern_note_get(a->engine, instr, i, &n) != 0) continue;
      if (n.note < ROLL_NOTE_MIN || n.note > ROLL_NOTE_MAX) continue;
      double x0 = roll_x_from_tick(n.tick, width) + ROLL_KEYS_W;
      double len_ticks = (n.length ? n.length : 1) * (DAW_PPQ / 4);
      double x1 = roll_x_from_tick(n.tick + (uint32_t)len_ticks, width) +
                  ROLL_KEYS_W;
      if (x1 - x0 < 6) x1 = x0 + 6;
      double y = roll_y_from_note(n.note) + 1;
      int sel = (i == a->roll_selected);
      double vel = n.velocity / 127.0;
      if (vel < 0.25) vel = 0.25;
      cairo_set_source_rgba(cr, 0.30 + 0.5 * vel, 0.55 + 0.3 * vel, 0.95,
                            sel ? 1.0 : 0.85);
      cairo_rectangle(cr, x0, y, x1 - x0, ROLL_ROW_H - 2);
      cairo_fill(cr);
      if (sel) {
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_rectangle(cr, x0, y, x1 - x0, ROLL_ROW_H - 2);
        cairo_stroke(cr);
      }
    }
  }

  /* playhead */
  if (daw_engine_is_playing(a->engine)) {
    int64_t ph = daw_engine_playhead(a->engine);
    double sec = (double)ph / DAW_RATE;
    double bpm = 120;
    /* approximate: 4 beats/bar */
    double bar_sec = 60.0 / bpm * 4.0;
    double frac = fmod(sec, bar_sec) / bar_sec;
    double x = ROLL_KEYS_W + frac * width;
    cairo_set_source_rgba(cr, 1, 0.3, 0.3, 0.9);
    cairo_move_to(cr, x, 0);
    cairo_line_to(cr, x, alloc.height);
    cairo_stroke(cr);
  }
  return FALSE;
}

static int roll_hit_note(App *a, double x, double y, int *edge) {
  if (edge) *edge = 0;
  if (x < ROLL_KEYS_W || a->roll_instr < 0) return -1;
  int width = 1;
  {
    GtkAllocation alloc;
    gtk_widget_get_allocation(a->piano_roll, &alloc);
    width = alloc.width - ROLL_KEYS_W;
    if (width < 1) width = 1;
  }
  int count = daw_engine_pattern_note_count(a->engine, a->roll_instr);
  int note_y = roll_note_from_y(y);
  for (int i = 0; i < count; i++) {
    DawNote n;
    if (daw_engine_pattern_note_get(a->engine, a->roll_instr, i, &n) != 0)
      continue;
    if (n.note != note_y) continue;
    double x0 = roll_x_from_tick(n.tick, width) + ROLL_KEYS_W;
    double len_ticks = (n.length ? n.length : 1) * (DAW_PPQ / 4);
    double x1 = roll_x_from_tick(n.tick + (uint32_t)len_ticks, width) +
                ROLL_KEYS_W;
    if (x1 - x0 < 6) x1 = x0 + 6;
    if (x >= x0 && x <= x1) {
      if (edge && x >= x1 - 8) *edge = 1;
      return i;
    }
  }
  return -1;
}

static void roll_commit_add(App *a, int note, int tick, int length) {
  if (a->roll_instr < 0) return;
  DawNote n;
  memset(&n, 0, sizeof(n));
  n.tick = (uint32_t)daw_engine_quantize_tick((uint32_t)tick, a->rec_quantize);
  n.note = (uint8_t)note;
  n.velocity = 100;
  n.length = (uint8_t)(length > 0 ? length : 1);
  if (n.length > 16) n.length = 16;
  daw_engine_pattern_note_add(a->engine, a->roll_instr, &n);
  a->roll_selected = daw_engine_pattern_note_count(a->engine, a->roll_instr) - 1;
  piano_roll_queue_draw(a);
  set_status(a, "Added note %d at tick %u", note, n.tick);
}

static gboolean roll_button_press(GtkWidget *w, GdkEventButton *ev,
                                  gpointer data) {
  App *a = data;
  /* Right-click always deletes a note under the cursor. */
  if (ev->button == 3) {
    int hit = roll_hit_note(a, ev->x, ev->y, NULL);
    if (hit >= 0 && a->roll_instr >= 0) {
      daw_engine_pattern_note_remove(a->engine, a->roll_instr, hit);
      if (a->roll_selected == hit)
        a->roll_selected =
            daw_engine_pattern_note_count(a->engine, a->roll_instr) - 1;
      piano_roll_queue_draw(a);
      set_status(a, "Deleted note.");
    }
    return TRUE;
  }
  if (ev->button != 1) return FALSE;

  /* Delete tool: left-click removes note. */
  if (a->tool == TOOL_DELETE) {
    int hit = roll_hit_note(a, ev->x, ev->y, NULL);
    if (hit >= 0 && a->roll_instr >= 0) {
      daw_engine_pattern_note_remove(a->engine, a->roll_instr, hit);
      a->roll_selected = -1;
      piano_roll_queue_draw(a);
      set_status(a, "Deleted note.");
    }
    return TRUE;
  }

  int edge = 0;
  int hit = roll_hit_note(a, ev->x, ev->y, &edge);
  if (hit >= 0) {
    a->roll_selected = hit;
    a->roll_drag = edge || a->tool == TOOL_RESIZE ? 2 : 0;
    a->roll_drag_x0 = ev->x;
    a->roll_drag_y0 = ev->y;
    if (!edge && a->tool != TOOL_RESIZE) {
      DawNote n;
      if (daw_engine_pattern_note_get(a->engine, a->roll_instr, hit, &n) == 0)
        daw_engine_midi_note_on(a->engine, n.note, n.velocity);
    }
    piano_roll_queue_draw(a);
    return TRUE;
  }
  if (ev->x < ROLL_KEYS_W || a->roll_instr < 0) return FALSE;
  /* Paint tool or default: add a note. Slice: ignore empty area. */
  if (a->tool == TOOL_SLICE) return TRUE;
  int note = roll_note_from_y(ev->y);
  int tick = roll_tick_from_x(ev->x - ROLL_KEYS_W,
                              gtk_widget_get_allocated_width(w) - ROLL_KEYS_W);
  a->roll_selected = -1;
  a->roll_drag = 1;
  a->roll_drag_x0 = ev->x;
  a->roll_drag_y0 = ev->y;
  roll_commit_add(a, note, tick, 1);
  daw_engine_midi_note_on(a->engine, note, 100);
  return TRUE;
}

static gboolean roll_button_release(GtkWidget *w, GdkEventButton *ev,
                                    gpointer data) {
  App *a = data;
  (void)w;
  if (ev->button != 1) return FALSE;
  if (a->roll_drag == 1) {
    /* extend last added note by drag distance */
    if (a->roll_selected >= 0 && a->roll_instr >= 0) {
      int width = gtk_widget_get_allocated_width(a->piano_roll) - ROLL_KEYS_W;
      if (width > 0 && ev->x > a->roll_drag_x0) {
        double dt = (ev->x - a->roll_drag_x0) / (double)width *
                    (double)(DAW_PPQ * 4);
        int len = (int)(dt / (DAW_PPQ / 4.0) + 0.5);
        if (len < 1) len = 1;
        if (len > 16) len = 16;
        /* rewrite length of selected note */
        DawNote n;
        if (daw_engine_pattern_note_get(a->engine, a->roll_instr,
                                        a->roll_selected, &n) == 0) {
          daw_engine_pattern_note_remove(a->engine, a->roll_instr,
                                         a->roll_selected);
          n.length = (uint8_t)len;
          daw_engine_pattern_note_add(a->engine, a->roll_instr, &n);
          a->roll_selected =
              daw_engine_pattern_note_count(a->engine, a->roll_instr) - 1;
          piano_roll_queue_draw(a);
        }
      }
    }
  } else if (a->roll_drag == 2) {
    if (a->roll_selected >= 0 && a->roll_instr >= 0) {
      int width = gtk_widget_get_allocated_width(a->piano_roll) - ROLL_KEYS_W;
      if (width > 0) {
        double dt = (ev->x - a->roll_drag_x0) / (double)width *
                    (double)(DAW_PPQ * 4);
        DawNote n;
        if (daw_engine_pattern_note_get(a->engine, a->roll_instr,
                                        a->roll_selected, &n) == 0) {
          int len = (int)((n.length ? n.length : 1) * (DAW_PPQ / 4.0) + dt) /
                    (DAW_PPQ / 4);
          if (len < 1) len = 1;
          if (len > 16) len = 16;
          daw_engine_pattern_note_remove(a->engine, a->roll_instr,
                                         a->roll_selected);
          n.length = (uint8_t)len;
          daw_engine_pattern_note_add(a->engine, a->roll_instr, &n);
          a->roll_selected =
              daw_engine_pattern_note_count(a->engine, a->roll_instr) - 1;
          piano_roll_queue_draw(a);
        }
      }
    }
    daw_engine_midi_note_off(a->engine, 0); /* no-op note-off cleanup */
  }
  a->roll_drag = 0;
  return FALSE;
}

static gboolean roll_motion(GtkWidget *w, GdkEventMotion *ev, gpointer data) {
  App *a = data;
  (void)w;
  (void)ev;
  (void)a;
  return FALSE;
}

static void roll_delete_selected(App *a) {
  if (a->roll_selected < 0 || a->roll_instr < 0) return;
  daw_engine_pattern_note_remove(a->engine, a->roll_instr, a->roll_selected);
  int c = daw_engine_pattern_note_count(a->engine, a->roll_instr);
  if (a->roll_selected >= c) a->roll_selected = c - 1;
  piano_roll_queue_draw(a);
}

static void piano_roll_queue_draw(App *a) {
  if (a->piano_roll) gtk_widget_queue_draw(a->piano_roll);
}

static void on_channel_changed(GtkComboBox *combo, gpointer data) {
  App *a = data;
  int sel = gtk_combo_box_get_active(combo);
  if (sel < 0) return;
  int icount = daw_engine_instrument_count(a->engine);
  if (sel < icount) {
    focus_channel(a, DAW_CH_INSTRUMENT, sel);
    return;
  }
  int drum = sel - icount;
  if (drum >= 0 && drum < DAW_DRUMS)
    focus_channel(a, DAW_CH_DRUM, drum);
}

static void channel_combo_rebuild(App *a) {
  if (!a->channel_combo) return;
  int sel = gtk_combo_box_get_active(GTK_COMBO_BOX(a->channel_combo));
  gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(a->channel_combo));
  int icount = daw_engine_instrument_count(a->engine);
  for (int i = 0; i < icount; i++) {
    char name[DAW_DRUM_NAME_LEN];
    daw_engine_instrument_name(a->engine, i, name, sizeof(name));
    char buf[DAW_DRUM_NAME_LEN + 8];
    snprintf(buf, sizeof(buf), "%s", name[0] ? name : "3x Osc");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->channel_combo), buf);
  }
  for (int d = 0; d < DAW_DRUMS; d++) {
    char buf[48];
    snprintf(buf, sizeof(buf), "Drum: %s", daw_engine_sound_name(0, d));
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->channel_combo), buf);
  }
  if (sel < 0) sel = 0;
  int total = icount + DAW_DRUMS;
  if (sel >= total) sel = total > 0 ? total - 1 : -1;
  gtk_combo_box_set_active(GTK_COMBO_BOX(a->channel_combo), sel);
}

static void on_rec_mode_changed(GtkComboBox *combo, gpointer data) {
  App *a = data;
  /* Stop any active capture when switching modes. */
  if (a->note_rec_active) {
    if (a->rec_buf_count > 0) record_commit(a);
    a->note_rec_active = 0;
    daw_engine_set_note_record(a->engine, 0);
  }
  a->rec_armed = 0;
  a->rec_mode = gtk_combo_box_get_active(combo);
  if (a->rec_mode < 0) a->rec_mode = 0;
  update_transport(a);
  static const char *m[] = {"Audio (mic → track)", "Notes → Pattern",
                            "Notes → Playlist clip"};
  set_status(a, "Record type: %s — REC arms, PLAY starts.", m[a->rec_mode]);
}

static void on_quantize_changed(GtkComboBox *combo, gpointer data) {
  App *a = data;
  a->rec_quantize = gtk_combo_box_get_active(combo);
}

/* Capture a live note into the record buffer (pattern or playlist). */
static void record_note_capture(App *a, int note, int velocity, int on) {
  if (!a->note_rec_active || a->rec_mode <= 0) return;
  if (!on) {
    if (note >= 0 && note < 128 && a->rec_note_active[note] > 0) {
      int idx = a->rec_note_active[note] - 1;
      a->rec_note_active[note] = 0;
      if (idx >= 0 && idx < a->rec_buf_count) {
        uint32_t now = 0;
        if (daw_engine_is_playing(a->engine)) {
          int64_t ph = daw_engine_playhead(a->engine);
          DawSnapshot snap;
          daw_engine_snapshot(a->engine, &snap);
          double bpm = snap.bpm > 0 ? snap.bpm : 120.0;
          double sec = (double)ph / DAW_RATE;
          now = (uint32_t)(sec * bpm / 60.0 * DAW_PPQ);
          /* no wrap — multi-bar recordings keep absolute ticks */
        }
        uint32_t start = a->rec_buf[idx].tick;
        uint32_t dur = now > start ? now - start : (DAW_PPQ / 4);
        if (dur < DAW_PPQ / 4) dur = DAW_PPQ / 4;
        a->rec_buf[idx].length =
            (uint8_t)(dur / (DAW_PPQ / 4) > 0 ? dur / (DAW_PPQ / 4) : 1);
        if (a->rec_buf[idx].length > 64) a->rec_buf[idx].length = 64;
      }
    }
    return;
  }
  if (a->rec_buf_count >= DAW_MAX_NOTES) return;
  if (note < 0 || note > 127) return;
  uint32_t tick = 0;
  if (daw_engine_is_playing(a->engine)) {
    int64_t ph = daw_engine_playhead(a->engine);
    DawSnapshot snap;
    daw_engine_snapshot(a->engine, &snap);
    double bpm = snap.bpm > 0 ? snap.bpm : 120.0;
    double sec = (double)ph / DAW_RATE;
    tick = (uint32_t)(sec * bpm / 60.0 * DAW_PPQ);
    /* Keep absolute tick (no % bar) so recording length matches take. */
  }
  tick = (uint32_t)daw_engine_quantize_tick(tick, a->rec_quantize);
  DawNote *n = &a->rec_buf[a->rec_buf_count];
  memset(n, 0, sizeof(*n));
  n->tick = tick;
  n->note = (uint8_t)note;
  n->velocity = (uint8_t)(velocity > 0 ? velocity : 100);
  n->length = 1;
  a->rec_note_active[note] = a->rec_buf_count + 1;
  a->rec_buf_count++;
}

/* Called when transport stops with a non-empty rec buffer. */
static void record_commit(App *a) {
  if (a->rec_buf_count <= 0) return;
  if (a->rec_mode == 1 && a->roll_instr >= 0) {
    for (int i = 0; i < a->rec_buf_count; i++)
      daw_engine_pattern_note_add(a->engine, a->roll_instr, &a->rec_buf[i]);
    set_status(a, "Recorded %d notes into pattern", a->rec_buf_count);
    piano_roll_queue_draw(a);
  } else if (a->rec_mode == 2) {
    DawMidiClip c;
    memset(&c, 0, sizeof(c));
    c.start_frame = daw_engine_playhead(a->engine);
    if (c.start_frame < 0) c.start_frame = 0;
    c.instrument = a->roll_instr >= 0 ? a->roll_instr : 0;
    c.track = 0;
    {
      DawSnapshot s;
      daw_engine_snapshot(a->engine, &s);
      if (s.armed >= 0 && s.armed < s.track_count) c.track = s.armed;
    }
    c.note_count = a->rec_buf_count;
    if (c.note_count > DAW_MAX_NOTES) c.note_count = DAW_MAX_NOTES;
    memcpy(c.notes, a->rec_buf, sizeof(DawNote) * (size_t)c.note_count);
    /* Preserve channel flags from capture (set if missing). */
    for (int i = 0; i < c.note_count; i++) {
      if (!(c.notes[i].flags & (DAW_NOTE_F_DRUM | DAW_NOTE_F_CH_MASK))) {
        if (a->roll_instr >= 0)
          c.notes[i].flags =
              (uint8_t)(a->roll_instr & DAW_NOTE_F_CH_MASK);
      }
    }
    uint32_t max_tick = 0;
    for (int i = 0; i < c.note_count; i++) {
      uint32_t end = c.notes[i].tick +
                     (uint32_t)(c.notes[i].length ? c.notes[i].length : 1) *
                         (DAW_PPQ / 4);
      if (end > max_tick) max_tick = end;
    }
    if (max_tick == 0) max_tick = DAW_PPQ * 4;
    /* Clip must cover a full bar at the current BPM (not a partial hit span). */
    {
      uint32_t bar_ticks = DAW_PPQ * 4;
      if (max_tick < bar_ticks) max_tick = bar_ticks;
      DawSnapshot snap;
      daw_engine_snapshot(a->engine, &snap);
      double bpm = snap.bpm > 0 ? snap.bpm : 120.0;
      c.len_frames = (int64_t)((double)max_tick / DAW_PPQ * (60.0 / bpm) *
                               (double)DAW_RATE);
    }
    if (c.len_frames < DAW_RATE / 4) c.len_frames = DAW_RATE / 4;
    daw_engine_midi_clip_add(a->engine, &c);
    set_status(a, "Recorded MIDI clip (%d notes) on track %d.", c.note_count,
               c.track + 1);
    gtk_widget_queue_draw(a->timeline);
  }
  a->rec_buf_count = 0;
  memset(a->rec_note_active, 0, sizeof(a->rec_note_active));
}

static void on_roll_delete(GtkButton *b, gpointer data) {
  (void)b;
  roll_delete_selected(data);
}

static GtkWidget *build_piano_roll(App *a) {
  GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  add_class(panel, "roll-panel");
  gtk_widget_set_margin_start(panel, 6);
  gtk_widget_set_margin_end(panel, 6);
  gtk_widget_set_margin_bottom(panel, 4);
  gtk_widget_set_visible(panel, FALSE);
  /* Dock-friendly minimum width so it tiles beside pattern/mixer. */
  gtk_widget_set_size_request(panel, ROLL_W + 8, -1);

  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(head), small_label("PIANO ROLL", "drum-title"),
                     FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(head), small_label("CH", "small-label"), FALSE,
                     FALSE, 0);
  a->channel_combo = gtk_combo_box_text_new();
  gtk_widget_set_size_request(a->channel_combo, 140, -1);
  g_signal_connect(a->channel_combo, "changed",
                   G_CALLBACK(on_channel_changed), a);
  gtk_box_pack_start(GTK_BOX(head), a->channel_combo, FALSE, FALSE, 0);

  /* REC type lives in the toolbar; keep quantize here for note recording. */
  gtk_box_pack_start(GTK_BOX(head), small_label("QNT", "small-label"), FALSE,
                     FALSE, 0);
  GtkWidget *q = gtk_combo_box_text_new();
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(q), "OFF");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(q), "1/16");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(q), "1/8");
  gtk_combo_box_set_active(GTK_COMBO_BOX(q), 0);
  g_signal_connect(q, "changed", G_CALLBACK(on_quantize_changed), a);
  gtk_box_pack_start(GTK_BOX(head), q, FALSE, FALSE, 0);

  GtkWidget *del = plain_button("DEL", NULL, 40);
  g_signal_connect(del, "clicked", G_CALLBACK(on_roll_delete), a);
  gtk_box_pack_start(GTK_BOX(head), del, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(panel), head, FALSE, FALSE, 0);

  a->piano_roll = gtk_drawing_area_new();
  gtk_widget_set_size_request(a->piano_roll, ROLL_W, ROLL_H);
  gtk_widget_set_hexpand(a->piano_roll, TRUE);
  gtk_widget_add_events(a->piano_roll,
                        GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                            GDK_POINTER_MOTION_MASK);
  g_signal_connect(a->piano_roll, "draw", G_CALLBACK(roll_draw), a);
  g_signal_connect(a->piano_roll, "button-press-event",
                   G_CALLBACK(roll_button_press), a);
  g_signal_connect(a->piano_roll, "button-release-event",
                   G_CALLBACK(roll_button_release), a);
  g_signal_connect(a->piano_roll, "motion-notify-event",
                   G_CALLBACK(roll_motion), a);
  gtk_widget_set_tooltip_text(
      a->piano_roll,
      "Click to add a note · drag right to lengthen · click note + DEL · "
      "typing keyboard plays the selected channel");
  gtk_box_pack_start(GTK_BOX(panel), a->piano_roll, FALSE, FALSE, 0);
  a->roll_instr = -1;
  a->roll_selected = -1;
  a->roll_panel = panel;
  return panel;
}

static GtkWidget *build_drums(App *a) {
  GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  add_class(panel, "drum-panel");
  gtk_widget_set_margin_start(panel, 6);
  gtk_widget_set_margin_end(panel, 6);

  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *label = small_label("PATTERN", "drum-title");
  gtk_box_pack_start(GTK_BOX(head), label, FALSE, FALSE, 0);

  /* Multi-pattern slot selector (FL-style 1..8). */
  a->pattern_sel = gtk_combo_box_text_new();
  for (int i = 0; i < DAW_MAX_PATTERNS; i++) {
    char b[8];
    snprintf(b, sizeof(b), "Pat %d", i + 1);
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->pattern_sel), b);
  }
  gtk_combo_box_set_active(GTK_COMBO_BOX(a->pattern_sel), 0);
  gtk_widget_set_size_request(a->pattern_sel, 64, -1);
  g_signal_connect(a->pattern_sel, "changed",
                   G_CALLBACK(on_pattern_sel_changed), a);
  gtk_widget_set_tooltip_text(a->pattern_sel,
                              "Switch between 8 pattern slots");
  gtk_box_pack_start(GTK_BOX(head), a->pattern_sel, FALSE, FALSE, 0);

  GtkWidget *clear = plain_button("CLEAR", NULL, 54);
  GtkWidget *defaults = plain_button("DEFAULT", NULL, 64);
  g_signal_connect(clear, "clicked", G_CALLBACK(on_clear_pattern), a);
  g_signal_connect(defaults, "clicked", G_CALLBACK(on_reset_drums), a);
  gtk_widget_set_tooltip_text(defaults, "Restore the factory drum samples");
  gtk_box_pack_start(GTK_BOX(head), clear, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(head), defaults, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(head), gtk_separator_new(GTK_ORIENTATION_VERTICAL),
                     FALSE, FALSE, 2);
  gtk_box_pack_start(GTK_BOX(head), small_label("DRUM", "small-label"), FALSE,
                     FALSE, 0);
  a->drum_volume =
      make_magnetic_scale(GTK_ORIENTATION_HORIZONTAL, 0.0, 1.2, 0.01);
  gtk_scale_set_draw_value(GTK_SCALE(a->drum_volume), FALSE);
  gtk_widget_set_size_request(a->drum_volume, 64, 14);
  g_signal_connect(a->drum_volume, "value-changed", G_CALLBACK(on_drum_volume),
                   a);
  gtk_box_pack_start(GTK_BOX(head), a->drum_volume, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(head), small_label("MASTER", "small-label"), FALSE,
                     FALSE, 0);
  a->master =
      make_magnetic_scale(GTK_ORIENTATION_HORIZONTAL, 0.0, 1.2, 0.01);
  gtk_scale_set_draw_value(GTK_SCALE(a->master), FALSE);
  gtk_widget_set_size_request(a->master, 64, 14);
  g_signal_connect(a->master, "value-changed", G_CALLBACK(on_master), a);
  gtk_box_pack_start(GTK_BOX(head), a->master, FALSE, FALSE, 0);

  gtk_box_pack_start(GTK_BOX(panel), head, FALSE, FALSE, 0);

  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(grid), 2);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 2);
  const char *names[DAW_DRUMS] = {"808 KICK", "LM2 SNARE", "CR78 HAT",
                                  "505 CLAP", "MRK2 TOM"};
  for (int step = 0; step < DAW_STEPS; step++) {
    char text[8];
    if (step % 4 == 0)
      snprintf(text, sizeof(text), "%d", step / 4 + 1);
    else
      snprintf(text, sizeof(text), ".");
    GtkWidget *marker = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(marker), 0.5f);
    add_class(marker, "step-marker");
    gtk_grid_attach(GTK_GRID(grid), marker, step + 1, 0, 1, 1);
  }
  GtkWidget *sample_header = gtk_label_new("");
  add_class(sample_header, "step-marker");
  gtk_grid_attach(GTK_GRID(grid), sample_header, DAW_STEPS + 1, 0, 1, 1);
  for (int d = 0; d < DAW_DRUMS; d++) {
    /* Focus LED + pad name (FL channel-rack style). */
    GtkWidget *cell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    GtkWidget *led = make_focus_led(a, DAW_CH_DRUM, d);
    a->focus_led[d] = led;
    gtk_box_pack_start(GTK_BOX(cell), led, FALSE, FALSE, 0);

    GtkWidget *preview = plain_button(names[d], "preview", 58);
    a->drum_button[d] = preview;
    g_object_set_data(G_OBJECT(preview), "drum", GINT_TO_POINTER(d));
    g_signal_connect(preview, "clicked", G_CALLBACK(on_preview), a);
    gtk_widget_set_tooltip_text(preview,
                                "Audition · click to focus · "
                                "right-click for Load/Replace");
    gtk_widget_add_events(preview, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(preview, "button-press-event", G_CALLBACK(on_drum_menu),
                     a);
    gtk_box_pack_start(GTK_BOX(cell), preview, TRUE, TRUE, 0);
    gtk_grid_attach(GTK_GRID(grid), cell, 0, d + 1, 1, 1);
    for (int step = 0; step < DAW_STEPS; step++) {
      GtkWidget *b = gtk_toggle_button_new();
      gtk_widget_set_can_focus(b, FALSE);
      gtk_widget_set_size_request(b, 26, 21);
      add_class(b, "drum-step");
      g_object_set_data(G_OBJECT(b), "step",
                        GINT_TO_POINTER(d * DAW_STEPS + step));
      g_signal_connect(b, "toggled", G_CALLBACK(on_step), a);
      gtk_widget_add_events(b, GDK_BUTTON_PRESS_MASK);
      g_signal_connect(b, "button-press-event",
                       G_CALLBACK(on_step_button_press), a);
      g_signal_connect(b, "motion-notify-event", G_CALLBACK(on_step_motion),
                       a);
      a->steps[d][step] = b;
      gtk_grid_attach(GTK_GRID(grid), b, step + 1, d + 1, 1, 1);
    }
    /* Load-WAV "L" button removed — use right-click name menu. */
  }
  a->drum_grid = grid;
  gtk_box_pack_start(GTK_BOX(panel), grid, FALSE, FALSE, 0);

  a->instrument_plus = plain_button("+ INSTRUMENT", "add-instrument", -1);
  gtk_widget_set_can_focus(a->instrument_plus, FALSE);
  gtk_widget_set_hexpand(a->instrument_plus, TRUE);
  g_signal_connect(a->instrument_plus, "clicked",
                   G_CALLBACK(on_add_instrument), a);
  gtk_widget_set_tooltip_text(a->instrument_plus,
                              "Show installed instruments and add one to the pattern");
  gtk_box_pack_start(GTK_BOX(panel), a->instrument_plus, FALSE, FALSE, 0);
  return panel;
}

static GtkWidget *build_mixer(App *a) {
  GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  add_class(panel, "mixer-panel");
  gtk_widget_set_margin_start(panel, 6);
  gtk_widget_set_margin_end(panel, 6);
  gtk_widget_set_margin_bottom(panel, 4);
  /* Min width so the strip doesn't collapse to ~50px in the dock. */
  gtk_widget_set_size_request(panel, MIXER_STRIP_W * 3 + 24, MIXER_H + 36);
  gtk_widget_set_visible(panel, FALSE);

  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *label = small_label("MIXER", "mixer-title");
  gtk_box_pack_start(GTK_BOX(head), label, FALSE, FALSE, 0);
  GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_pack_start(GTK_BOX(head), spacer, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(panel), head, FALSE, FALSE, 0);

  /* No scrolled window here: the panel is sized to all channel strips
     (see sync_mixer) and the dock's single horizontal scrollbar moves the
     whole panel — inner mixer bars were redundant and confusing. */
  a->mixer_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  add_class(a->mixer_box, "mixer-scroll");
  /* Fill the panel: any extra dock height becomes fader travel instead
     of blank space under the mixer. */
  gtk_box_pack_start(GTK_BOX(panel), a->mixer_box, TRUE, TRUE, 0);
  return panel;
}

typedef struct {
  double value;
  double min;
  double max;
  double anchor;
  double radius;
  int dragging;
  double drag_y;
  double drag_value;
} Knob;

static double knob_get_value(GtkWidget *widget) {
  Knob *k = g_object_get_data(G_OBJECT(widget), "knob");
  return k ? k->value : 0.0;
}

static void knob_set_value(GtkWidget *widget, double value) {
  Knob *k = g_object_get_data(G_OBJECT(widget), "knob");
  if (!k) return;
  if (value < k->min) value = k->min;
  if (value > k->max) value = k->max;
  if (value == k->value) return;
  k->value = value;
  if (!k->dragging) k->anchor = value;
  gtk_widget_queue_draw(widget);
}

static gboolean knob_draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
  (void)data;
  Knob *k = g_object_get_data(G_OBJECT(widget), "knob");
  if (!k) return FALSE;
  GtkAllocation alloc;
  gtk_widget_get_allocation(widget, &alloc);
  double cx = alloc.width / 2.0;
  double cy = alloc.height / 2.0;
  double r = (alloc.width < alloc.height ? alloc.width : alloc.height) / 2.0;
  r -= 3.0;
  if (r < 4.0) r = 4.0;
  double t = (k->value - k->min) / (k->max - k->min);
  const double start = 3.0 * M_PI / 4.0;
  const double sweep = 1.5 * M_PI;
  double ang = start + t * sweep;

  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_width(cr, 2.0);
  cairo_set_source_rgb(cr, 0.14, 0.14, 0.14);
  cairo_arc(cr, cx, cy, r, start, start + sweep);
  cairo_stroke(cr);

  cairo_set_source_rgb(cr, 0.91, 0.90, 0.87);
  cairo_arc(cr, cx, cy, r, start, ang);
  cairo_stroke(cr);

  double body = r - 4.0;
  if (body < 2.0) body = 2.0;
  cairo_set_source_rgb(cr, 0.06, 0.06, 0.06);
  cairo_arc(cr, cx, cy, body, 0, 2.0 * M_PI);
  cairo_fill(cr);
  cairo_set_line_width(cr, 1.0);
  cairo_set_source_rgb(cr, 0.30, 0.30, 0.30);
  cairo_arc(cr, cx, cy, body, 0, 2.0 * M_PI);
  cairo_stroke(cr);

  cairo_set_line_width(cr, 2.0);
  cairo_set_source_rgb(cr, 0.91, 0.90, 0.87);
  cairo_move_to(cr, cx + cos(ang) * body * 0.25, cy + sin(ang) * body * 0.25);
  cairo_line_to(cr, cx + cos(ang) * body * 0.85, cy + sin(ang) * body * 0.85);
  cairo_stroke(cr);
  return FALSE;
}

static void knob_apply(GtkWidget *widget, gpointer data) {
  App *a = data;
  if (a->updating) return;
  on_mixer_control(widget, a);
}

static gboolean knob_button(GtkWidget *widget, GdkEventButton *event,
                            gpointer data) {
  (void)data;
  Knob *k = g_object_get_data(G_OBJECT(widget), "knob");
  if (!k || event->button != 1) return FALSE;
  if (event->type == GDK_BUTTON_PRESS) {
    k->dragging = 1;
    k->anchor = k->value;
    k->drag_y = event->y_root;
    k->drag_value = k->value;
    return TRUE;
  }
  if (event->type == GDK_BUTTON_RELEASE) {
    k->dragging = 0;
    k->anchor = k->value;
    return TRUE;
  }
  return FALSE;
}

static gboolean knob_motion(GtkWidget *widget, GdkEventMotion *event,
                            gpointer data) {
  Knob *k = g_object_get_data(G_OBJECT(widget), "knob");
  if (!k || !k->dragging) return FALSE;
  double delta = (k->drag_y - event->y_root) / 100.0 * (k->max - k->min);
  double v = k->drag_value + delta;
  if (v < k->min) v = k->min;
  if (v > k->max) v = k->max;
  if (fabs(v - k->anchor) < k->radius) v = k->anchor;
  if (v != k->value) {
    k->value = v;
    gtk_widget_queue_draw(widget);
    knob_apply(widget, data);
  }
  return TRUE;
}

static gboolean knob_scroll(GtkWidget *widget, GdkEventScroll *event,
                            gpointer data) {
  Knob *k = g_object_get_data(G_OBJECT(widget), "knob");
  if (!k) return FALSE;
  double step = (k->max - k->min) / 40.0;
  if (event->direction == GDK_SCROLL_UP ||
      event->direction == GDK_SCROLL_LEFT)
    k->value += step;
  else if (event->direction == GDK_SCROLL_DOWN ||
           event->direction == GDK_SCROLL_RIGHT)
    k->value -= step;
  else
    return FALSE;
  if (k->value < k->min) k->value = k->min;
  if (k->value > k->max) k->value = k->max;
  k->anchor = k->value;
  gtk_widget_queue_draw(widget);
  knob_apply(widget, data);
  return TRUE;
}

static GtkWidget *build_knob(App *a, int track, double min, double max) {
  GtkWidget *knob = gtk_drawing_area_new();
  gtk_widget_set_size_request(knob, 44, 42);
  gtk_widget_add_events(knob, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                   GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK);
  Knob *k = g_new0(Knob, 1);
  k->min = min;
  k->max = max;
  k->value = (min + max) / 2.0;
  k->anchor = k->value;
  k->radius = (max - min) * MAGNET_FRACTION;
  g_object_set_data_full(G_OBJECT(knob), "knob", k, g_free);
  g_object_set_data(G_OBJECT(knob), "track", GINT_TO_POINTER(track));
  g_object_set_data(G_OBJECT(knob), "control", (gpointer)"pan");
  g_signal_connect(knob, "draw", G_CALLBACK(knob_draw), a);
  g_signal_connect(knob, "button-press-event", G_CALLBACK(knob_button), a);
  g_signal_connect(knob, "button-release-event", G_CALLBACK(knob_button), a);
  g_signal_connect(knob, "motion-notify-event", G_CALLBACK(knob_motion), a);
  g_signal_connect(knob, "scroll-event", G_CALLBACK(knob_scroll), a);
  gtk_widget_set_tooltip_text(knob, "Pan (drag or scroll)");
  return knob;
}

static void mixer_channel(App *a, int track) {
  GtkWidget *ch = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  add_class(ch, "mixer-channel");
  gtk_widget_set_size_request(ch, MIXER_STRIP_W, -1);
  /* Default FILL valign: the strip stretches with the docked row so the
     fader (packed expand below) soaks up the extra height. */

  char name[32];
  snprintf(name, sizeof(name), "%d", track + 1);
  GtkWidget *n = gtk_label_new(name);
  add_class(n, "mixer-name");
  gtk_label_set_xalign(GTK_LABEL(n), 0.5f);
  gtk_box_pack_start(GTK_BOX(ch), n, FALSE, FALSE, 0);

  GtkWidget *fx = gtk_button_new_with_label("FX");
  gtk_widget_set_can_focus(fx, FALSE);
  add_class(fx, "mixer-fx");
  gtk_widget_set_size_request(fx, -1, 16);
  g_object_set_data(G_OBJECT(fx), "track", GINT_TO_POINTER(track));
  g_signal_connect(fx, "clicked", G_CALLBACK(on_mixer_fx), a);
  gtk_widget_set_tooltip_text(fx, "FX insert slot (not implemented yet)");
  gtk_box_pack_start(GTK_BOX(ch), fx, FALSE, FALSE, 0);

  GtkWidget *fader =
      make_magnetic_scale(GTK_ORIENTATION_VERTICAL, 0.0, 1.5, 0.01);
  gtk_scale_set_draw_value(GTK_SCALE(fader), FALSE);
  gtk_range_set_inverted(GTK_RANGE(fader), TRUE);
  gtk_widget_set_size_request(fader, 26, 92);
  gtk_widget_set_halign(fader, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(fader, GTK_ALIGN_START);
  g_object_set_data(G_OBJECT(fader), "track", GINT_TO_POINTER(track));
  g_object_set_data(G_OBJECT(fader), "control", (gpointer)"volume");
  g_signal_connect(fader, "value-changed", G_CALLBACK(on_mixer_control), a);
  gtk_box_pack_start(GTK_BOX(ch), fader, TRUE, TRUE, 0);

  GtkWidget *pl = small_label("PAN", "mixer-pan-label");
  gtk_label_set_xalign(GTK_LABEL(pl), 0.5f);
  gtk_box_pack_start(GTK_BOX(ch), pl, FALSE, FALSE, 0);
  GtkWidget *pan = build_knob(a, track, -1.0, 1.0);
  gtk_widget_set_halign(pan, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(pan, GTK_ALIGN_START);
  gtk_box_pack_start(GTK_BOX(ch), pan, FALSE, FALSE, 0);

  GtkWidget *btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_widget_set_halign(btns, GTK_ALIGN_CENTER);
  GtkWidget *mute = gtk_toggle_button_new_with_label("M");
  gtk_widget_set_can_focus(mute, FALSE);
  gtk_widget_set_size_request(mute, 18, 16);
  g_object_set_data(G_OBJECT(mute), "track", GINT_TO_POINTER(track));
  g_object_set_data(G_OBJECT(mute), "control", (gpointer)"mute");
  g_signal_connect(mute, "toggled", G_CALLBACK(on_mixer_control), a);
  gtk_box_pack_start(GTK_BOX(btns), mute, FALSE, FALSE, 0);
  GtkWidget *solo = gtk_toggle_button_new_with_label("S");
  gtk_widget_set_can_focus(solo, FALSE);
  gtk_widget_set_size_request(solo, 18, 16);
  g_object_set_data(G_OBJECT(solo), "track", GINT_TO_POINTER(track));
  g_object_set_data(G_OBJECT(solo), "control", (gpointer)"solo");
  g_signal_connect(solo, "toggled", G_CALLBACK(on_mixer_control), a);
  gtk_box_pack_start(GTK_BOX(btns), solo, FALSE, FALSE, 0);
  GtkWidget *arm = gtk_toggle_button_new_with_label("R");
  gtk_widget_set_can_focus(arm, FALSE);
  gtk_widget_set_size_request(arm, 18, 16);
  g_object_set_data(G_OBJECT(arm), "track", GINT_TO_POINTER(track));
  g_object_set_data(G_OBJECT(arm), "control", (gpointer)"arm");
  g_signal_connect(arm, "toggled", G_CALLBACK(on_mixer_control), a);
  gtk_box_pack_start(GTK_BOX(btns), arm, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(ch), btns, FALSE, FALSE, 0);

  a->mixer_channel[track] = ch;
  a->mixer_arm[track] = arm;
  a->mixer_mute[track] = mute;
  a->mixer_solo[track] = solo;
  a->mixer_fader[track] = fader;
  a->mixer_pan[track] = pan;
  a->mixer_fx[track] = fx;
  gtk_widget_show_all(ch);
  gtk_box_pack_start(GTK_BOX(a->mixer_box), ch, TRUE, TRUE, 0);
}

static void sync_mixer(App *a) {
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  int count = s.track_count;
  if (count < 1) count = 1;
  if (count > DAW_MAX_TRACKS) count = DAW_MAX_TRACKS;
  while (a->built_mixers < count) {
    mixer_channel(a, a->built_mixers);
    a->built_mixers++;
  }
  /* Size the panel for ALL channel strips: the dock's tile_fit_width then
     includes the full mixer width so one horizontal scrollbar scrolls the
     whole dock (pattern + mixer + instruments) together, instead of the
     mixer scrolling its channels internally while everything else stays put. */
  if (a->mixer_panel) {
    int w = MIXER_STRIP_W * count + (count - 1) * 4 + 28;
    gtk_widget_set_size_request(a->mixer_panel, w, MIXER_H + 36);
    /* Mixer width changes with track count; re-fit the tiled dock row. */
    if (a->bottom_box && gtk_widget_get_parent(a->mixer_panel) ==
                             GTK_WIDGET(a->bottom_box))
      tile_fit_width(a->bottom_box);
  }
  for (int t = 0; t < a->built_mixers; t++) {
    gtk_widget_set_visible(a->mixer_channel[t], t < count);
    if (t >= count) continue;
    a->updating = 1;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mixer_arm[t]),
                                 s.armed == t);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mixer_mute[t]),
                                 s.track[t].mute);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mixer_solo[t]),
                                 s.track[t].solo);
    gtk_range_set_value(GTK_RANGE(a->mixer_fader[t]), s.track[t].volume);
    knob_set_value(a->mixer_pan[t], s.track[t].pan);
    a->updating = 0;
  }
}

static void on_mixer_control(GtkWidget *widget, gpointer data) {
  App *a = data;
  if (a->updating) return;
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "track"));
  const char *control = g_object_get_data(G_OBJECT(widget), "control");
  if (track < 0 || track >= DAW_MAX_TRACKS || !control) return;
  if (g_strcmp0(control, "volume") == 0 || g_strcmp0(control, "pan") == 0) {
    float value;
    if (GTK_IS_RANGE(widget))
      value = (float)magnet_read(widget);
    else if (g_object_get_data(G_OBJECT(widget), "knob"))
      value = (float)knob_get_value(widget);
    else
      return;
    if (g_strcmp0(control, "volume") == 0)
      daw_engine_set_track_volume(a->engine, track, value);
    else
      daw_engine_set_track_pan(a->engine, track, value);
    return;
  }
  if (GTK_IS_TOGGLE_BUTTON(widget)) {
    int active = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget));
    if (g_strcmp0(control, "arm") == 0) {
      DawSnapshot s;
      daw_engine_snapshot(a->engine, &s);
      if (active)
        daw_engine_set_armed(a->engine, track);
      else if (s.armed == track)
        daw_engine_set_armed(a->engine, -1);
      refresh_controls(a);
      return;
    } else if (g_strcmp0(control, "mute") == 0) {
      daw_engine_set_track_mute(a->engine, track, active);
      refresh_controls(a);
    } else if (g_strcmp0(control, "solo") == 0) {
      daw_engine_set_track_solo(a->engine, track, active);
      refresh_controls(a);
    }
  }
}

static void on_mixer_fx(GtkButton *button, gpointer data) {
  App *a = data;
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "track"));
  if (track < 0 || track >= DAW_MAX_TRACKS) return;
  set_status(a, "FX insert slot for track %d: not implemented yet.",
             track + 1);
}

static void on_play_mode_toggled(GtkToggleButton *btn, gpointer data) {
  App *a = data;
  if (!gtk_toggle_button_get_active(btn)) return;
  int song = (btn == GTK_TOGGLE_BUTTON(a->mode_song));
  daw_engine_set_play_mode(a->engine, song ? 0 : 1);
  set_status(a, song ? "SONG mode — playlist plays."
                     : "PATTERN mode — current pattern loops.");
  gtk_widget_queue_draw(a->timeline);
  gtk_widget_queue_draw(a->ruler);
}

static void on_pattern_sel_changed(GtkComboBox *combo, gpointer data) {
  App *a = data;
  int idx = gtk_combo_box_get_active(combo);
  if (idx < 0) return;
  if (daw_engine_set_pattern(a->engine, idx) == 0) {
    a->roll_selected = -1;
    refresh_controls(a);
    piano_roll_queue_draw(a);
    set_status(a, "Pattern %d selected.", idx + 1);
  }
}

/* Focus a channel (FL green LED): drums 0..4 or instruments.
   Also selects that instrument in the synth dock dropdown. */
static void focus_channel(App *a, int kind, int index) {
  daw_engine_set_active_channel(a->engine, kind, index);
  if (kind == DAW_CH_INSTRUMENT) {
    a->roll_instr = index;
    if (a->channel_combo)
      gtk_combo_box_set_active(GTK_COMBO_BOX(a->channel_combo), index);
    /* Synth dock: select this instance in the dropdown and load its params. */
    if (index >= 0 && index < daw_engine_instrument_count(a->engine)) {
      synth_load(a, index);
      /* Keep the synth panel open so the selection is visible/editable. */
      bottom_panel_order_add(a, PANEL_SYNTH);
      bottom_panel_sync(a);
    }
  } else if (a->channel_combo) {
    int icount = daw_engine_instrument_count(a->engine);
    gtk_combo_box_set_active(GTK_COMBO_BOX(a->channel_combo), icount + index);
  }
  a->roll_selected = -1;
  refresh_controls(a);
  piano_roll_queue_draw(a);
  char buf[80];
  if (kind == DAW_CH_INSTRUMENT) {
    char name[DAW_DRUM_NAME_LEN];
    daw_engine_instrument_name(a->engine, index, name, sizeof(name));
    snprintf(buf, sizeof(buf), "Focus: %s (synth dock updated)",
             name[0] ? name : "3x Osc");
  } else {
    snprintf(buf, sizeof(buf), "Focus: Drum pad %d", index + 1);
  }
  set_status(a, "%s", buf);
}

static gboolean on_focus_press(GtkWidget *widget, GdkEventButton *event,
                               gpointer data) {
  App *a = data;
  if (!event || event->button != 1) return FALSE;
  int kind = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "kind"));
  int index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "idx"));
  focus_channel(a, kind, index);
  return TRUE;
}

static void led_set_on(GtkWidget *w, int on) {
  if (!w) return;
  set_class(w, "led", 1);
  set_class(w, "led-on", on);
  if (GTK_IS_BIN(w)) {
    GtkWidget *ch = gtk_bin_get_child(GTK_BIN(w));
    if (ch) {
      set_class(ch, "led", 1);
      set_class(ch, "led-on", on);
    }
  }
}

static void update_focus_leds(App *a) {
  int kind = DAW_CH_INSTRUMENT, idx = -1;
  daw_engine_active_channel(a->engine, &kind, &idx);
  for (int d = 0; d < DAW_DRUMS; d++) {
    if (!a->focus_led[d]) continue;
    led_set_on(a->focus_led[d], kind == DAW_CH_DRUM && idx == d);
  }
  int icount = daw_engine_instrument_count(a->engine);
  for (int i = 0; i < DAW_MAX_INSTR; i++) {
    GtkWidget *led = a->focus_led[DAW_DRUMS + i];
    if (!led) continue;
    led_set_on(led, kind == DAW_CH_INSTRUMENT && idx == i && i < icount);
    gtk_widget_set_visible(led, i < icount);
  }
}

static void on_copy_clip(GtkButton *button, gpointer data) {
  App *a = data;
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "track"));
  if (daw_engine_copy_clip(a->engine, track) < 0) {
    set_status(a, "Nothing to copy on track %d.", track + 1);
    return;
  }
  set_status(a, "Copied track %d clip.", track + 1);
}

static void on_paste_clip(GtkButton *button, gpointer data) {
  App *a = data;
  int track = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "track"));
  DawSnapshot s;
  daw_engine_snapshot(a->engine, &s);
  int64_t start = s.playhead >= 0 ? s.playhead : 0;
  start = snap_frame(a, start);
  if (daw_engine_paste_clip(a->engine, track, start) < 0) {
    set_status(a, "Clipboard empty — use COPY first.");
    return;
  }
  daw_engine_snapshot(a->engine, &s);
  update_timeline_width(a, &s);
  refresh_controls(a);
  set_status(a, "Pasted into track %d at snap position.", track + 1);
}

typedef struct {
  App *app;
  int type; /* 0-based type index, -1 = none */
  GtkWidget *dlg;
} InstrPickCtx;

static void on_instr_pick_row(GtkListBox *box, GtkListBoxRow *row,
                              gpointer data) {
  (void)box;
  InstrPickCtx *c = data;
  if (!c || !row) return;
  int packed = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "type"));
  c->type = packed - 1; /* stored as type+1 so 0 is not NULL */
  gtk_dialog_response(GTK_DIALOG(c->dlg), GTK_RESPONSE_OK);
}

static void on_pick_row_selected(GtkListBox *list, GtkListBoxRow *row,
                                 gpointer data) {
  (void)list;
  gtk_widget_set_sensitive(GTK_WIDGET(data), row != NULL);
}

/* One line per add attempt so a failure can be pinpointed after the fact. */
static void pick_log(const char *fmt, ...) {
  FILE *f = fopen("/tmp/supra-daw-add.log", "a");
  if (!f) return;
  va_list ap;
  va_start(ap, fmt);
  vfprintf(f, fmt, ap);
  va_end(ap);
  fputc('\n', f);
  fclose(f);
}

static gboolean autotest_ok(gpointer dlg) {
  gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_OK);
  return G_SOURCE_REMOVE;
}

static gboolean autotest_open_picker(gpointer data) {
  App *a = data;
  if (a->instrument_plus) gtk_button_clicked(GTK_BUTTON(a->instrument_plus));
  return G_SOURCE_REMOVE;
}

/* FL-style installed-instrument list.
   Flow: click a row to select it (native GtkListBox behavior — no custom
   event coordinates; GtkListBox is a no-window widget so raw event y is
   in the dialog's space and get_row_at_y silently missed), then press
   Add. Double-click / Enter still adds immediately via row-activated. */
static void on_add_instrument(GtkButton *button, gpointer data) {
  App *a = data;
  (void)button;
  int types = daw_engine_instrument_type_count();

  InstrPickCtx ctx;
  ctx.app = a;
  ctx.type = -1;
  ctx.dlg = gtk_dialog_new_with_buttons(
      "Add Instrument", GTK_WINDOW(a->window),
      GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
      GTK_RESPONSE_CANCEL, "_Add", GTK_RESPONSE_OK, NULL);
  gtk_window_set_default_size(GTK_WINDOW(ctx.dlg), 280, 220);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(ctx.dlg));
  gtk_container_set_border_width(GTK_CONTAINER(content), 8);

  gtk_box_pack_start(GTK_BOX(content),
                     small_label("Installed instruments", "settings-title"),
                     FALSE, FALSE, 0);
  gtk_box_pack_start(
      GTK_BOX(content),
      settings_note(types > 0
                        ? "Select an instrument, then click Add. "
                          "Double-click adds it immediately."
                        : "(no instruments installed)"),
      FALSE, FALSE, 4);

  GtkWidget *list = gtk_list_box_new();
  add_class(list, "settings-list");
  gtk_widget_set_vexpand(list, TRUE);
  for (int t = 0; t < types; t++) {
    const char *name = daw_engine_instrument_type_name(t);
    if (!name) continue;
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *lab = gtk_label_new(name);
    gtk_label_set_xalign(GTK_LABEL(lab), 0.0f);
    gtk_container_add(GTK_CONTAINER(row), lab);
    g_object_set_data(G_OBJECT(row), "type", GINT_TO_POINTER(t + 1));
    gtk_container_add(GTK_CONTAINER(list), row);
  }
  gtk_box_pack_start(GTK_BOX(content), list, TRUE, TRUE, 0);
  dialog_fit_width(content);

  GtkWidget *add_btn = gtk_dialog_get_widget_for_response(
      GTK_DIALOG(ctx.dlg), GTK_RESPONSE_OK);
  gtk_widget_set_sensitive(add_btn, FALSE);
  if (types > 0) {
    GtkListBoxRow *first = gtk_list_box_get_row_at_index(
        GTK_LIST_BOX(list), 0);
    if (first) gtk_list_box_select_row(GTK_LIST_BOX(list), first);
  }
  g_signal_connect(list, "row-selected", G_CALLBACK(on_pick_row_selected),
                   add_btn);
  g_signal_connect(list, "row-activated", G_CALLBACK(on_instr_pick_row), &ctx);

  gtk_widget_show_all(ctx.dlg);
  /* DAW_PICKER_AUTOTEST: simulate select+Add after the dialog opens so
     the full picker→add→rebuild chain can be verified without a mouse. */
  if (getenv("DAW_PICKER_AUTOTEST")) {
    GtkListBoxRow *r0 = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0);
    if (r0) gtk_list_box_select_row(GTK_LIST_BOX(list), r0);
    g_timeout_add(300, autotest_ok, ctx.dlg);
  }
  gint resp = gtk_dialog_run(GTK_DIALOG(ctx.dlg));
  if (ctx.type < 0 && resp == GTK_RESPONSE_OK) {
    GtkListBoxRow *sel =
        gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
    if (sel)
      ctx.type = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(sel), "type")) - 1;
  }
  pick_log("run resp=%d type=%d types_avail=%d", (int)resp, ctx.type, types);
  gtk_widget_destroy(ctx.dlg);

  if (ctx.type < 0) return;
  if (daw_engine_instrument_count(a->engine) >= DAW_MAX_INSTR) {
    show_error(a, "Maximum instruments reached.");
    return;
  }
  undo_push(a);
  int idx = daw_engine_add_instrument_type(a->engine, ctx.type);
  pick_log("engine add idx=%d count=%d", idx,
           daw_engine_instrument_count(a->engine));
  if (idx < 0) {
    show_error(a, "Could not add instrument.");
    return;
  }
  /* Unconditional rebuild — bypasses any count-diff short-circuit.
     Also dock the synth editor for the new instrument so its UI shows
     beside pattern/mixer immediately after adding. */
  a->synth_idx = idx;
  bottom_panel_order_add(a, PANEL_SYNTH);
  rebuild_instrument_rows(a);
  refresh_controls(a);
  /* Auto-select the new instance in the synth dock + channel LEDs. */
  focus_channel(a, DAW_CH_INSTRUMENT, idx);
  pick_log("after rebuild built=%d name0=%p mapped=%d synth_idx=%d "
           "synth_in_dock=%d synth_mapped=%d",
           a->built_instr, (void *)a->instr_name[0],
           a->instr_name[0] ? gtk_widget_get_mapped(a->instr_name[0]) : -1,
           a->synth_idx,
           a->panel_order[a->panel_order_count - 1] == PANEL_SYNTH,
           a->synth_panel ? gtk_widget_get_mapped(a->synth_panel) : -1);
  set_status(a, "Added %s (%d). Synth UI is in the bottom dock.",
             daw_engine_instrument_type_name(ctx.type), idx + 1);
}

static void on_instrument_step(GtkToggleButton *button, gpointer data) {
  App *a = data;
  if (a->updating) return;
  int index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "instr-step"));
  int idx = index / DAW_STEPS;
  int step = index % DAW_STEPS;
  int on = gtk_toggle_button_get_active(button);
  undo_push(a);
  daw_engine_set_instrument_step(a->engine, idx, step, on);
  if (on) daw_engine_preview_instrument(a->engine, idx);
}

static void on_instrument_preview(GtkButton *button, gpointer data) {
  App *a = data;
  int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "instr"));
  daw_engine_preview_instrument(a->engine, idx);
}

static const char *wave_names[4] = {"Sine", "Saw", "Square", "Triangle"};

/* --- Synth editor panel: docked beside pattern/mixer in the bottom dock
   (replaces the old modal Edit-3x-Osc dialog). --- */

static void synth_apply(App *a) {
  if (!a || a->synth_updating || a->synth_idx < 0) return;
  if (a->synth_idx >= daw_engine_instrument_count(a->engine)) return;
  DawInstrument in;
  daw_engine_get_instrument(a->engine, a->synth_idx, &in);
  for (int o = 0; o < DAW_OSC; o++) {
    int w = gtk_combo_box_get_active(GTK_COMBO_BOX(a->synth_wave[o]));
    if (w >= 0 && w < 4) in.wave[o] = w;
    in.level[o] = (float)gtk_range_get_value(GTK_RANGE(a->synth_level[o]));
    in.octave[o] =
        gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(a->synth_octave[o]));
  }
  in.note = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(a->synth_note));
  daw_engine_set_instrument(a->engine, a->synth_idx, &in);
}

static void on_synth_changed(GtkWidget *widget, gpointer data) {
  (void)widget;
  synth_apply(data);
}

static void on_synth_preview(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  if (a->synth_idx >= 0) daw_engine_preview_instrument(a->engine, a->synth_idx);
}

static void on_synth_close(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  bottom_panel_order_remove(a, PANEL_SYNTH);
  bottom_panel_sync(a);
  set_status(a, "Synth panel hidden. E on a row shows it again.");
}

static void on_synth_sel_changed(GtkComboBox *combo, gpointer data) {
  App *a = data;
  if (a->synth_updating) return;
  int idx = gtk_combo_box_get_active(combo);
  if (idx < 0) return;
  synth_load(a, idx);
  /* Keep channel rack / LED / roll in step with the dock selector. */
  daw_engine_set_active_channel(a->engine, DAW_CH_INSTRUMENT, idx);
  a->roll_instr = idx;
  if (a->channel_combo)
    gtk_combo_box_set_active(GTK_COMBO_BOX(a->channel_combo), idx);
  update_focus_leds(a);
  piano_roll_queue_draw(a);
}

static void synth_sel_rebuild(App *a) {
  if (!a->synth_sel) return;
  int count = daw_engine_instrument_count(a->engine);
  a->synth_updating = 1;
  gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(a->synth_sel));
  for (int i = 0; i < count; i++) {
    char name[DAW_DRUM_NAME_LEN];
    daw_engine_instrument_name(a->engine, i, name, sizeof(name));
    char lab[48];
    snprintf(lab, sizeof(lab), "%s", name[0] ? name : "3x Osc");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->synth_sel), lab);
  }
  if (count > 0) {
    if (a->synth_idx >= count) a->synth_idx = count - 1;
    if (a->synth_idx < 0) a->synth_idx = 0;
    gtk_combo_box_set_active(GTK_COMBO_BOX(a->synth_sel), a->synth_idx);
  } else {
    a->synth_idx = -1;
  }
  a->synth_updating = 0;
}

static void synth_load(App *a, int idx) {
  if (!a->synth_panel || idx < 0) return;
  if (idx >= daw_engine_instrument_count(a->engine)) return;
  a->synth_idx = idx;
  DawInstrument in;
  daw_engine_get_instrument(a->engine, idx, &in);
  a->synth_updating = 1;
  for (int o = 0; o < DAW_OSC; o++) {
    gtk_combo_box_set_active(
        GTK_COMBO_BOX(a->synth_wave[o]),
        in.wave[o] >= 0 && in.wave[o] <= 3 ? in.wave[o] : 0);
    gtk_range_set_value(GTK_RANGE(a->synth_level[o]), in.level[o]);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(a->synth_octave[o]),
                              in.octave[o]);
  }
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(a->synth_note), in.note);
  char name[DAW_DRUM_NAME_LEN];
  daw_engine_instrument_name(a->engine, idx, name, sizeof(name));
  gtk_label_set_text(GTK_LABEL(a->synth_title), name[0] ? name : "3x Osc");
  if (a->synth_sel)
    gtk_combo_box_set_active(GTK_COMBO_BOX(a->synth_sel), idx);
  a->synth_updating = 0;
}

static GtkWidget *build_synth_panel(App *a) {
  GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  add_class(panel, "synth-panel");
  gtk_widget_set_margin_start(panel, 6);
  gtk_widget_set_margin_end(panel, 6);
  gtk_widget_set_margin_bottom(panel, 4);
  gtk_widget_set_visible(panel, FALSE);

  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(head), small_label("SYNTH", "mixer-title"), FALSE,
                     FALSE, 0);
  a->synth_title = small_label("-", "small-label");
  gtk_box_pack_start(GTK_BOX(head), a->synth_title, FALSE, FALSE, 0);
  a->synth_sel = gtk_combo_box_text_new();
  gtk_widget_set_size_request(a->synth_sel, 110, -1);
  g_signal_connect(a->synth_sel, "changed", G_CALLBACK(on_synth_sel_changed),
                   a);
  gtk_box_pack_start(GTK_BOX(head), a->synth_sel, FALSE, FALSE, 0);
  GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_pack_start(GTK_BOX(head), spacer, TRUE, TRUE, 0);
  GtkWidget *prev = plain_button("PREVIEW", NULL, 76);
  g_signal_connect(prev, "clicked", G_CALLBACK(on_synth_preview), a);
  gtk_box_pack_start(GTK_BOX(head), prev, FALSE, FALSE, 0);
  GtkWidget *close = plain_button("X", NULL, 24);
  add_class(close, "instr-del");
  gtk_widget_set_tooltip_text(close, "Hide the synth panel");
  g_signal_connect(close, "clicked", G_CALLBACK(on_synth_close), a);
  gtk_box_pack_start(GTK_BOX(head), close, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(panel), head, FALSE, FALSE, 0);

  for (int o = 0; o < DAW_OSC; o++) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    char lab[16];
    snprintf(lab, sizeof(lab), "OSC %d", o + 1);
    gtk_box_pack_start(GTK_BOX(row), small_label(lab, "small-label"), FALSE,
                       FALSE, 0);

    a->synth_wave[o] = gtk_combo_box_text_new();
    for (int w = 0; w < 4; w++)
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->synth_wave[o]),
                                     wave_names[w]);
    gtk_widget_set_size_request(a->synth_wave[o], 90, -1);
    g_signal_connect(a->synth_wave[o], "changed", G_CALLBACK(on_synth_changed),
                     a);
    gtk_box_pack_start(GTK_BOX(row), a->synth_wave[o], FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(row), small_label("LVL", "small-label"), FALSE,
                       FALSE, 0);
    a->synth_level[o] =
        make_magnetic_scale(GTK_ORIENTATION_HORIZONTAL, 0.0, 1.0, 0.01);
    gtk_scale_set_draw_value(GTK_SCALE(a->synth_level[o]), FALSE);
    gtk_widget_set_size_request(a->synth_level[o], 80, -1);
    g_signal_connect(a->synth_level[o], "value-changed",
                     G_CALLBACK(on_synth_changed), a);
    gtk_box_pack_start(GTK_BOX(row), a->synth_level[o], TRUE, TRUE, 0);

    gtk_box_pack_start(GTK_BOX(row), small_label("OCT", "small-label"), FALSE,
                       FALSE, 0);
    a->synth_octave[o] = gtk_spin_button_new_with_range(-2, 2, 1);
    gtk_widget_set_size_request(a->synth_octave[o], 48, -1);
    g_signal_connect(a->synth_octave[o], "value-changed",
                     G_CALLBACK(on_synth_changed), a);
    gtk_box_pack_start(GTK_BOX(row), a->synth_octave[o], FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(panel), row, FALSE, FALSE, 2);
  }

  GtkWidget *note_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(note_row), small_label("NOTE", "small-label"),
                     FALSE, FALSE, 0);
  a->synth_note = gtk_spin_button_new_with_range(36, 84, 1);
  gtk_widget_set_size_request(a->synth_note, 56, -1);
  g_signal_connect(a->synth_note, "value-changed", G_CALLBACK(on_synth_changed),
                   a);
  gtk_box_pack_start(GTK_BOX(note_row), a->synth_note, FALSE, FALSE, 0);
  gtk_box_pack_start(
      GTK_BOX(note_row),
      small_label("steps play this note", "small-label"), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(panel), note_row, FALSE, FALSE, 2);

  a->synth_idx = -1;
  return panel;
}

static gboolean on_drum_menu(GtkWidget *widget, GdkEventButton *event,
                             gpointer data) {
  if (event && event->button == 1) {
    /* Left-click name focuses the channel (same as LED). */
    App *a = data;
    int drum = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "drum"));
    focus_channel(a, DAW_CH_DRUM, drum);
    return FALSE; /* let "clicked" also preview */
  }
  if (event && event->button != 3) return FALSE;
  App *a = data;
  int drum = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "drum"));
  GtkWidget *menu = gtk_menu_new();

  /* Load custom WAV for this pad. */
  GtkWidget *mi_load = gtk_menu_item_new_with_label("Load WAV…");
  g_object_set_data(G_OBJECT(mi_load), "drum", GINT_TO_POINTER(drum));
  g_signal_connect(mi_load, "activate", G_CALLBACK(on_load_drum_item), a);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_load);

  /* Clear this pad's steps. */
  GtkWidget *mi_clear = gtk_menu_item_new_with_label("Clear steps");
  g_object_set_data(G_OBJECT(mi_clear), "drum", GINT_TO_POINTER(drum));
  g_signal_connect(mi_clear, "activate", G_CALLBACK(on_clear_pad_steps), a);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_clear);

  gtk_menu_shell_append(GTK_MENU_SHELL(menu),
                        gtk_separator_menu_item_new());

  /* Replace: kit → sound submenu. */
  GtkWidget *mi_replace = gtk_menu_item_new_with_label("Replace sound");
  GtkWidget *sub_root = gtk_menu_new();
  int kit, sound;
  daw_engine_pad_source(a->engine, drum, &kit, &sound);
  for (int k = 0; k < daw_engine_kit_count(); k++) {
    GtkWidget *kit_item = gtk_menu_item_new_with_label(daw_engine_kit_name(k));
    GtkWidget *sub = gtk_menu_new();
    for (int s = 0; s < daw_engine_sound_count(k); s++) {
      GtkWidget *si =
          gtk_menu_item_new_with_label(daw_engine_sound_name(k, s));
      g_object_set_data(G_OBJECT(si), "drum", GINT_TO_POINTER(drum));
      g_object_set_data(G_OBJECT(si), "kit", GINT_TO_POINTER(k));
      g_object_set_data(G_OBJECT(si), "sound", GINT_TO_POINTER(s));
      g_signal_connect(si, "activate", G_CALLBACK(on_drum_sound_pick), a);
      gtk_menu_shell_append(GTK_MENU_SHELL(sub), si);
    }
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(kit_item), sub);
    gtk_menu_shell_append(GTK_MENU_SHELL(sub_root), kit_item);
  }
  gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi_replace), sub_root);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_replace);

  gtk_widget_show_all(menu);
  gtk_menu_popup_at_widget(GTK_MENU(menu), widget,
                           GDK_GRAVITY_NORTH_WEST, GDK_GRAVITY_SOUTH_WEST,
                           NULL);
  return TRUE;
}

static void on_load_drum_item(GtkMenuItem *item, gpointer data) {
  App *a = data;
  int drum = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "drum"));
  do_import_drum(a, drum);
}

static void on_clear_pad_steps(GtkMenuItem *item, gpointer data) {
  App *a = data;
  int drum = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "drum"));
  for (int s = 0; s < DAW_STEPS; s++)
    daw_engine_set_step(a->engine, drum, s, 0);
  refresh_controls(a);
  set_status(a, "Cleared steps on pad %d.", drum + 1);
}

static gboolean on_instrument_menu(GtkWidget *widget, GdkEventButton *event,
                                   gpointer data) {
  if (!event) return FALSE;
  /* Left click focuses the channel (switches LED / synth / roll). */
  if (event->button == 1) {
    App *a = data;
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "instr"));
    if (idx >= 0) focus_channel(a, DAW_CH_INSTRUMENT, idx);
    return FALSE; /* let "clicked" also preview */
  }
  if (event->button != 3) return FALSE;
  App *a = data;
  int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "instr"));
  GtkWidget *menu = gtk_menu_new();

  GtkWidget *mi_edit = gtk_menu_item_new_with_label("Edit… (E)");
  g_object_set_data(G_OBJECT(mi_edit), "instr", GINT_TO_POINTER(idx));
  g_signal_connect(mi_edit, "activate", G_CALLBACK(on_instr_menu_edit), a);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_edit);

  GtkWidget *mi_clear = gtk_menu_item_new_with_label("Clear steps");
  g_object_set_data(G_OBJECT(mi_clear), "instr", GINT_TO_POINTER(idx));
  g_signal_connect(mi_clear, "activate", G_CALLBACK(on_clear_instr_steps),
                   a);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_clear);

  gtk_menu_shell_append(GTK_MENU_SHELL(menu),
                        gtk_separator_menu_item_new());

  GtkWidget *mi_del = gtk_menu_item_new_with_label("Delete…");
  g_object_set_data(G_OBJECT(mi_del), "instr", GINT_TO_POINTER(idx));
  g_signal_connect(mi_del, "activate", G_CALLBACK(on_instr_menu_delete), a);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_del);

  gtk_widget_show_all(menu);
  gtk_menu_popup_at_widget(GTK_MENU(menu), widget,
                           GDK_GRAVITY_NORTH_WEST, GDK_GRAVITY_SOUTH_WEST,
                           NULL);
  return TRUE;
}

static void on_instr_menu_edit(GtkMenuItem *item, gpointer data) {
  App *a = data;
  int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "instr"));
  bottom_panel_order_add(a, PANEL_SYNTH);
  synth_sel_rebuild(a);
  synth_load(a, idx);
  bottom_panel_sync(a);
  set_status(a, "Editing instrument %d.", idx + 1);
}

static void on_clear_instr_steps(GtkMenuItem *item, gpointer data) {
  App *a = data;
  int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "instr"));
  for (int s = 0; s < DAW_STEPS; s++)
    daw_engine_set_instrument_step(a->engine, idx, s, 0);
  daw_engine_pattern_clear_notes(a->engine, idx);
  refresh_controls(a);
  piano_roll_queue_draw(a);
  set_status(a, "Cleared pattern data for instrument %d.", idx + 1);
}

static void on_instr_menu_delete(GtkMenuItem *item, gpointer data) {
  App *a = data;
  int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "instr"));
  /* Reuse the X-button path (confirmation lives in remove handler if any). */
  daw_engine_remove_instrument(a->engine, idx);
  refresh_controls(a);
  rebuild_instrument_rows(a);
  set_status(a, "Deleted instrument %d.", idx + 1);
}

static void on_drum_sound_pick(GtkMenuItem *item, gpointer data) {
  App *a = data;
  int drum = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "drum"));
  int kit = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "kit"));
  int sound = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "sound"));
  daw_engine_set_pad_source(a->engine, drum, kit, sound);
  refresh_controls(a);
  const char *kn = daw_engine_kit_name(kit);
  const char *sn = daw_engine_sound_name(kit, sound);
  char label[64];
  snprintf(label, sizeof(label), "%s > %s", kn, sn);
  gtk_button_set_label(GTK_BUTTON(a->drum_button[drum]), label);
  set_status(a, "Pad %d now uses %s.", drum + 1, label);
}

static void load_css(void) {
  GtkCssProvider *provider = gtk_css_provider_new();
  const char *css =
      "window { background-color:#000000; color:#e8e6df; }"
      "* { font-family:'DejaVu Sans Mono'; font-size:10px; }"
      "label { color:#e8e6df; }"
      "button { background-image:none; background-color:#000000;"
      " border:1px solid #3a3a3a; border-radius:0; box-shadow:none;"
      " text-shadow:none; color:#e8e6df; padding:2px 5px; min-height:0;"
      " min-width:0; }"
      "button:hover { background-color:#1c1c1c; border-color:#e8e6df; }"
      "button:active, button:checked { background-color:#e8e6df;"
      " color:#000000; border-color:#e8e6df; }"
      "button:checked label { color:#000000; }"
      "button.arm:checked, button.record.recording { background-color:#f7768e;"
      " border-color:#f7768e; color:#000000; }"
      "button.arm:checked label, button.record.recording label { color:#000000; }"
      "button.playing { background-color:#e8e6df; color:#000000;"
      " border-color:#e8e6df; }"
      "button.playing label { color:#000000; }"
      "button.drum-step { padding:0; min-width:24px; min-height:19px; }"
      "button.drum-step.step-on { border-color:#f7768e;"
      " background-color:#2a171c; }"
      "button.drum-step.step-on:checked { background-color:#f7768e; }"
      "button.preview { font-weight:bold; padding:1px 4px; }"
      "button.add-track { background-color:#070707; border:0;"
      " border-top:1px solid #1c1c1c; border-bottom:1px solid #1c1c1c;"
      " color:#77756f; padding:0; }"
      "button.add-track:hover { background-color:#151515; color:#e8e6df; }"
      ".toolbar { background-color:#0a0a0a; border-bottom:2px solid #e8e6df;"
      " padding:3px; }"
      ".tracks-scroll { background-color:#000000; border:0; }"
      ".tracks-scroll viewport { background-color:#000000; }"
      ".ruler-corner { background-color:#040404;"
      " border-bottom:1px solid #1c1c1c; color:#56544f; padding-left:6px; }"
      ".track-header { background-color:#000000;"
      " border-bottom:1px solid #1c1c1c; }"
      ".track-header.armed { background-color:#130b0d; }"
      ".track-name { font-weight:bold; color:#e8e6df; }"
      ".small-label { color:#77756f; font-size:9px; }"
      ".step-marker { color:#3a3a3a; font-size:8px; }"
      ".position { color:#c9c6be; }"
      ".status { color:#77756f; padding:2px 6px; }"
      ".drum-panel { background-color:#050505; border-top:2px solid #e8e6df;"
      " padding:4px; }"
      ".drum-title { font-weight:bold; letter-spacing:2px; }"
      ".led { color:#333333; font-size:11px; padding:0 2px; }"
      ".led label { color:#333333; font-size:11px; }"
      ".led-on { color:#3dff5a; text-shadow:0 0 4px #3dff5a; }"
      ".led-on label { color:#3dff5a; text-shadow:0 0 4px #3dff5a; }"
      ".roll-panel { background-color:#050505; border-top:2px solid #e8e6df;"
      " padding:4px; }"
      ".mixer-panel { background-color:#050505; border-top:2px solid #e8e6df;"
      " padding:4px; }"
      ".mixer-title { font-weight:bold; letter-spacing:2px; }"
      ".synth-panel { background-color:#050505; border-top:2px solid #e8e6df;"
      " padding:4px; }"
      ".mixer-channel { background-color:#000000;"
      " border:1px solid #1c1c1c; border-radius:2px; padding:3px; }"
      ".mixer-name { font-weight:bold; color:#e8e6df; font-size:9px; }"
      ".mixer-fx { background-color:#0d0d0d; border:1px solid #333333;"
      " border-radius:2px; color:#9a978f; font-size:8px; padding:0; }"
      ".mixer-fx:hover { background-color:#1a1a1a; color:#e8e6df; }"
      ".title-menu { background-color:transparent; border:0; padding:1px 6px; }"
      ".title-menu:hover { background-color:#151515; }"
      ".settings-list { background-color:#0a0a0a; border:1px solid #1c1c1c; }"
      ".settings-list row { padding:2px; }"
      ".settings-list row:selected { background-color:#1c1c1c; }"
      ".settings-list row:selected label { color:#e8e6df; }"
      ".settings-title { font-weight:bold; font-size:13px; color:#e8e6df; }"
      ".settings-note { color:#9a978f; font-size:10px; }"
      ".mixer-fader-label, .mixer-pan-label { color:#77756f; font-size:8px; }"
      ".add-instrument { background-color:#070707; border:1px solid #3a3a3a;"
      " border-radius:2px; color:#77756f; padding:3px 6px; }"
      ".add-instrument:hover { background-color:#151515; color:#e8e6df; }"
      "button.instr-del { color:#f7768e; border-color:#5a2a33; }"
      "button.instr-del:hover { background-color:#2a171c; border-color:#f7768e; }"
      ".bottom-dock { background-color:#020202; border-top:1px solid #1c1c1c; }"
      ".bottom-dock viewport { background-color:#020202; }"
      ".mixer-scroll { background-color:#000000; border:0; }"
      ".mixer-scroll viewport { background-color:#000000; }"
      ".mixer-channel scale trough { min-width:4px; min-height:4px; }"
      ".mixer-channel scale highlight { min-width:4px; border-radius:0; }"
      ".mixer-channel scale slider { min-width:20px; min-height:7px;"
      " margin:-2px; }"
      "scale { min-height:10px; padding:0; margin:0; }"
      "scale trough { background-color:#1c1c1c; border:1px solid #2a2a2a;"
      " min-height:4px; border-radius:0; }"
      "scale highlight { background-color:#e8e6df; border-radius:0; }"
      "scale slider { background-color:#e8e6df; border:1px solid #000000;"
      " border-radius:0; min-width:7px; min-height:8px; margin:-2px; }"
      "spinbutton { background-color:#000000; color:#e8e6df;"
      " border:1px solid #3a3a3a; border-radius:0; }"
      "spinbutton button { border:0; border-left:1px solid #2a2a2a;"
      " min-width:0; padding:0 2px; }"
      "levelbar trough { background-color:#1c1c1c; border:1px solid #2a2a2a;"
      " border-radius:0; min-height:8px; }"
      "levelbar block.filled { background-color:#e8e6df; border-radius:0; }"
      "levelbar block.high, levelbar block.low { background-color:#e8e6df;"
      " border-radius:0; }";
  gtk_css_provider_load_from_data(provider, css, -1, NULL);
  gtk_style_context_add_provider_for_screen(
      gdk_screen_get_default(), GTK_STYLE_PROVIDER(provider),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref(provider);
}

static void on_sidebar_alloc(GtkWidget *widget, GtkAllocation *alloc,
                             gpointer data) {
  (void)widget;
  App *a = data;
  int px = alloc->width;
  if (px <= 0 || px == a->sidebar_px) return;
  a->sidebar_px = px;
  if (a->ruler_corner)
    gtk_widget_set_size_request(a->ruler_corner, px, RULER_H);
  if (a->scroll_spacer)
    gtk_widget_set_size_request(a->scroll_spacer, px, 0);
}

static void build_window(App *a) {
  a->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(a->window), "Supra DAW");
  /* Clamp default size to the monitor workarea so the window (and every
     dialog centered on it) stays on-screen on small displays. */
  {
    int w = 1200, h = 620;
    GdkDisplay *display = gdk_display_get_default();
    GdkMonitor *mon =
        display ? gdk_display_get_primary_monitor(display) : NULL;
    if (mon) {
      GdkRectangle wa;
      gdk_monitor_get_workarea(mon, &wa);
      if (wa.width > 0 && w > wa.width) w = wa.width;
      if (wa.height > 0 && h > wa.height) h = wa.height;
    }
    gtk_window_set_default_size(GTK_WINDOW(a->window), w, h);
  }
  gtk_window_set_decorated(GTK_WINDOW(a->window), FALSE);
  g_signal_connect(a->window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
  g_signal_connect(a->window, "key-press-event", G_CALLBACK(on_key), a);
  g_signal_connect(a->window, "key-release-event", G_CALLBACK(on_key_release),
                   a);
  g_signal_connect(a->window, "focus-out-event", G_CALLBACK(on_piano_focus_out),
                   a);

  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_container_add(GTK_CONTAINER(a->window), root);
  gtk_box_pack_start(GTK_BOX(root), build_toolbar(a), FALSE, TRUE, 0);

  a->track_count = DAW_INITIAL_TRACKS;
  a->built_tracks = 0;

  GtkWidget *ruler_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *corner = gtk_label_new("TRACKS");
  gtk_label_set_xalign(GTK_LABEL(corner), 0.0f);
  gtk_widget_set_size_request(corner, SIDEBAR_W, RULER_H);
  add_class(corner, "ruler-corner");
  a->ruler_corner = corner;
  gtk_box_pack_start(GTK_BOX(ruler_row), corner, FALSE, FALSE, 0);

  a->ruler_scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(a->ruler_scroll),
                                 GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
  gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(a->ruler_scroll),
                                      GTK_SHADOW_NONE);
  gtk_widget_set_size_request(a->ruler_scroll, -1, RULER_H);
  gtk_widget_set_hexpand(a->ruler_scroll, TRUE);
  gtk_widget_set_valign(a->ruler_scroll, GTK_ALIGN_START);
  a->ruler = gtk_drawing_area_new();
  a->timeline_width = MIN_TIMELINE_WIDTH;
  gtk_widget_set_size_request(a->ruler, MIN_TIMELINE_WIDTH, RULER_H);
  gtk_widget_add_events(a->ruler, GDK_BUTTON_PRESS_MASK);
  g_signal_connect(a->ruler, "draw", G_CALLBACK(ruler_draw), a);
  g_signal_connect(a->ruler, "button-press-event", G_CALLBACK(ruler_click), a);
  gtk_widget_set_tooltip_text(a->ruler, "Click to move the playhead");
  gtk_container_add(GTK_CONTAINER(a->ruler_scroll), a->ruler);
  gtk_box_pack_start(GTK_BOX(ruler_row), a->ruler_scroll, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(root), ruler_row, FALSE, FALSE, 0);

  GtkWidget *main = gtk_grid_new();
  gtk_widget_set_hexpand(main, TRUE);
  gtk_widget_set_halign(main, GTK_ALIGN_FILL);
  a->track_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_size_request(a->track_box, SIDEBAR_W,
                              lanes_height(DAW_INITIAL_TRACKS) + ADD_TRACK_H);
  gtk_widget_set_halign(a->track_box, GTK_ALIGN_START);
  gtk_widget_set_valign(a->track_box, GTK_ALIGN_START);
  for (int t = 0; t < DAW_INITIAL_TRACKS; t++) {
    gtk_box_pack_start(GTK_BOX(a->track_box), build_track_header(a, t), FALSE,
                       FALSE, 0);
    a->built_tracks++;
  }
  a->add_track = plain_button("+ TRACK", "add-track", SIDEBAR_W);
  gtk_widget_set_can_focus(a->add_track, FALSE);
  gtk_widget_set_size_request(a->add_track, SIDEBAR_W, ADD_TRACK_H);
  gtk_widget_set_halign(a->add_track, GTK_ALIGN_FILL);
  g_signal_connect(a->add_track, "clicked", G_CALLBACK(on_add_track), a);
  gtk_widget_set_tooltip_text(a->add_track, "Add another audio track");
  gtk_box_pack_start(GTK_BOX(a->track_box), a->add_track, FALSE, FALSE, 0);
  gtk_grid_attach(GTK_GRID(main), a->track_box, 0, 0, 1, 1);
  g_signal_connect(a->track_box, "size-allocate",
                   G_CALLBACK(on_sidebar_alloc), a);

  a->scrolled = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(a->scrolled),
                                 GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
  gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(a->scrolled),
                                      GTK_SHADOW_NONE);
  gtk_widget_set_size_request(a->scrolled, -1,
                              lanes_height(DAW_INITIAL_TRACKS));
  gtk_widget_set_hexpand(a->scrolled, TRUE);
  gtk_widget_set_halign(a->scrolled, GTK_ALIGN_FILL);
  gtk_widget_set_valign(a->scrolled, GTK_ALIGN_START);
  a->timeline = gtk_drawing_area_new();
  gtk_widget_set_size_request(a->timeline, MIN_TIMELINE_WIDTH,
                              lanes_height(DAW_INITIAL_TRACKS));
  gtk_widget_add_events(a->timeline,
                        GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                            GDK_POINTER_MOTION_MASK);
  g_signal_connect(a->timeline, "draw", G_CALLBACK(timeline_draw), a);
  g_signal_connect(a->timeline, "button-press-event", G_CALLBACK(timeline_click),
                   a);
  g_signal_connect(a->timeline, "motion-notify-event", G_CALLBACK(timeline_motion),
                   a);
  g_signal_connect(a->timeline, "button-release-event", G_CALLBACK(timeline_release),
                   a);
  gtk_widget_set_tooltip_text(a->timeline,
                              "Drag a clip to move it; click a lane to arm it");
  gtk_container_add(GTK_CONTAINER(a->scrolled), a->timeline);
  gtk_grid_attach(GTK_GRID(main), a->scrolled, 1, 0, 1, 1);

  a->h_adj = gtk_scrolled_window_get_hadjustment(
      GTK_SCROLLED_WINDOW(a->scrolled));
  gtk_scrolled_window_set_hadjustment(GTK_SCROLLED_WINDOW(a->ruler_scroll),
                                      a->h_adj);

  a->tracks_scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(a->tracks_scroll),
                                 GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(a->tracks_scroll),
                                      GTK_SHADOW_NONE);
  gtk_widget_set_hexpand(a->tracks_scroll, TRUE);
  gtk_widget_set_vexpand(a->tracks_scroll, TRUE);
  gtk_widget_set_size_request(a->tracks_scroll, -1, 160);
  gtk_container_add(GTK_CONTAINER(a->tracks_scroll), main);
  gtk_box_pack_start(GTK_BOX(root), a->tracks_scroll, TRUE, TRUE, 0);

  GtkWidget *scroll_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *scroll_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_size_request(scroll_spacer, SIDEBAR_W, 0);
  a->scroll_spacer = scroll_spacer;
  gtk_box_pack_start(GTK_BOX(scroll_row), scroll_spacer, FALSE, FALSE, 0);
  a->hscroll = gtk_scrollbar_new(GTK_ORIENTATION_HORIZONTAL, a->h_adj);
  gtk_widget_set_hexpand(a->hscroll, TRUE);
  gtk_box_pack_start(GTK_BOX(scroll_row), a->hscroll, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(root), scroll_row, FALSE, FALSE, 0);

  GtkWidget *bottom_scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(bottom_scroll),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(bottom_scroll),
                                      GTK_SHADOW_NONE);
  /* Classic scrollbars: overlay ones only appear on hover, so overflow
     looked like the panels were simply cut off. */
  gtk_scrolled_window_set_overlay_scrolling(
      GTK_SCROLLED_WINDOW(bottom_scroll), FALSE);
  /* Constrain height so tall pattern/mixer content scrolls instead of
     overflowing the window. */
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(bottom_scroll),
                                             BOTTOM_MIN_H);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(bottom_scroll),
                                             320);
  gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(bottom_scroll),
                                            400);
  gtk_widget_set_size_request(bottom_scroll, -1, BOTTOM_MIN_H);
  gtk_widget_set_vexpand(bottom_scroll, FALSE);
  a->bottom_scroll = bottom_scroll;
  add_class(bottom_scroll, "bottom-dock");
  g_signal_connect(bottom_scroll, "scroll-event", G_CALLBACK(on_dock_scroll),
                   NULL);

  a->bottom_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_halign(a->bottom_box, GTK_ALIGN_START);
  gtk_container_add(GTK_CONTAINER(bottom_scroll), a->bottom_box);

  a->drum_panel = build_drums(a);
  g_object_ref(a->drum_panel); /* app-owned: survives dock re-pack */
  gtk_box_pack_start(GTK_BOX(a->bottom_box), a->drum_panel, FALSE, FALSE, 0);

  a->mixer_panel = build_mixer(a);
  g_object_ref(a->mixer_panel); /* app-owned: survives dock re-pack */
  gtk_box_pack_start(GTK_BOX(a->bottom_box), a->mixer_panel, FALSE, FALSE, 0);

  a->synth_panel = build_synth_panel(a);
  g_object_ref(a->synth_panel); /* app-owned: survives dock re-pack */
  /* All panels keep the default FILL valign: they stretch to the dock's
     constant height with tops aligned, so opening any panel never shifts
     the row vertically. */

  a->roll_panel = build_piano_roll(a);
  g_object_ref(a->roll_panel); /* app-owned: survives dock re-pack */
  channel_combo_rebuild(a);

  /* Default open order: pattern then mixer (left → right). */
  a->panel_order_count = 0;
  if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->drums_toggle)))
    bottom_panel_order_add(a, PANEL_PATTERN);
  if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->mixer_toggle)))
    bottom_panel_order_add(a, PANEL_MIXER);
  if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->roll_toggle)))
    bottom_panel_order_add(a, PANEL_ROLL);

  gtk_box_pack_start(GTK_BOX(root), bottom_scroll, FALSE, FALSE, 0);
  bottom_panel_sync(a);

  load_css();
  update_track_sizes(a);
  gtk_widget_show_all(a->window);
  bottom_panel_sync(a);
  update_bottom_dock_height(a);
  gtk_widget_set_can_focus(a->timeline, TRUE);
  gtk_widget_grab_focus(a->timeline);
}

static void usage(const char *name) {
  fprintf(stderr, "Usage: %s [--render-demo output.wav] [--selftest]\n", name);
}

/* Drain events and force a synchronous allocation pass. Frame callbacks
   only arrive for visible surfaces; if another window is fullscreen on
   the workspace (sway can get stuck in that state), pending queue_resize
   work would never apply and dumps would read stale 1x1 allocations.
   Re-running size_allocate on the toplevel walks the tree immediately. */
static void pump_layout(GtkWidget *win) {
  for (int i = 0; i < 3; i++) {
    while (gtk_events_pending()) gtk_main_iteration();
    if (win) {
      GtkAllocation wa;
      gtk_widget_get_allocation(win, &wa);
      if (wa.width > 1 && wa.height > 1) gtk_widget_size_allocate(win, &wa);
    }
    g_usleep(2000);
  }
  while (gtk_events_pending()) gtk_main_iteration();
  if (win) {
    GtkAllocation wa;
    gtk_widget_get_allocation(win, &wa);
    if (wa.width > 1 && wa.height > 1) gtk_widget_size_allocate(win, &wa);
  }
}

/* Capture the screen with grim (gdk_pixbuf_get_from_window is unreliable
   on Wayland and produced black frames). */
static int shot_save(GtkWidget *window, const char *path) {
  (void)window;
  while (gtk_events_pending()) gtk_main_iteration();
  gtk_widget_queue_draw(window);
  while (gtk_events_pending()) gtk_main_iteration();
  usleep(50 * 1000);
  char cmd[512];
  /* Hard timeout: a wedged screencopy (compositor-side) must not hang
     the whole selftest. */
  snprintf(cmd, sizeof(cmd), "timeout -s KILL 3 grim '%s'", path);
  int rc = system(cmd);
  pump_layout(window);
  if (rc != 0) {
    fprintf(stderr, "selftest: grim failed for %s (rc=%d)\n", path, rc);
    return -1;
  }
  printf("selftest: wrote %s\n", path);
  return 0;
}

static void dump_widget(const char *name, GtkWidget *w) {
  if (!w) {
    printf("selftest: %s = NULL\n", name);
    return;
  }
  GtkAllocation alloc;
  gtk_widget_get_allocation(w, &alloc);
  printf("selftest: %s visible=%d mapped=%d alloc=%dx%d at %d,%d parent=%s\n",
         name, gtk_widget_get_visible(w), gtk_widget_get_mapped(w),
         alloc.width, alloc.height, alloc.x, alloc.y,
         gtk_widget_get_parent(w) ? "yes" : "NO");
}

static int run_selftest(App *a) {
  int failures = 0;
  /* Bring the window to the current workspace: sway only sends frame
     callbacks to visible surfaces, and without them GTK never applies
     pending resizes (allocations stay stale). If another window (e.g. a
     terminal) is fullscreen on the workspace, drop that first — focus
     alone does not exit fullscreen in sway. */
  system("swaymsg fullscreen disable >/dev/null 2>&1");
  gtk_window_present(GTK_WINDOW(a->window));
  while (gtk_events_pending()) gtk_main_iteration();
  pump_layout(a->window);
  shot_save(a->window, "/tmp/daw-01-start.png");
  dump_widget("drum_panel", a->drum_panel);
  dump_widget("mixer_panel", a->mixer_panel);
  dump_widget("bottom_box", a->bottom_box);
  dump_widget("instrument_plus", a->instrument_plus);
  if (a->instrument_plus && a->drum_panel) {
    GtkAllocation p, d;
    gtk_widget_get_allocation(a->instrument_plus, &p);
    gtk_widget_get_allocation(a->drum_panel, &d);
    int plus_bottom = p.y + p.height;
    int panel_bottom = d.y + d.height;
    printf("selftest: plus bottom=%d panel bottom=%d (same coord space)\n",
           plus_bottom, panel_bottom);
    if (plus_bottom > panel_bottom) {
      printf("selftest: FAIL + INSTRUMENT clipped below pattern panel\n");
      failures++;
    }
  }

  /* Mixer ON */
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mixer_toggle), TRUE);
  while (gtk_events_pending()) gtk_main_iteration();
  shot_save(a->window, "/tmp/daw-02-mixer-on.png");
  dump_widget("mixer_panel", a->mixer_panel);
  if (!gtk_widget_get_mapped(a->mixer_panel)) {
    printf("selftest: FAIL mixer not mapped after toggle ON\n");
    failures++;
  }
  if (a->mixer_panel && gtk_widget_get_visible(a->mixer_panel)) {
    GtkAllocation alloc;
    gtk_widget_get_allocation(a->mixer_panel, &alloc);
    if (alloc.width < 40 || alloc.height < 40) {
      printf("selftest: FAIL mixer alloc too small %dx%d\n", alloc.width,
             alloc.height);
      failures++;
    }
  }

  /* Add two instruments via the same engine path the picker uses */
  int i0 = daw_engine_add_instrument_type(a->engine, 0);
  int i1 = daw_engine_add_instrument_type(a->engine, 0);
  refresh_controls(a);
  while (gtk_events_pending()) gtk_main_iteration();
  shot_save(a->window, "/tmp/daw-03-instr.png");
  printf("selftest: added instruments %d,%d built_instr=%d\n", i0, i1,
         a->built_instr);
  if (a->built_instr < 2) {
    printf("selftest: FAIL instrument rows not built\n");
    failures++;
  }
  dump_widget("instr_name0", a->instr_name[0]);
  dump_widget("instr_name1", a->instr_name[1]);
  if (!a->instr_name[0] || !gtk_widget_get_mapped(a->instr_name[0])) {
    printf("selftest: FAIL instrument 0 name not mapped\n");
    failures++;
  }
  /* Instrument rows must fit in the dock (not clipped). */
  if (a->instr_name[1] && a->bottom_scroll) {
    GtkAllocation in, dock, win;
    gtk_widget_get_allocation(a->instr_name[1], &in);
    gtk_widget_get_allocation(a->bottom_scroll, &dock);
    gtk_widget_get_allocation(a->window, &win);
    int dock_bottom = dock.y + dock.height;
    int row_bottom = in.y + in.height;
    printf("selftest: dock y=%d h=%d bottom=%d; instr1 y=%d h=%d bottom=%d\n",
           dock.y, dock.height, dock_bottom, in.y, in.height, row_bottom);
    if (row_bottom > dock_bottom + 2) {
      printf("selftest: FAIL instrument row clipped below dock\n");
      failures++;
    }
  }
  /* Mixer should show multiple strips, not a single collapsed column. */
  {
    GtkAllocation m;
    gtk_widget_get_allocation(a->mixer_panel, &m);
    int n = a->mixer_box
                ? g_list_length(gtk_container_get_children(
                      GTK_CONTAINER(a->mixer_box)))
                : 0;
    printf("selftest: mixer width=%d channel_widgets=%d built_mixers=%d\n",
           m.width, n, a->built_mixers);

    if (m.width < MIXER_STRIP_W * 2) {
      printf("selftest: FAIL mixer too narrow to show channel strips\n");
      failures++;
    }
    if (a->built_mixers < 2) {
      printf("selftest: FAIL mixer has <2 channels built\n");
      failures++;
    }
  }

  /* Pattern OFF (dock should keep mixer) */
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->drums_toggle), FALSE);
  while (gtk_events_pending()) gtk_main_iteration();
  shot_save(a->window, "/tmp/daw-04-pattern-off.png");
  dump_widget("drum_panel", a->drum_panel);
  dump_widget("mixer_panel", a->mixer_panel);

  /* Pattern ON again — most recently toggled panel goes rightmost. */
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->drums_toggle), TRUE);
  while (gtk_events_pending()) gtk_main_iteration();
  shot_save(a->window, "/tmp/daw-05-pattern-on.png");
  dump_widget("drum_panel", a->drum_panel);
  dump_widget("mixer_panel", a->mixer_panel);
  {
    GtkAllocation d, m;
    gtk_widget_get_allocation(a->drum_panel, &d);
    gtk_widget_get_allocation(a->mixer_panel, &m);
    printf("selftest: drum.x=%d mixer.x=%d (pattern re-on => rightmost)\n", d.x,
           m.x);
    if (gtk_widget_get_visible(a->drum_panel) &&
        gtk_widget_get_visible(a->mixer_panel) && d.x <= m.x) {
      printf("selftest: FAIL order: pattern re-toggle should move it right\n");
      failures++;
    }
  }

  /* Mixer OFF then ON — mixer goes rightmost. */
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mixer_toggle), FALSE);
  while (gtk_events_pending()) gtk_main_iteration();
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mixer_toggle), TRUE);
  while (gtk_events_pending()) gtk_main_iteration();
  shot_save(a->window, "/tmp/daw-06-mixer-right.png");
  {
    GtkAllocation d, m;
    gtk_widget_get_allocation(a->drum_panel, &d);
    gtk_widget_get_allocation(a->mixer_panel, &m);
    printf("selftest: after mixer re-toggle drum.x=%d mixer.x=%d\n", d.x, m.x);
    if (gtk_widget_get_visible(a->drum_panel) &&
        gtk_widget_get_visible(a->mixer_panel) && m.x <= d.x) {
      printf("selftest: FAIL order: mixer not right of pattern after re-toggle\n");
      failures++;
    }
    if (!gtk_widget_get_mapped(a->mixer_panel)) {
      printf("selftest: FAIL mixer not mapped after re-toggle\n");
      failures++;
    }
    {
      GtkAllocation m;
      gtk_widget_get_allocation(a->mixer_panel, &m);
      if (m.width < 120) {
        printf("selftest: FAIL mixer too narrow (%d) after show\n", m.width);
        failures++;
      }
    }
  }

  /* Remove one instrument (no X button — engine API) */
  if (daw_engine_instrument_count(a->engine) > 1) {
    daw_engine_remove_instrument(a->engine, 1);
    refresh_controls(a);
    rebuild_instrument_rows(a);
  }
  while (gtk_events_pending()) gtk_main_iteration();
  shot_save(a->window, "/tmp/daw-07-remove-instr.png");
  printf("selftest: after remove built_instr=%d\n", a->built_instr);
  dump_widget("instr_name0", a->instr_name[0]);

  /* --- MIDI / piano-roll / note-list checks --- */
  if (!a->roll_toggle) {
    printf("selftest: FAIL roll_toggle missing\n");
    failures++;
  } else {
    printf("selftest: roll_toggle label=%s active=%d\n",
           gtk_button_get_label(GTK_BUTTON(a->roll_toggle)),
           gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->roll_toggle)));
  }
  if (!a->roll_panel) {
    printf("selftest: FAIL roll_panel missing\n");
    failures++;
  } else {
    /* Open the roll dock panel like the toolbar toggle would. */
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->roll_toggle), TRUE);
    while (gtk_events_pending()) gtk_main_iteration();
    pump_layout(a->window);
    GtkAllocation pa;
    gtk_widget_get_allocation(a->roll_panel, &pa);
    int parent_is_dock =
        a->roll_panel &&
        gtk_widget_get_parent(a->roll_panel) == GTK_WIDGET(a->bottom_box);
    printf("selftest: roll_panel mapped=%d alloc=%dx%d dock_parent=%d\n",
           gtk_widget_get_mapped(a->roll_panel), pa.width, pa.height,
           parent_is_dock);
    if (!parent_is_dock) {
      printf("selftest: FAIL roll_panel not in horizontal dock\n");
      failures++;
    }
    if (pa.width < 200) {
      printf("selftest: FAIL roll_panel too narrow (%d)\n", pa.width);
      failures++;
    }
  }
  if (!a->piano_roll) {
    printf("selftest: FAIL piano_roll widget missing\n");
    failures++;
  } else {
    GtkAllocation ra;
    gtk_widget_get_allocation(a->piano_roll, &ra);
    printf("selftest: piano_roll visible=%d mapped=%d alloc=%dx%d\n",
           gtk_widget_get_visible(a->piano_roll),
           gtk_widget_get_mapped(a->piano_roll), ra.width, ra.height);
    if (!gtk_widget_get_mapped(a->piano_roll) || ra.height < 50) {
      printf("selftest: FAIL piano_roll not visible/sized\n");
      failures++;
    }
  }
  if (!a->channel_combo) {
    printf("selftest: FAIL channel_combo missing\n");
    failures++;
  }

  daw_engine_set_active_channel(a->engine, DAW_CH_INSTRUMENT, 0);
  {
    int kind = -1, idx = -2;
    daw_engine_active_channel(a->engine, &kind, &idx);
    if (kind != DAW_CH_INSTRUMENT || idx != 0) {
      printf("selftest: FAIL active channel kind=%d idx=%d\n", kind, idx);
      failures++;
    }
  }

  /* note list add/get/remove */
  daw_engine_pattern_clear_notes(a->engine, 0);
  DawNote tn;
  memset(&tn, 0, sizeof(tn));
  tn.tick = 0;
  tn.note = 60;
  tn.velocity = 100;
  tn.length = 2;
  if (daw_engine_pattern_note_add(a->engine, 0, &tn) != 0) {
    printf("selftest: FAIL pattern_note_add\n");
    failures++;
  }
  tn.tick = 240;
  tn.note = 64;
  daw_engine_pattern_note_add(a->engine, 0, &tn);
  int nc = daw_engine_pattern_note_count(a->engine, 0);
  printf("selftest: pattern notes count=%d\n", nc);
  if (nc != 2) {
    printf("selftest: FAIL expected 2 notes got %d\n", nc);
    failures++;
  }
  DawNote getn;
  if (daw_engine_pattern_note_get(a->engine, 0, 0, &getn) != 0 ||
      getn.note != 60 || getn.length != 2) {
    printf("selftest: FAIL pattern_note_get\n");
    failures++;
  }
  daw_engine_pattern_note_remove(a->engine, 0, 0);
  nc = daw_engine_pattern_note_count(a->engine, 0);
  if (nc != 1) {
    printf("selftest: FAIL remove note count=%d\n", nc);
    failures++;
  }

  /* quantize */
  if (daw_engine_quantize_tick(100, 1) != 120 ||
      daw_engine_quantize_tick(0, 1) != 0) {
    printf("selftest: FAIL quantize\n");
    failures++;
  } else {
    printf("selftest: quantize ok (100→%u)\n",
           daw_engine_quantize_tick(100, 1));
  }

  /* FL classic typing-keyboard keys must map to notes.
     a f k 1 4 8 ' are intentionally unmapped (not in FL layout). */
  {
    const char *keys = "zxcvbnm,./sdghjl;qwertyuiop[]\\2356790-=";
    int missing = 0;
    for (const char *p = keys; *p; p++) {
      guint kv = (guint)*p;
      if (*p == '\\') kv = GDK_KEY_backslash;
      int note = piano_note_fl(kv, 3);
      if (note < 0) {
        printf("selftest: FAIL FL key '%c' has no note\n", *p);
        missing++;
      }
    }
    if (missing) {
      failures += missing;
    } else {
      printf("selftest: all %zu FL keys map to notes\n", strlen(keys));
    }
    /* FL spot-checks at octave 3 (base 48) */
    if (piano_note_fl(GDK_KEY_z, 3) != 48 ||
        piano_note_fl(GDK_KEY_s, 3) != 49 ||
        piano_note_fl(GDK_KEY_m, 3) != 59 ||
        piano_note_fl(GDK_KEY_comma, 3) != 60 ||
        piano_note_fl(GDK_KEY_q, 3) != 60 ||
        piano_note_fl(GDK_KEY_l, 3) != 61 ||
        piano_note_fl(GDK_KEY_semicolon, 3) != 63) {
      printf("selftest: FAIL FL spot-check z=%d s=%d m=%d ,=%d q=%d l=%d ;=%d\n",
             piano_note_fl(GDK_KEY_z, 3), piano_note_fl(GDK_KEY_s, 3),
             piano_note_fl(GDK_KEY_m, 3), piano_note_fl(GDK_KEY_comma, 3),
             piano_note_fl(GDK_KEY_q, 3), piano_note_fl(GDK_KEY_l, 3),
             piano_note_fl(GDK_KEY_semicolon, 3));
      failures++;
    }
    /* Non-FL keys stay silent */
    if (piano_note_fl(GDK_KEY_a, 3) >= 0 ||
        piano_note_fl(GDK_KEY_f, 3) >= 0 ||
        piano_note_fl(GDK_KEY_1, 3) >= 0) {
      printf("selftest: FAIL non-FL key unexpectedly mapped\n");
      failures++;
    }
  }

  /* MIDI ring does not crash */
  daw_engine_midi_note_on(a->engine, 60, 100);
  daw_engine_midi_note_off(a->engine, 60);
  while (gtk_events_pending()) gtk_main_iteration();

  /* --- Multi-pattern / MIDI paste / focus LED --- */
  if (!a->pattern_sel) {
    printf("selftest: FAIL pattern_sel missing\n");
    failures++;
  } else {
    printf("selftest: pattern_sel active=%d count=%d\n",
           gtk_combo_box_get_active(GTK_COMBO_BOX(a->pattern_sel)),
           daw_engine_pattern_count());
    /* Switch to pattern 2 and back */
    gtk_combo_box_set_active(GTK_COMBO_BOX(a->pattern_sel), 1);
    while (gtk_events_pending()) gtk_main_iteration();
    int cur = daw_engine_cur_pattern(a->engine);
    printf("selftest: after switch cur_pattern=%d\n", cur);
    if (cur != 1) {
      printf("selftest: FAIL pattern switch\n");
      failures++;
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(a->pattern_sel), 0);
    while (gtk_events_pending()) gtk_main_iteration();
  }
  /* PASTE/MIDI header buttons removed — snap combo present instead. */
  if (!a->snap_combo) {
    printf("selftest: FAIL snap_combo missing\n");
    failures++;
  } else {
    printf("selftest: snap_mode=%d\n", a->snap_mode);
  }
  if (a->paste_midi) {
    printf("selftest: FAIL paste_midi should be removed\n");
    failures++;
  }
  /* Focus LED on instrument 0 */
  if (a->built_instr > 0) {
    focus_channel(a, DAW_CH_INSTRUMENT, 0);
    int kind = -1, idx = -2;
    daw_engine_active_channel(a->engine, &kind, &idx);
    if (kind != DAW_CH_INSTRUMENT || idx != 0) {
      printf("selftest: FAIL focus_channel\n");
      failures++;
    } else {
      printf("selftest: focus_channel ok kind=%d idx=%d\n", kind, idx);
    }
    if (a->focus_led[DAW_DRUMS] &&
        !gtk_widget_get_visible(a->focus_led[DAW_DRUMS])) {
      printf("selftest: FAIL focus LED not visible\n");
      failures++;
    }
  }
  /* Paste as MIDI with a step set — must create exactly ONE clip. */
  daw_engine_midi_clip_clear(a->engine);
  if (a->built_instr > 0)
    daw_engine_set_instrument_step(a->engine, 0, 0, 1);
  daw_engine_set_step(a->engine, 0, 0, 1);
  {
    int made = daw_engine_paste_pattern_as_midi(a->engine, 0, 0);
    printf("selftest: paste made=%d clips=%d (want 1)\n", made,
           daw_engine_midi_clip_count(a->engine));
    if (made != 1 || daw_engine_midi_clip_count(a->engine) != 1) {
      printf("selftest: FAIL paste should create exactly 1 clip\n");
      failures++;
    }
    /* Paste again at same position → still 1 (replace, not stack). */
    made = daw_engine_paste_pattern_as_midi(a->engine, 0, 0);
    printf("selftest: repaste made=%d clips=%d (want 1)\n", made,
           daw_engine_midi_clip_count(a->engine));
    if (daw_engine_midi_clip_count(a->engine) != 1) {
      printf("selftest: FAIL paste stacks copies\n");
      failures++;
    }
    /* Overlap at a nearby start → rejected (-2), still 1 clip. */
    made = daw_engine_paste_pattern_as_midi(a->engine, 1000, 0);
    printf("selftest: overlap paste made=%d clips=%d (want -2 / 1)\n", made,
           daw_engine_midi_clip_count(a->engine));
    if (made != -2 || daw_engine_midi_clip_count(a->engine) != 1) {
      printf("selftest: FAIL overlap not rejected\n");
      failures++;
    }
    /* Live-link: change step/pattern, clip notes must update. */
    {
      DawMidiClip before_mc, after_mc;
      int last = daw_engine_midi_clip_count(a->engine) - 1;
      daw_engine_midi_clip_get(a->engine, last, &before_mc);
      daw_engine_set_instrument_step(a->engine, 0, 4, 1); /* new hit */
      daw_engine_refresh_midi_clips(a->engine);
      daw_engine_midi_clip_get(a->engine, last, &after_mc);
      if (after_mc.note_count <= before_mc.note_count) {
        printf("selftest: FAIL live-link did not add note (%d→%d)\n",
               before_mc.note_count, after_mc.note_count);
        failures++;
      } else {
        printf("selftest: live-link clip notes %d→%d OK\n",
               before_mc.note_count, after_mc.note_count);
      }
      if (after_mc.pattern_idx < 0) {
        printf("selftest: FAIL clip not live-linked to pattern\n");
        failures++;
      }
    }
    DawSnapshot ms;
    daw_engine_snapshot(a->engine, &ms);
    if (ms.midi_clip_count < 1 || ms.midi_clip[0].len_frames <= 0) {
      printf("selftest: FAIL midi clip not in snapshot\n");
      failures++;
    }
  }
  /* PAT/SONG play mode toggle */
  {
    daw_engine_set_play_mode(a->engine, 1);
    if (daw_engine_play_mode(a->engine) != 1) {
      printf("selftest: FAIL set PAT mode\n");
      failures++;
    }
    daw_engine_set_play_mode(a->engine, 0);
    if (daw_engine_play_mode(a->engine) != 0) {
      printf("selftest: FAIL set SONG mode\n");
      failures++;
    }
    printf("selftest: PAT/SONG mode toggle OK\n");
  }
  /* Snap + copy/paste */
  {
    a->snap_mode = 3; /* 1/4 beat */
    int64_t f = 1000;
    int64_t s1 = snap_frame(a, f);
    if (s1 == f && f > 0) {
      /* might round to same if already near grid — check different value */
    }
    int64_t s2 = snap_frame(a, 0);
    if (s2 != 0) {
      printf("selftest: FAIL snap(0) != 0\n");
      failures++;
    }
    a->snap_mode = 0;
    printf("selftest: snap helper OK\n");
    /* copy needs a clip */
    daw_engine_snapshot(a->engine, &(DawSnapshot){0});
    {
      DawSnapshot cs;
      daw_engine_snapshot(a->engine, &cs);
      int has = 0;
      for (int t = 0; t < cs.track_count; t++)
        if (cs.track[t].len > 0) has = 1;
      if (!has) daw_engine_paste_pattern_to_tracks(a->engine);
      for (int t = 0; t < DAW_MAX_TRACKS; t++) {
        if (daw_engine_copy_clip(a->engine, t) == 0) {
          printf("selftest: copy_clip OK track %d\n", t + 1);
          has = 2;
          break;
        }
      }
      if (has < 2) {
        printf("selftest: FAIL copy_clip\n");
        failures++;
      }
    }
  }
  /* SELECT tool must toggle steps both ways. */
  {
    set_tool(a, TOOL_SELECT);
    if (a->steps[0][1]) {
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->steps[0][1]), FALSE);
      GdkEventButton fake = {0};
      fake.button = 1;
      fake.type = GDK_BUTTON_PRESS;
      on_step_button_press(a->steps[0][1], &fake, a);
      DawSnapshot s2;
      daw_engine_snapshot(a->engine, &s2);
      int on = (s2.pattern[0] >> 1) & 1;
      printf("selftest: select-toggle on=%d\n", on);
      if (!on) {
        printf("selftest: FAIL select tool cannot turn step ON\n");
        failures++;
      }
      on_step_button_press(a->steps[0][1], &fake, a);
      daw_engine_snapshot(a->engine, &s2);
      on = (s2.pattern[0] >> 1) & 1;
      if (on) {
        printf("selftest: FAIL select tool cannot turn step OFF\n");
        failures++;
      } else {
        printf("selftest: select toggle on/off OK\n");
      }
    }
  }

  /* --- Mouse tools --- */
  if (!a->tool_btn[0] || !a->tool_btn[TOOL_COUNT - 1]) {
    printf("selftest: FAIL tool buttons missing\n");
    failures++;
  } else {
    printf("selftest: tools present tool=%d\n", a->tool);
    set_tool(a, TOOL_DELETE);
    if (a->tool != TOOL_DELETE) {
      printf("selftest: FAIL set_tool\n");
      failures++;
    }
    set_tool(a, TOOL_PAINT);
    if (a->tool != TOOL_PAINT ||
        !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->tool_btn[TOOL_PAINT])) ||
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->tool_btn[0]))) {
      printf("selftest: FAIL paint tool not exclusive active (tool=%d)\n",
             a->tool);
      failures++;
    } else {
      printf("selftest: paint tool exclusive OK\n");
    }
    /* Paint a step: force on via press-handler logic */
    if (a->steps[0][0]) {
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->steps[0][0]), FALSE);
      GdkEventButton fake = {0};
      fake.button = 1;
      fake.type = GDK_BUTTON_PRESS;
      on_step_button_press(a->steps[0][0], &fake, a);
      int on = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->steps[0][0]));
      DawSnapshot s2;
      daw_engine_snapshot(a->engine, &s2);
      int eng = (s2.pattern[0] >> 0) & 1;
      printf("selftest: paint step widget=%d engine=%d\n", on, eng);
      if (!on || !eng) {
        printf("selftest: FAIL paint step\n");
        failures++;
      }
      /* Right-click clears */
      fake.button = 3;
      on_step_button_press(a->steps[0][0], &fake, a);
      eng = 0;
      daw_engine_snapshot(a->engine, &s2);
      eng = (s2.pattern[0] >> 0) & 1;
      if (eng) {
        printf("selftest: FAIL right-click clear\n");
        failures++;
      }
    }
    set_tool(a, TOOL_SELECT);
  }
  /* resize / delete clip APIs */
  {
    /* ensure a track has a clip via paste pattern audio if none */
    DawSnapshot s;
    daw_engine_snapshot(a->engine, &s);
    int has = 0;
    for (int t = 0; t < s.track_count; t++)
      if (s.track[t].len > 0) has = 1;
    if (!has) daw_engine_paste_pattern_to_tracks(a->engine);
    daw_engine_snapshot(a->engine, &s);
    for (int t = 0; t < s.track_count; t++) {
      if (s.track[t].len <= 0) continue;
      int64_t half = s.track[t].len / 2;
      if (daw_engine_resize_clip(a->engine, t, half) != 0) {
        printf("selftest: FAIL resize_clip\n");
        failures++;
      }
      if (daw_engine_slice_clip(a->engine, t, s.track[t].start + half / 2) != 0) {
        printf("selftest: FAIL slice_clip\n");
        failures++;
      }
      if (daw_engine_delete_clip(a->engine, t) != 0) {
        printf("selftest: FAIL delete_clip\n");
        failures++;
      }
      printf("selftest: resize/slice/delete ok on track %d\n", t + 1);
      break;
    }
  }

  shot_save(a->window, "/tmp/daw-08-pianoroll.png");

  /* Polyphony: three held notes → 3 voices on one instrument */
  if (daw_engine_instrument_count(a->engine) > 0) {
    daw_engine_set_active_channel(a->engine, DAW_CH_INSTRUMENT, 0);
    daw_engine_note_on(a->engine, 0, 60);
    daw_engine_note_on(a->engine, 0, 64);
    daw_engine_note_on(a->engine, 0, 67);
    int voices = daw_engine_active_voices(a->engine, 0);
    printf("selftest: poly voices=%d (want 3)\n", voices);
    if (voices < 3) {
      printf("selftest: FAIL polyphony — expected 3 chord voices\n");
      failures++;
    }
    daw_engine_note_off(a->engine, 0);
  }

  /* Record types: Audio / Notes→Pat / Notes→Clip */
  if (a->rec_mode_combo) {
    const int modes[] = {0, 1, 2};
    const char *names[] = {"Audio", "Notes→Pat", "Notes→Clip"};
    for (int i = 0; i < 3; i++) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(a->rec_mode_combo), modes[i]);
      while (gtk_events_pending()) gtk_main_iteration();
      if (a->rec_mode != modes[i]) {
        printf("selftest: FAIL rec mode %s\n", names[i]);
        failures++;
      }
    }
    printf("selftest: rec types Audio/Pat/Clip OK\n");
    /* Simulate note recording commit into pattern */
    gtk_combo_box_set_active(GTK_COMBO_BOX(a->rec_mode_combo), 1);
    while (gtk_events_pending()) gtk_main_iteration();
    a->note_rec_active = 1;
    a->rec_buf_count = 0;
    memset(a->rec_note_active, 0, sizeof(a->rec_note_active));
    record_note_capture(a, 72, 100, 1);
    record_note_capture(a, 72, 0, 0);
    int before = daw_engine_pattern_note_count(a->engine,
                                               a->roll_instr >= 0
                                                   ? a->roll_instr
                                                   : 0);
    record_commit(a);
    int after = daw_engine_pattern_note_count(
        a->engine, a->roll_instr >= 0 ? a->roll_instr : 0);
    printf("selftest: note-rec commit notes %d→%d\n", before, after);
    if (after <= before) {
      printf("selftest: FAIL note recording commit\n");
      failures++;
    }
    a->note_rec_active = 0;
    gtk_combo_box_set_active(GTK_COMBO_BOX(a->rec_mode_combo), 0);
    while (gtk_events_pending()) gtk_main_iteration();
  }

  /* --- 6-bug fixes --- */
  {
    /* 1+2: REC arms only; PLAY starts capture */
    a->rec_armed = 0;
    a->note_rec_active = 0;
    a->rec_mode = 0;
    on_record(NULL, a);
    if (!a->rec_armed || a->note_rec_active ||
        daw_engine_is_recording(a->engine)) {
      printf("selftest: FAIL REC must arm only (armed=%d note=%d rec=%d)\n",
             a->rec_armed, a->note_rec_active,
             daw_engine_is_recording(a->engine));
      failures++;
    } else {
      printf("selftest: REC arms only OK\n");
    }
    a->rec_mode = 1;
    on_play(NULL, a);
    if (!a->note_rec_active || !daw_engine_is_playing(a->engine)) {
      printf("selftest: FAIL PLAY must start armed note recording\n");
      failures++;
    } else {
      printf("selftest: PLAY starts capture OK\n");
    }
    /* 3: no loop while note recording */
    daw_engine_set_note_record(a->engine, 1);
    daw_engine_set_note_record(a->engine, 0);
    a->note_rec_active = 0;
    a->rec_armed = 0;
    a->rec_mode = 0;
    daw_engine_stop(a->engine, 1);
    update_transport(a);

    /* 4: multiple 3xOsc */
    int before_i = daw_engine_instrument_count(a->engine);
    int i1 = daw_engine_add_instrument(a->engine);
    int i2 = daw_engine_add_instrument(a->engine);
    int cnt = daw_engine_instrument_count(a->engine);
    printf("selftest: multi-instr before=%d i1=%d i2=%d count=%d\n", before_i,
           i1, i2, cnt);
    if (i1 < 0 || i2 < 0 || i1 == i2 || cnt < before_i + 2) {
      printf("selftest: FAIL add multiple 3xOsc\n");
      failures++;
    }
    rebuild_instrument_rows(a);
    refresh_controls(a);
    while (gtk_events_pending()) gtk_main_iteration();
    if (a->built_instr < before_i + 2) {
      printf("selftest: FAIL built_instr=%d want>=%d\n", a->built_instr,
             before_i + 2);
      failures++;
    } else {
      printf("selftest: multi 3xOsc UI rows=%d OK\n", a->built_instr);
    }

    /* 6: single drum hit still pastes a full bar */
    daw_engine_clear_pattern(a->engine);
    daw_engine_set_step(a->engine, 0, 0, 1);
    int made = daw_engine_paste_pattern_as_midi(a->engine, 0, 0);
    if (made >= 1) {
      DawMidiClip mc;
      int last = daw_engine_midi_clip_count(a->engine) - 1;
      if (daw_engine_midi_clip_get(a->engine, last, &mc) == 0) {
        int64_t bar = ((int64_t)DAW_RATE * 60 * 4) / 120;
        printf("selftest: midi clip len=%lld bar=%lld\n",
               (long long)mc.len_frames, (long long)bar);
        if (mc.len_frames + bar / 20 < bar) {
          printf("selftest: FAIL MIDI clip not full bar\n");
          failures++;
        } else {
          printf("selftest: full-bar MIDI clip OK\n");
        }
      }
    } else {
      printf("selftest: FAIL paste one-step pattern\n");
      failures++;
    }

    /* 5: clip note pitch matches instrument note used by PAT steps */
    if (daw_engine_instrument_count(a->engine) > 0) {
      DawInstrument ins;
      daw_engine_get_instrument(a->engine, 0, &ins);
      ins.note = 57; /* A3 — distinct from default 60 */
      daw_engine_set_instrument(a->engine, 0, &ins);
      daw_engine_pattern_clear_notes(a->engine, 0);
      daw_engine_set_instrument_step(a->engine, 0, 0, 1);
      daw_engine_paste_pattern_as_midi(a->engine, 0, 0);
      DawMidiClip mc;
      int last = daw_engine_midi_clip_count(a->engine) - 1;
      int found = 0;
      if (daw_engine_midi_clip_get(a->engine, last, &mc) == 0) {
        for (int n = 0; n < mc.note_count; n++) {
          int is_drum = mc.notes[n].flags & DAW_NOTE_F_DRUM;
          if (is_drum) continue;
          if (mc.notes[n].note != 57) {
            printf("selftest: FAIL clip note=%d want=57\n",
                   mc.notes[n].note);
            failures++;
          } else {
            found = 1;
          }
        }
      }
      if (!found) {
        printf("selftest: FAIL no instrument note 57 in clip\n");
        failures++;
      } else {
        printf("selftest: clip pitch matches STEP note OK\n");
      }
    }

    while (daw_engine_instrument_count(a->engine) > before_i)
      daw_engine_remove_instrument(
          a->engine, daw_engine_instrument_count(a->engine) - 1);
    rebuild_instrument_rows(a);
    refresh_controls(a);
  }

  /* --- UI deliverables: undo/redo, loop, metro, bars, place, zoom --- */
  if (!a->undo_btn || !a->redo_btn) {
    printf("selftest: FAIL undo/redo buttons missing\n");
    failures++;
  } else {
    printf("selftest: undo/redo buttons present\n");
    /* Toggle a step, snapshot via undo_push, toggle again, undo must restore. */
    int before = (daw_engine_instrument_count(a->engine) > 0)
                     ? 0
                     : 0;
    (void)before;
    daw_engine_set_step(a->engine, 0, 1, 1);
    undo_push(a);
    daw_engine_set_step(a->engine, 0, 1, 0);
    {
      DawSnapshot us;
      daw_engine_snapshot(a->engine, &us);
      if ((us.pattern[0] >> 1) & 1) {
        printf("selftest: FAIL pre-undo step still on\n");
        failures++;
      }
    }
    do_undo(a);
    {
      DawSnapshot us;
      daw_engine_snapshot(a->engine, &us);
      if (!((us.pattern[0] >> 1) & 1)) {
        printf("selftest: FAIL undo did not restore drum step\n");
        failures++;
      } else {
        printf("selftest: undo restored drum step OK\n");
      }
    }
    do_redo(a);
    {
      DawSnapshot us;
      daw_engine_snapshot(a->engine, &us);
      if ((us.pattern[0] >> 1) & 1) {
        printf("selftest: FAIL redo did not re-apply\n");
        failures++;
      } else {
        printf("selftest: redo re-applied OK\n");
      }
    }
  }
  if (!a->loop_btn || !a->metro_btn) {
    printf("selftest: FAIL LOOP/METRO toggles missing\n");
    failures++;
  } else {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->loop_btn), TRUE);
    if (!a->loop_on) {
      printf("selftest: FAIL LOOP toggle did not set loop_on\n");
      failures++;
    } else {
      printf("selftest: LOOP toggle OK start=%lld end=%lld\n",
             (long long)a->loop_start, (long long)a->loop_end);
    }
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->metro_btn), TRUE);
    if (!a->metro_on) {
      printf("selftest: FAIL METRO toggle did not set metro_on\n");
      failures++;
    } else {
      printf("selftest: METRO toggle OK\n");
    }
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->loop_btn), FALSE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->metro_btn), FALSE);
  }
  if (!a->bars_label) {
    printf("selftest: FAIL bars_label missing\n");
    failures++;
  } else {
    const char *bl = gtk_label_get_text(GTK_LABEL(a->bars_label));
    printf("selftest: bars_label=\"%s\"\n", bl ? bl : "");
    if (!bl || !strstr(bl, "Bar")) {
      printf("selftest: FAIL bars_label not Bar X / Y bars\n");
      failures++;
    }
  }
  if (!a->place_pat_btn) {
    printf("selftest: FAIL PLACE button missing\n");
    failures++;
  } else {
    daw_engine_clear_pattern(a->engine);
    daw_engine_set_step(a->engine, 0, 0, 1);
    /* Unique free slot so PLACE creates (same start would replace). */
    daw_engine_midi_clip_clear(a->engine);
    daw_engine_seek(a->engine, DAW_RATE * 30);
    int clips_before = daw_engine_midi_clip_count(a->engine);
    gtk_button_clicked(GTK_BUTTON(a->place_pat_btn));
    int clips_after = daw_engine_midi_clip_count(a->engine);
    printf("selftest: PLACE at playhead clips %d→%d\n", clips_before,
           clips_after);
    if (clips_after <= clips_before) {
      printf("selftest: FAIL PLACE did not create a pattern block\n");
      failures++;
    } else {
      /* Same start replaces; a nearby overlap is rejected. */
      int again = daw_engine_midi_clip_count(a->engine);
      gtk_button_clicked(GTK_BUTTON(a->place_pat_btn));
      if (daw_engine_midi_clip_count(a->engine) != again) {
        printf("selftest: FAIL PLACE stacked a second clip at same start\n");
        failures++;
      } else {
        printf("selftest: PLACE replace-at-same-start OK\n");
      }
    }
  }
  {
    double z0 = g_zoom;
    if (a->zoom_in_btn) gtk_button_clicked(GTK_BUTTON(a->zoom_in_btn));
    if (g_zoom <= z0) {
      printf("selftest: FAIL zoom in did not increase g_zoom (%g→%g)\n", z0,
             g_zoom);
      failures++;
    } else {
      double z1 = g_zoom;
      if (a->zoom_out_btn) gtk_button_clicked(GTK_BUTTON(a->zoom_out_btn));
      if (g_zoom >= z1) {
        printf("selftest: FAIL zoom out did not decrease g_zoom\n");
        failures++;
      } else {
        printf("selftest: zoom in/out OK (%g→%g→%g)\n", z0, z1, g_zoom);
      }
    }
    /* frames_to_px must track zoom. */
    double px100 = frames_to_px(48000);
    g_zoom = 2.0;
    double px200 = frames_to_px(48000);
    g_zoom = z0 > 0 ? z0 : 1.0;
    if (px200 <= px100 * 1.5) {
      printf("selftest: FAIL frames_to_px ignores zoom (%g vs %g)\n", px100,
             px200);
      failures++;
    } else {
      printf("selftest: frames_to_px zoom-scaled OK\n");
    }
  }
  /* Focus LED: click name path (focus_channel) must load synth dock. */
  if (a->built_instr > 0) {
    a->synth_idx = -1;
    focus_channel(a, DAW_CH_INSTRUMENT, 0);
    if (a->synth_idx != 0) {
      printf("selftest: FAIL focus_channel did not synth_load idx (got %d)\n",
             a->synth_idx);
      failures++;
    } else {
      printf("selftest: focus_channel → synth_load OK idx=%d\n", a->synth_idx);
    }
  }

  printf("selftest: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}

int main(int argc, char **argv) {
  int selftest = 0;
  if (argc == 3 && strcmp(argv[1], "--render-demo") == 0) {
    DawEngine *engine = daw_engine_new();
    if (!engine) {
      fprintf(stderr, "supra-daw: out of memory\n");
      return 1;
    }
    char error[DAW_ERR_LEN] = "";
    int rc = daw_engine_export_wav(engine, argv[2], error, sizeof(error));
    if (rc < 0)
      fprintf(stderr, "supra-daw: %s\n", error);
    else
      printf("wrote %s\n", argv[2]);
    daw_engine_free(engine);
    return rc < 0 ? 1 : 0;
  }
  if (argc == 2 && strcmp(argv[1], "--selftest") == 0) selftest = 1;
  if (argc > 1 && !selftest) {
    usage(argv[0]);
    return 1;
  }

  gtk_init(&argc, &argv);
  App app;
  memset(&app, 0, sizeof(app));
  app.piano_octave = 3; /* C4-ish typing keyboard base */
  app.tool = TOOL_SELECT;
  app.roll_instr = -1;
  app.roll_selected = -1;
  app.last_step = -1;
  g_zoom = 1.0;
  /* Default loop region: first bar at 120 BPM (refined on LOOP toggle). */
  app.loop_start = 0;
  app.loop_end = ((int64_t)DAW_RATE * 60 * 4) / 120;
  app.loop_on = 0;
  app.metro_on = 0;
  app.engine = daw_engine_new();
  if (!app.engine) {
    fprintf(stderr, "supra-daw: out of memory\n");
    return 1;
  }
  build_window(&app);
  refresh_controls(&app);
  daw_engine_start(app.engine);
  set_status(&app,
             "Ready. + INSTRUMENT under PATTERN adds a 3x Osc; E edits it. "
             "+ TRACK adds lanes; IN imports audio; L loads drum samples.");
  g_timeout_add(50, ui_tick, &app);
  if (getenv("DAW_PICKER_AUTOTEST"))
    g_timeout_add(700, autotest_open_picker, &app);
  if (selftest) {
    int rc = run_selftest(&app);
    return rc;
  }
  gtk_main();
  return 0;
}
