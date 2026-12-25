#ifndef UI_H
#define UI_H

#include <stdint.h>

/* Cross-platform terminal helpers, phase portrait, status row, and
   help overlay for live-mode stretto. All terminal output goes
   through ANSI escapes; raw mode enables those on Windows via
   ENABLE_VIRTUAL_TERMINAL_PROCESSING. */

/* --- terminal primitives --- */

int  ui_term_get_size(unsigned int *w, unsigned int *h);
int  ui_term_read_key(char *out);
void ui_term_raw_mode(void);
void ui_term_restore_mode(void);

#ifndef _WIN32
/* Install SIGINT / SIGTERM / SIGHUP / SIGQUIT handlers that restore
   the terminal (async-signal-safe restore) and re-raise so the
   process still dies by the signal. Linux live mode only; Windows
   delivers Ctrl-C as keystroke 0x03 through the 'q' path instead. */
void ui_install_signal_handlers(void);
#endif

/* --- one-frame render --- */

/* Draw the status panel or row plus the phase portrait of `buf`
   (interleaved L,R,L,R int16 samples), sent by ui_write_frame. Honors
   NO_COLOR (no-color.org): a present, non-empty NO_COLOR strips the
   SGR color sequences (the dots and functional cursor escapes are
   kept). With `late` set the frame is built, so filter, zoom and trails
   move on, but not written: the caller's audio queue is running dry. */
void ui_draw_portrait(int16_t *buf, uint32_t frames, int late);

/* Send one frame to stdout without holding up the audio. If a Linux
   terminal takes only part, the rest gets at most 8 ms in all and is
   then dropped. On Windows the console thread writes it, unless a newer
   frame replaces it first; buf must stay valid until then. Public for
   unit tests. */
void ui_write_frame(const char *buf, int len);

/* The same frame built into `out` (at least UI_FRAME_CAP bytes),
   without the write or the NO_COLOR strip; returns the byte length.
   utf8 picks braille over ASCII. tw and th must be at least 1.
   Filter, zoom and trails carry over between calls. Public for
   PTY-free unit tests. */
#define UI_FRAME_CAP (112u * 1024u)
int ui_build_frame(char *out, const int16_t *signal, uint32_t frames,
                   unsigned tw, unsigned th, int utf8);

/* Strip SGR (ESC [ ... m) sequences from buf in place; returns the
   new length. Functional escapes are kept. Public for unit tests. */
int ui_strip_sgr(char *buf, int len);

/* Status builders (074). Each writes erase-line-prefixed, CRLF-
   terminated line(s) into buf, clamped to tw-1 VISIBLE columns
   (SGR bytes don't count), and returns the byte length. The 5-line
   full-word panel renders when the terminal has >= 20 rows; the
   compact single row is the small-terminal fallback. tw must be
   >= 1 (tw == 0 disables clamping; unreachable from real callers -
   ui_term_get_size and ui_draw_portrait guarantee 80-col
   defaults). Public for PTY-free unit tests (the ui_strip_sgr
   precedent). */
int ui_build_status_panel(char *buf, unsigned tw);
int ui_build_status_row(char *buf, unsigned tw);

/* Help overlay builder (074, exported 076): one row per PARAM_FLAGS
   entry with the live key, flag name, CURRENT value, and range,
   plus hardcoded SPACE/?/q footer lines. Colorless by contract (the
   only escapes are the leading cursor-home + clear, which
   ui_strip_sgr keeps) - no second NO_COLOR strip site. Writes into
   buf (ui_show_help passes a 4 KB buffer; worst case is ~1.2 KB)
   and returns the byte length. Public for PTY-free unit tests. */
int ui_build_help_overlay(char *buf);

/* Live value of PARAM_FLAGS[k] (named params return the index; map
   via ui_scale_name / ui_filter_mode_name). Single source for the
   help overlay AND keys.c's resume-line builder (077) - includes
   the canonical bar-ms expression. */
unsigned ui_param_current(int k);

/* --- help overlay --- */

void ui_show_help(void);
void ui_clear_screen(void);
int  ui_help_visible(void);
void ui_set_help_visible(int visible);

/* --- no-ui flag (set from main() based on --no-ui argv) --- */

void ui_set_no_ui(int flag);
int  ui_get_no_ui(void);

/* --- preset capture: parameter identity + resume line --- */

/* One id per user-tunable parameter, shared by main.c (CLI flags)
   and keys.c (live keys) for dirty-bit marking and by the resume-
   line builder. */
enum {
    UI_PARAM_SCALE = 0,
    UI_PARAM_BAR_MS,
    UI_PARAM_GATE,
    UI_PARAM_MOD_DEPTH,
    UI_PARAM_CUTOFF,
    UI_PARAM_RESONANCE,
    UI_PARAM_LFO_DEPTH,
    UI_PARAM_FILTER_MODE,
    UI_PARAM_REVERB,
    UI_PARAM_DELAY,
    UI_PARAM_FEEDBACK,
    UI_PARAM_COMP_THRESHOLD,
    UI_PARAM_SWING,          /* 069: first flag-only param (no live key) */
    UI_PARAM_COUNT
};

/* Preset-capture flag table (specs/004-preset-capture): one row per
   initial-state flag, indexed by its UI_PARAM_* id. Ranges mirror the
   engine setters' clamps exactly. `named`: 1 = scale names, 2 =
   filter-mode names (numeric always accepted too). Defined in ui.c
   (NOT main.c): every unit-test binary links ui.o without main.o, and
   the help overlay reads names/ranges from this table. */
typedef struct {
    const char *name;
    void (*set)(int);
    int16_t min, max;   /* widest range is --comp-threshold's 30000 */
    uint8_t named;
} ParamFlag;            /* packed 32 B -> 24 B/row (077); the range
                           compare in main.c promotes to long */

extern const ParamFlag PARAM_FLAGS[UI_PARAM_COUNT];

/* Version string for the status panel. main() passes STRETTO_VERSION
   once at startup; ui.c never includes version.h so only main.o
   rebuilds when the version changes (version.h is deliberately out of
   the Makefile's $(HEADERS)). Defaults to "" until set. */
void ui_set_version(const char *v);

/* Dirty bits track parameters the USER explicitly set (CLI flag or
   live key) - never internal mutate() drift, which --seed already
   reproduces from bar 0. Marked at the user-action call sites, not
   inside the shared adjust_* functions (voice_mutate_filter calls
   those). */
void ui_mark_param_set(int param);
int  ui_param_is_set(int param);

/* Canonical flag-value names, single source for main.c's parser and
   keys.c's resume-line builder. */
const char *ui_scale_name(int idx);        /* 0..5 */
const char *ui_filter_mode_name(int idx);  /* 0..3 */

/* Resume line ("resume with: --seed N ..."). Double-buffered so the
   POSIX signal handler can write() a consistent snapshot even if a
   signal lands mid-rebuild. Stored with a trailing newline;
   ui_get_resume_line returns "" until the first set. */
void        ui_set_resume_line(const char *line);
const char *ui_get_resume_line(void);

#endif
