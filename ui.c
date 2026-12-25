#include "ui.h"
#include "voice.h"
#include "gen.h"
#include "effects.h"
#include "config.h"   /* SAMPLE_RATE for the ms/bar readout */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>   /* sig_atomic_t for the resume-line double buffer */

#ifndef _WIN32
#include <unistd.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <termios.h>
#define TIOCGWINSZ_VAL 0x5413
static struct termios saved_termios;
static struct termios raw_termios;   /* the raw state we applied; replayed
                                        by the SIGTSTP handler's resume path */
static int saved_fcntl_flags = 0;
static int saved_out_flags = 0;      /* stdout, if opened separately */
static int termios_saved = 0;
#else
#include <windows.h>
#include <conio.h>
#include <io.h>
#define write _write
static DWORD g_old_in_mode  = 0;
static DWORD g_old_out_mode = 0;
static HANDLE g_hin  = NULL;
static HANDLE g_hout = NULL;
static int win_term_saved = 0;
static int win_raw_started = 0;      /* restore_lock can be used */
static CRITICAL_SECTION restore_lock;
static UINT g_old_cp = 0;
static int win_utf8 = 0;
#endif

static int help_visible = 0;
static int no_ui_flag   = 0;

/* Version string shown in the status panel. "" (not NULL) until
   main() calls the setter: unit-test binaries link ui.o without
   main.o and must be able to build the panel without crashing.
   ui.c deliberately does NOT include version.h - the Makefile keeps
   version.h out of $(HEADERS) so only main.o rebuilds per version
   bump. */
static const char *version_str = "";

void ui_set_version(const char *v) { version_str = v ? v : ""; }

/* Preset-capture flag table (specs/004-preset-capture): one row per
   initial-state flag, indexed by its UI_PARAM_* id. Ranges mirror the
   engine setters' clamps exactly; out-of-range values are usage
   errors rather than silent clamps. `named`: 1 = scale names, 2 =
   filter-mode names (numeric always accepted too). Setters consume
   no PRNG draws, so output stays a pure function of (seed, flags).
   Lives HERE, not in main.c: unit-test binaries link ui.o without
   main.o, and the help overlay reads names/ranges from this table. */
static void set_mod_depth_i(int v) { voice_set_mod_depth((uint16_t)v); }

const ParamFlag PARAM_FLAGS[UI_PARAM_COUNT] = {
    /* [UI_PARAM_SCALE]          */ { "--scale",         gen_set_scale,              0,    5,     1 },
    /* [UI_PARAM_BAR_MS]         */ { "--bar-ms",        gen_set_bar_ms,             760,  7600,  0 },
    /* [UI_PARAM_GATE]           */ { "--gate",          gen_set_gate,               32,   255,   0 },
    /* [UI_PARAM_MOD_DEPTH]      */ { "--mod-depth",     set_mod_depth_i,            100,  8000,  0 },
    /* [UI_PARAM_CUTOFF]         */ { "--cutoff",        voice_set_cutoff,           30,   180,   0 },
    /* [UI_PARAM_RESONANCE]      */ { "--resonance",     voice_set_resonance,        0,    180,   0 },
    /* [UI_PARAM_LFO_DEPTH]      */ { "--lfo-depth",     voice_set_lfo_filter_depth, 0,    255,   0 },
    /* [UI_PARAM_FILTER_MODE]    */ { "--filter-mode",   voice_set_filter_mode,      0,    3,     2 },
    /* [UI_PARAM_REVERB]         */ { "--reverb",        reverb_set_wet,             0,    256,   0 },
    /* [UI_PARAM_DELAY]          */ { "--delay",         delay_set_wet,              0,    256,   0 },
    /* [UI_PARAM_FEEDBACK]       */ { "--feedback",      delay_set_feedback,         0,    200,   0 },
    /* [UI_PARAM_COMP_THRESHOLD] */ { "--comp-threshold", compressor_set_threshold,   8000, 30000, 0 },
    /* [UI_PARAM_SWING]          */ { "--swing",         gen_set_swing,              0,    100,   0 },
};

/* no-color.org: a NO_COLOR environment variable that is present AND
   non-empty disables default color output. Cached once - the spec is
   about launch environment, not live toggling. */
static int no_color_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("NO_COLOR");
        cached = (v != NULL && v[0] != '\0');
    }
    return cached;
}

/* --- help overlay (v2, 074) + clear --- */

static void term_text(const char *buf, int len);

void ui_show_help(void) {
    if (no_ui_flag) return;
    /* Built on demand into BSS (zero file bytes; the old static
       HELP_TEXT rodata card is gone). Written once per ? toggle, so
       values are live as of that keypress; the MIDI drain keeps
       running while help is up (only portrait DRAWING pauses), so a
       CC-changed value goes stale until the next open - accepted. */
    static char hb[4096];
    int n = 0;
    /* The overlay has no colour of its own, and a dropped frame can
       have left one set. */
    if (!no_color_enabled()) {
        memcpy(hb, "\x1b[0m", 4);
        n = 4;
    }
    n += ui_build_help_overlay(hb + n);
    term_text(hb, n);
}

void ui_clear_screen(void) {
    if (no_ui_flag) return;
    term_text("\x1b[H\x1b[2J", 7);
}

int  ui_help_visible(void)            { return help_visible; }
void ui_set_help_visible(int visible) { help_visible = visible; }

void ui_set_no_ui(int flag) { no_ui_flag = flag; }
int  ui_get_no_ui(void)     { return no_ui_flag; }

/* --- preset capture: dirty bits + resume line ------------------ */

/* Which parameters the USER explicitly set (CLI flag or live key).
   Internal mutate() drift is deliberately never marked: --seed alone
   reproduces all drift from bar 0, and printing drifted values would
   seed the recalled run with them as INITIAL values and diverge at
   the first mutation. */
static uint16_t param_set_mask = 0;

void ui_mark_param_set(int param) {
    if (param >= 0 && param < UI_PARAM_COUNT)
        param_set_mask |= (uint16_t)(1u << param);
}

int ui_param_is_set(int param) {
    if (param < 0 || param >= UI_PARAM_COUNT) return 0;
    return (param_set_mask >> param) & 1u;
}

static const char SCALE_NAMES[6][11] = {
    "dorian", "lydian", "phrygian", "locrian", "harmminor", "mixolydian"
};
static const char FILTER_MODE_NAMES[4][6] = { "lp", "hp", "bp", "notch" };

const char *ui_scale_name(int idx) {
    return SCALE_NAMES[(idx >= 0 && idx < 6) ? idx : 0];
}
const char *ui_filter_mode_name(int idx) {
    return FILTER_MODE_NAMES[idx & 3];
}

/* Double buffer: writers fill the inactive half, record its length
   (plain int - the line can exceed sig_atomic_t's guaranteed 127
   range), then flip the index LAST. The signal handler reads the
   index once and write()s that half, so a signal landing mid-rebuild
   still sees a complete previous snapshot. Buffers are BSS-zero, so
   ui_get_resume_line returns "" until the first set. Worst-case line
   is ~233 bytes (all 13 params + max-width values); 320 leaves
   margin. */
static char resume_buf[2][320];
static int  resume_len[2] = { 0, 0 };
static volatile sig_atomic_t resume_idx = 0;

void ui_set_resume_line(const char *line) {
    int next = 1 - (int)__atomic_load_n(&resume_idx, __ATOMIC_ACQUIRE);
    int n = 0;
    while (line[n] != '\0' && n < (int)sizeof(resume_buf[0]) - 2) {
        resume_buf[next][n] = line[n];
        n++;
    }
    resume_buf[next][n++] = '\n';
    resume_buf[next][n]   = '\0';
    resume_len[next] = n;
    /* Release-store the flip: `volatile sig_atomic_t` alone only
       covers a signal delivered to the SAME thread. Fatal signals can
       be delivered to any thread (e.g. pulse's mainloop thread), and
       without release/acquire that thread could observe the new index
       before the buffer bytes (same pattern as audio_midi.c's ring
       head). */
    __atomic_store_n(&resume_idx, (sig_atomic_t)next, __ATOMIC_RELEASE);
}

const char *ui_get_resume_line(void) {
    return resume_buf[__atomic_load_n(&resume_idx, __ATOMIC_ACQUIRE)];
}

/* Colour reset, show cursor. A dropped frame can leave a colour set.
   With NO_COLOR the 4-byte reset is skipped; raw mode decides, because
   getenv is not async-signal-safe. */
static const char RESTORE_SEQ[] = "\x1b[0m\x1b[?25h\n";
static int restore_skip = 0;

/* --- platform-specific terminal primitives --- */

#ifndef _WIN32

int ui_term_get_size(unsigned int *w, unsigned int *h) {
    unsigned short ws[4] = { 24, 80, 0, 0 };
    if (ioctl(1, TIOCGWINSZ_VAL, ws) < 0) return 0;
    if (ws[0]) *h = ws[0];
    if (ws[1]) *w = ws[1];
    return 1;
}

static int text_waiting(void);

int ui_term_read_key(char *out) {
    /* Without raw mode this read would wait for a whole line, and the
       sound would wait with it. */
    if (no_ui_flag) return 0;
    (void)text_waiting();       /* no frames are drawn while help is up */
    return (read(0, out, 1) == 1) ? 1 : 0;
}

/* The help overlay or the clear that takes it away. Nothing repaints
   either, so on a full terminal the rest stays here and goes out bit by
   bit: every pass of the audio loop tries once and never waits. Newer
   text replaces older; both start at the top of a cleared screen. */
static const char *text_buf = "";
static int text_len = 0;
static int text_off = 0;
static volatile sig_atomic_t text_restart = 0;  /* back from Ctrl-Z */

static int text_waiting(void) {
    if (text_restart) {
        text_restart = 0;
        text_off = 0;
    }
    while (text_off < text_len) {
        int w = (int)write(1, text_buf + text_off,
                           (size_t)(text_len - text_off));
        if (w > 0) text_off += w;
        else if (w < 0 && errno == EAGAIN) return 1;
        else if (w == 0 || errno != EINTR) text_off = text_len;
    }
    return 0;
}

/* buf must stay as it is until the next call. */
static void term_text(const char *buf, int len) {
    text_buf = buf;
    text_len = len;
    text_off = 0;
    (void)text_waiting();
}

/* One exit path for the four raw-mode syscall failures: each inline
   fprintf+exit pair costs ~30 B of call setup, and code that crosses
   a 4 KB text-segment page costs the full page (Principle I). */
static void die_sys(const char *what) {
    fprintf(stderr, "%s: %s\n", what, strerror(errno));
    exit(1);
}

void ui_term_raw_mode(void) {
    /* Not a TTY on either end (stdin redirected: no keys to read;
       stdout redirected: the portrait escapes would be garbage in
       a file) -> degrade to headless --no-ui mode instead of dying.
       Exact parity with the Windows path below, where GetConsoleMode
       failure flips no_ui_flag. The old code exit(1)'d on the ENOTTY
       tcgetattr, so `./synth < /dev/null` could not run at all. */
    if (!isatty(0) || !isatty(1)) {
        fprintf(stderr,
            "stretto: stdin/stdout is not a terminal; running headless (--no-ui)\n");
        no_ui_flag = 1;
        return;
    }
    if (tcgetattr(0, &saved_termios) < 0) die_sys("tcgetattr");
    int flags = fcntl(0, F_GETFL, 0);
    int out_flags = fcntl(1, F_GETFL, 0);
    if (flags < 0 || out_flags < 0) die_sys("fcntl");
    /* Record BOTH saved states before flipping termios_saved: the
       signal handler restores termios AND fcntl flags whenever
       termios_saved is set, so setting it before saved_fcntl_flags
       was recorded let a signal in that window stomp stdin's flags
       with the BSS zero. Only then mutate the terminal. */
    restore_skip = no_color_enabled() ? 4 : 0;
    saved_fcntl_flags = flags;
    saved_out_flags = out_flags;
    termios_saved = 1;
    struct termios raw = saved_termios;
    raw.c_lflag &= ~(ICANON | ECHO);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    raw_termios = raw;   /* keep a copy for the SIGTSTP resume replay */
    if (tcsetattr(0, TCSANOW, &raw) < 0) die_sys("tcsetattr");
    if (fcntl(0, F_SETFL, flags | O_NONBLOCK) < 0 ||
        fcntl(1, F_SETFL, out_flags | O_NONBLOCK) < 0) die_sys("fcntl");
}

static void sig_term_restore(void);

void ui_term_restore_mode(void) {
    /* O_NONBLOCK lives on the open file description shared with the
       parent shell; without the F_SETFL inside sig_term_restore every
       live session handed the shell back a nonblocking stdin. */
    if (termios_saved) {
        /* Quitting closes the help: if its clear is still queued, wait
           for it. The sound has ended by now. */
        fcntl(1, F_SETFL, saved_out_flags);
        (void)text_waiting();
    }
    sig_term_restore();
    termios_saved = 0;
}

/* Restore the terminal from signal context, then die by the signal.
   atexit handlers do NOT run on signal death, so this handler is the
   only restore path for Ctrl-C / SIGTERM / SIGQUIT / SIGHUP during
   live mode. Everything called here is on the POSIX async-signal-safe
   list (tcsetattr, fcntl, write, raise). SA_RESETHAND restored the
   default disposition before this handler ran, so the re-raise
   terminates the process with an honest killed-by-signal wait status
   (130 / 143 / ...), and a second Ctrl-C hard-kills even if the
   restore itself were to wedge. */
/* Shared by the fatal-signal and SIGTSTP handlers; async-signal-safe
   (tcsetattr, fcntl, write). */
static void sig_term_restore(void) {
    if (termios_saved) {
        tcsetattr(0, TCSANOW, &saved_termios);
        fcntl(0, F_SETFL, saved_fcntl_flags);
        fcntl(1, F_SETFL, saved_out_flags);
        (void)!write(1, RESTORE_SEQ + restore_skip,
                     sizeof RESTORE_SEQ - 1 - (size_t)restore_skip);
    }
}

static void sig_restore_and_reraise(int sig) {
    sig_term_restore();
    /* Resume line: UNCONDITIONAL (outside the termios_saved guard) -
       headless --no-ui sessions never enter raw mode but are a
       primary capture target. Single acquire-load of the index; the
       double buffer guarantees a complete snapshot; write() is
       async-signal-safe. */
    {
        int idx = (int)__atomic_load_n(&resume_idx, __ATOMIC_ACQUIRE);
        if (resume_len[idx] > 0)
            (void)!write(2, resume_buf[idx], (size_t)resume_len[idx]);
    }
    raise(sig);
}

/* SIGTSTP (Ctrl-Z): restore the terminal, honestly stop, and re-enter
   raw mode when resumed. The stop happens INSIDE the handler: the
   default disposition is restored, SIGTSTP is unblocked (it is
   blocked during its own delivery), and raise() stops the process on
   the spot - so when `fg` sends SIGCONT, execution resumes right
   after raise() and the lines below re-arm the handler and replay the
   saved raw termios + O_NONBLOCK. Everything used here is on the
   POSIX.1-2008 async-signal-safe list (tcsetattr, fcntl, write,
   signal, sigprocmask, raise; sigemptyset/sigaddset are pure local
   bit ops). signal() rather than sigaction keeps the handler and
   install code small - Principle I pays per byte here (this handler
   sat exactly on a 4 KB text-segment page cliff).

   `bg` caveat (standard TUI behavior, same as less/vim): resuming in
   the background makes the re-entry tcsetattr raise SIGTTOU, which
   stops the process again until it is foregrounded. */
static void sig_suspend_and_resume(int sig) {
    (void)sig;
    sig_term_restore();
    signal(SIGTSTP, SIG_DFL);
    sigset_t tstp;
    sigemptyset(&tstp);
    sigaddset(&tstp, SIGTSTP);
    sigprocmask(SIG_UNBLOCK, &tstp, NULL);
    raise(SIGTSTP);
    /* ---- stopped here; SIGCONT (fg) resumes below ---- */
    signal(SIGTSTP, sig_suspend_and_resume);
    if (termios_saved) {
        tcsetattr(0, TCSANOW, &raw_termios);
        fcntl(0, F_SETFL, saved_fcntl_flags | O_NONBLOCK);
        fcntl(1, F_SETFL, saved_out_flags | O_NONBLOCK);
    }
    /* Frames repaint themselves; the help overlay or its clear is sent
       again from the start, over what the shell wrote. The kernel
       re-blocks SIGTSTP on handler return per the entry mask. */
    text_restart = 1;
}

void ui_install_signal_handlers(void) {
    static const int fatal[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT };
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sig_restore_and_reraise;
    sa.sa_flags = SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    for (unsigned i = 0; i < sizeof(fatal) / sizeof(fatal[0]); i++)
        sigaction(fatal[i], &sa, NULL);
    signal(SIGTSTP, sig_suspend_and_resume);
}

/* Braille needs a UTF-8 terminal: the first non-empty locale variable
   decides, in the order setlocale() reads them. */
static int term_utf8(void) {
    static const char *const names[3] = { "LC_ALL", "LC_CTYPE", "LANG" };
    for (int i = 0; i < 3; i++) {
        const char *v = getenv(names[i]);
        if (v && v[0])
            return strstr(v, "UTF-8") || strstr(v, "utf-8") ||
                   strstr(v, "UTF8") || strstr(v, "utf8");
    }
    return 0;
}

#else  /* _WIN32 */

static int con_get_size(unsigned int *w, unsigned int *h) {
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (!GetConsoleScreenBufferInfo(g_hout ? g_hout : GetStdHandle(STD_OUTPUT_HANDLE), &csbi))
        return 0;
    *w = (unsigned int)(csbi.srWindow.Right  - csbi.srWindow.Left + 1);
    *h = (unsigned int)(csbi.srWindow.Bottom - csbi.srWindow.Top  + 1);
    if (*w == 0) *w = 80;
    if (*h == 0) *h = 24;
    return 1;
}

static int con_read_key(char *out) {
    if (_kbhit()) {
        int ch = _getch();
        if (ch == 0 || ch == 0xE0) {
            /* Extended-key prefix (arrows, F-keys): the scancode
               follows as a second byte - swallow it, or right-arrow's
               'M' would bump the LFO depth etc. (082, the Windows
               twin of keys.c's CSI filter). */
            if (_kbhit()) (void)_getch();
            return 0;
        }
        if (ch == 3) {                  /* Ctrl-C arrives as 0x03 in raw mode */
            *out = 'q';
            return 1;
        }
        *out = (char)ch;
        return 1;
    }
    return 0;
}

static void con_write(const char *buf, int len) {
    while (len > 0) {
        int w = write(1, buf, (unsigned)len);
        if (w <= 0) return;
        buf += w;
        len -= w;
    }
}

/* The console thread. Any console call, a key check included, waits
   while the window repaints or the user selects text, and that can
   outlast the ~85 ms of queued audio. So in raw mode only this thread
   touches the console; the audio loop posts to it and never waits.
   con_lock guards everything below and is never held during a console
   call. */
static CRITICAL_SECTION con_lock;
static HANDLE con_thread = NULL;
static HANDLE con_wake   = NULL;
static int con_stop = 0;
static const char *con_frame = NULL;    /* waiting to be written */
static int con_frame_len = 0;
static const char *con_sending = NULL;  /* being written */
static char con_text[4096];             /* help or clear, not yet written */
static int con_text_len = 0;
static char con_keys[16];
static unsigned con_nkeys = 0;
static unsigned int con_w = 80, con_h = 24;

static DWORD WINAPI con_main(LPVOID arg) {
    static char text[sizeof con_text];
    (void)arg;
    for (;;) {
        WaitForSingleObject(con_wake, 10);      /* or poll the keys */
        unsigned int w = 80, h = 24;
        int sized = con_get_size(&w, &h), got = 0;
        char keys[4];
        while (got < 4 && con_read_key(&keys[got])) got++;

        EnterCriticalSection(&con_lock);
        int stop = con_stop;
        if (sized) { con_w = w; con_h = h; }
        for (int i = 0; i < got && con_nkeys < sizeof con_keys; i++)
            con_keys[con_nkeys++] = keys[i];
        int n = con_text_len;
        memcpy(text, con_text, (size_t)n);
        con_text_len = 0;
        const char *frame = con_frame;
        int frame_len = con_frame_len;
        con_sending = frame;
        con_frame = NULL;
        LeaveCriticalSection(&con_lock);
        if (stop) return 0;

        /* Text first: posting it drops any older waiting frame. */
        con_write(text, n);
        if (frame) {
            con_write(frame, frame_len);
            EnterCriticalSection(&con_lock);
            con_sending = NULL;
            LeaveCriticalSection(&con_lock);
        }
    }
}

int ui_term_get_size(unsigned int *w, unsigned int *h) {
    if (!con_thread) return con_get_size(w, h);
    EnterCriticalSection(&con_lock);
    *w = con_w;
    *h = con_h;
    LeaveCriticalSection(&con_lock);
    return 1;
}

int ui_term_read_key(char *out) {
    if (!con_thread) return con_read_key(out);
    int got = 0;
    EnterCriticalSection(&con_lock);
    if (con_nkeys > 0) {
        *out = con_keys[0];
        memmove(con_keys, con_keys + 1, --con_nkeys);
        got = 1;
    }
    LeaveCriticalSection(&con_lock);
    return got;
}

/* The console thread sends all of it, before any later frame. */
static int text_waiting(void) { return 0; }

static void term_text(const char *buf, int len) {
    if (!con_thread) { con_write(buf, len); return; }
    EnterCriticalSection(&con_lock);
    con_frame = NULL;
    memcpy(con_text, buf, (size_t)len);
    con_text_len = len;
    LeaveCriticalSection(&con_lock);
    SetEvent(con_wake);
}

/* Ctrl+Break and closing the window end the process without atexit.
   (Ctrl-C is a key in raw mode.) */
static BOOL WINAPI con_ctrl(DWORD type) {
    (void)type;
    ui_term_restore_mode();
    return FALSE;                   /* go on to the default: exit */
}

void ui_term_raw_mode(void) {
    g_hin  = GetStdHandle(STD_INPUT_HANDLE);
    g_hout = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!GetConsoleMode(g_hin, &g_old_in_mode) ||
        !GetConsoleMode(g_hout, &g_old_out_mode)) {
        /* Redirected stdin/stdout -> headless, same as the POSIX
           isatty degrade above. */
        fprintf(stderr,
            "stretto: stdin/stdout is not a terminal; running headless (--no-ui)\n");
        no_ui_flag = 1;
        return;
    }
    restore_skip = no_color_enabled() ? 4 : 0;
    InitializeCriticalSection(&restore_lock);
    win_raw_started = 1;
    win_term_saved = 1;
    /* Code page 65001 for the braille; restore mode puts the old one
       back. */
    g_old_cp = GetConsoleOutputCP();
    win_utf8 = SetConsoleOutputCP(CP_UTF8) != 0;
    DWORD newin  = g_old_in_mode & ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT
                                   | ENABLE_PROCESSED_INPUT);
    DWORD newout = g_old_out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
    SetConsoleMode(g_hin, newin);
    SetConsoleMode(g_hout, newout);
    /* Live output writes its own \r\n; in text mode the slowest 1% of
       frames took about twice as long to reach the classic console. */
    _setmode(1, _O_BINARY);

    (void)con_get_size(&con_w, &con_h);
    InitializeCriticalSection(&con_lock);
    con_wake = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (con_wake) con_thread = CreateThread(NULL, 0, con_main, NULL, 0, NULL);
    if (!con_thread) {
        ui_term_restore_mode();
        fprintf(stderr, "stretto: cannot start the console thread\n");
        exit(1);
    }
    SetConsoleCtrlHandler(con_ctrl, TRUE);
}

void ui_term_restore_mode(void) {
    /* q, Ctrl+Break and closing the window restore from different
       threads, and each ends the process afterwards. So the second one
       waits here until the first has finished, then finds nothing left
       to do. The holder waits only for the console thread, which never
       takes this lock. */
    if (!win_raw_started) return;
    EnterCriticalSection(&restore_lock);
    if (win_term_saved) {
        if (con_thread) {
            /* The handle stays set: anything still posted goes nowhere. */
            EnterCriticalSection(&con_lock);
            con_stop = 1;
            LeaveCriticalSection(&con_lock);
            SetEvent(con_wake);
            WaitForSingleObject(con_thread, INFINITE);
        }
        _setmode(1, _O_TEXT);
        (void)!write(1, RESTORE_SEQ + restore_skip,
                     sizeof RESTORE_SEQ - 1 - (size_t)restore_skip);
        SetConsoleMode(g_hin, g_old_in_mode);
        SetConsoleMode(g_hout, g_old_out_mode);
        if (win_utf8) SetConsoleOutputCP(g_old_cp);
        win_term_saved = 0;
    }
    LeaveCriticalSection(&restore_lock);
}

static int term_utf8(void) { return win_utf8; }

#endif

/* --- status row + phase portrait --- */

/* ANSI 16-color escapes; cheap 5 bytes each. Shared between the
   status row and panel builders. */
#define COL_RESET  "\x1b[0m"
#define COL_DIM    "\x1b[90m"
#define COL_BLUE   "\x1b[34m"
#define COL_CYAN   "\x1b[36m"
#define COL_GREEN  "\x1b[32m"
#define COL_YELLOW "\x1b[33m"
#define COL_MAG    "\x1b[35m"
#define COL_RED    "\x1b[31m"
#define COL_WHITE  "\x1b[97m"

/* Append an unsigned decimal value to buf, advancing *p. t must
   hold a full uint32 (10 digits): the panel prints the raw seed,
   which is clock-derived (~10 digits) in unseeded live runs - the
   old t[6] was a stack smash waiting for the first big value. */
static inline void append_num(char *buf, int *p, unsigned v) {
    char t[10]; int n = 0;
    do { t[n++] = '0' + (char)(v % 10); v /= 10; } while (v);
    while (n > 0) buf[(*p)++] = t[--n];
}

/* Append a NUL-terminated string to buf, advancing *p. */
static inline void append_str(char *buf, int *p, const char *s) {
    while (*s) buf[(*p)++] = *s++;
}

/* Clamp one status line (bytes [start, *p)) to `budget` VISIBLE
   columns: escape sequences count zero columns (each fused color
   literal carries ~5 invisible bytes - a byte-counted budget would
   truncate an 80-col line at visible column ~35), and on overflow
   the line is cut at the last space boundary, never mid-word or
   mid-escape. One post-pass instead of save/rollback bookkeeping at
   ~40 field call sites (each inline group cost ~25 B of -Os text;
   the sum busted the size budget). Only sees our own output, so any
   CSI run can be skipped uncounted (the sole non-SGR escape is the
   line-leading erase \x1b[2K). */
static void clamp_line(char *buf, int start, int *p, int budget) {
    int cols = 0, cut = -1;
    int i = start;
    while (i < *p) {
        if (buf[i] == '\x1b' && i + 1 < *p && buf[i + 1] == '[') {
            int e = i + 2;
            while (e < *p && !(buf[e] >= 0x40 && buf[e] <= 0x7e)) e++;
            i = e + 1;
            continue;
        }
        if (cols == budget) {
            *p = (cut >= 0) ? cut : i;
            return;
        }
        if (buf[i] == ' ') cut = i;
        cols++;
        i++;
    }
}

/* Shared name tables (row + panel + help overlay). */
static const char CHORD_NAMES[6][6] = { "triad", "7th", "sus4", "sus2", "inv1", "inv2" };
static const char FILTER_MODES_SHORT[4][3] = { "LP", "HP", "BP", "NO" };
static const char FULL_FILTER_NAMES[4][9] = { "lowpass", "highpass", "bandpass", "notch" };

/* Activity glyphs for voices [lo,hi) in role-band colors. Shared by
   the fallback row (full 0..N_VOICES span) and panel L5's per-role
   bands. */
static void append_voice_dots(char *buf, int *p, uint32_t mask,
                              int lo, int hi) {
    for (int i = lo; i < hi; i++) {
        const char *role_col =
            (i < 2) ? COL_RED :
            (i < 5) ? COL_GREEN :
            (i < 8) ? COL_BLUE :
                      COL_YELLOW;
        append_str(buf, p, role_col);
        buf[(*p)++] = (mask & (1u << i)) ? '*' : '.';
    }
}

/* Build one status row of synth state (small-terminal fallback).
   Field order is stable; consumers (README) reference field labels
   by name (M, S, V, G, R, D, deg, act, chord, Cr, Sec, Td, Mo, F, N,
   L, T, Lm, Sw). Emitted unclamped; the caller's clamp_line pass
   cuts to the terminal width - pre-074 the row wrapped below ~72
   columns, scrolling the screen every frame. */
static void build_status_row(char *buf, int *p) {
    uint32_t voice_mask = voice_pool_active_mask();

    append_str(buf, p, COL_CYAN "M:" COL_WHITE);
    append_num(buf, p, voice_get_mod_depth());

    append_str(buf, p, " " COL_YELLOW "S:" COL_WHITE);
    buf[(*p)++] = "DLPlHM"[gen_get_scale() % 6];

    append_str(buf, p, " " COL_MAG "V:");
    append_voice_dots(buf, p, voice_mask, 0, N_VOICES);

    append_str(buf, p, " " COL_CYAN "G:" COL_WHITE);
    append_num(buf, p, gen_get_gate());

    append_str(buf, p, " " COL_GREEN "R:" COL_WHITE);
    append_num(buf, p, reverb_get_wet());

    append_str(buf, p, " " COL_YELLOW "D:" COL_WHITE);
    append_num(buf, p, delay_get_wet());
    buf[(*p)++] = '/';
    append_num(buf, p, delay_get_feedback());

    append_str(buf, p, " " COL_MAG "deg:" COL_WHITE);
    append_num(buf, p, gen_get_degree());

    append_str(buf, p, " " COL_RED "act:");
    {
        uint8_t am = gen_get_active_mask();
        for (int i = 0; i < 7; i++) {
            if (am & (1u << i)) { append_str(buf, p, COL_RED); buf[(*p)++] = '#'; }
            else                { append_str(buf, p, COL_DIM); buf[(*p)++] = '.'; }
        }
    }

    append_str(buf, p, " " COL_WHITE "chord:");
    append_str(buf, p, CHORD_NAMES[gen_get_chord_pattern() % 6]);
    append_str(buf, p, " " COL_CYAN "Cr:" COL_WHITE);
    append_num(buf, p, gen_get_chord_root());
    append_str(buf, p, " " COL_CYAN "Sec:" COL_WHITE);
    append_str(buf, p, gen_get_section_name());
    append_str(buf, p, " " COL_YELLOW "Td:" COL_WHITE);
    append_num(buf, p, gen_get_tension());
    append_str(buf, p, " " COL_MAG "Mo:" COL_WHITE);
    buf[(*p)++] = gen_motif_replaying() ? 'r' : 'c';

    append_str(buf, p, " " COL_CYAN "F:" COL_WHITE);
    append_num(buf, p, voice_get_cutoff());
    append_str(buf, p, " " COL_YELLOW "N:" COL_WHITE);
    append_num(buf, p, voice_get_resonance());
    append_str(buf, p, " " COL_GREEN "L:" COL_WHITE);
    append_num(buf, p, voice_get_lfo_filter_depth());
    append_str(buf, p, " " COL_MAG "T:" COL_WHITE);
    append_str(buf, p, FILTER_MODES_SHORT[voice_get_filter_mode() & 3u]);
    append_str(buf, p, " " COL_GREEN "Lm:" COL_WHITE);
    append_num(buf, p, compressor_get_threshold());
    append_str(buf, p, " " COL_CYAN "Sw:" COL_WHITE);
    append_num(buf, p, gen_get_swing());
}

int ui_build_status_row(char *buf, unsigned tw) {
    int p = 0;
    append_str(buf, &p, "\x1b[2K");
    build_status_row(buf, &p);
    clamp_line(buf, 0, &p, (int)tw - 1);
    append_str(buf, &p, COL_RESET);
    buf[p++] = '\r'; buf[p++] = '\n';
    return p;
}

/* --- rich status panel (074) ------------------------------------
   Five full-word lines on terminals with PANEL_MIN_ROWS or more
   rows; the single row above is the small-terminal fallback. Rich
   layout: 5 lines + (th-6) portrait rows; fallback: 1 line + (th-2)
   rows - both total th-1, so screen usage is unchanged. */
#define PANEL_MIN_ROWS 20

static void panel_line1(char *buf, int *p) {
    append_str(buf, p, COL_CYAN "stretto" COL_WHITE);
    if (version_str[0]) {
        buf[(*p)++] = ' ';
        append_str(buf, p, version_str);
    }
    append_str(buf, p, " | " COL_CYAN "seed " COL_WHITE);
    append_num(buf, p, (unsigned)gen_get_seed_input());
    append_str(buf, p, " | " COL_CYAN "bar " COL_WHITE);
    append_num(buf, p, (unsigned)gen_get_bar());
    append_str(buf, p, " [");
    append_str(buf, p, gen_get_section_name());
    buf[(*p)++] = ']';
    append_str(buf, p, " | " COL_WHITE);
    /* Canonical bar-length readout; same expression as keys.c's
       resume-line --bar-ms value. */
    append_num(buf, p,
        (unsigned)((uint64_t)gen_get_step_samples() * 48000u / SAMPLE_RATE));
    append_str(buf, p, " ms/bar");
    append_str(buf, p, " | " COL_CYAN "swing " COL_WHITE);
    append_num(buf, p, gen_get_swing());
}

static void panel_line2(char *buf, int *p) {
    append_str(buf, p, COL_YELLOW "scale " COL_WHITE);
    append_str(buf, p, SCALE_NAMES[gen_get_scale() % 6]);
    append_str(buf, p, " | " COL_WHITE "chord ");
    append_str(buf, p, CHORD_NAMES[gen_get_chord_pattern() % 6]);
    append_str(buf, p, " on degree ");
    append_num(buf, p, gen_get_chord_root());
    append_str(buf, p, " | " COL_YELLOW "tension " COL_WHITE);
    append_num(buf, p, gen_get_tension());
    append_str(buf, p, " | " COL_MAG "motif " COL_WHITE);
    append_str(buf, p, gen_motif_replaying() ? "replaying" : "capturing");
}

static void panel_line3(char *buf, int *p) {
    append_str(buf, p, COL_CYAN "filter " COL_WHITE);
    append_str(buf, p, FULL_FILTER_NAMES[voice_get_filter_mode() & 3u]);
    append_str(buf, p, " | " COL_CYAN "cutoff " COL_WHITE);
    append_num(buf, p, voice_get_cutoff());
    append_str(buf, p, " | " COL_YELLOW "resonance " COL_WHITE);
    append_num(buf, p, voice_get_resonance());
    append_str(buf, p, " | " COL_GREEN "lfo " COL_WHITE);
    append_num(buf, p, voice_get_lfo_filter_depth());
}

static void panel_line4(char *buf, int *p) {
    append_str(buf, p, COL_GREEN "reverb " COL_WHITE);
    append_num(buf, p, reverb_get_wet());
    append_str(buf, p, " | " COL_YELLOW "delay " COL_WHITE);
    append_num(buf, p, delay_get_wet());
    buf[(*p)++] = '/';
    append_num(buf, p, delay_get_feedback());
    append_str(buf, p, " | " COL_GREEN "compressor " COL_WHITE);
    append_num(buf, p, compressor_get_threshold());
    append_str(buf, p, " | " COL_MAG "mod depth " COL_WHITE);
    append_num(buf, p, voice_get_mod_depth());
}

static void panel_line5(char *buf, int *p) {
    uint32_t mask = voice_pool_active_mask();
    append_str(buf, p, COL_WHITE "voices");
    append_str(buf, p, " " COL_RED "bass ");
    append_voice_dots(buf, p, mask, 0, 2);
    append_str(buf, p, " " COL_GREEN "chord ");
    append_voice_dots(buf, p, mask, 2, 5);
    append_str(buf, p, " " COL_BLUE "melody ");
    append_voice_dots(buf, p, mask, 5, 8);
    append_str(buf, p, " " COL_YELLOW "drums ");
    append_voice_dots(buf, p, mask, 8, N_VOICES);
}

int ui_build_status_panel(char *buf, unsigned tw) {
    static void (*const line_fns[5])(char *, int *) = {
        panel_line1, panel_line2, panel_line3, panel_line4, panel_line5
    };
    int p = 0;
    for (int i = 0; i < 5; i++) {
        int start = p;
        append_str(buf, &p, "\x1b[2K");
        line_fns[i](buf, &p);
        clamp_line(buf, start, &p, (int)tw - 1);
        append_str(buf, &p, COL_RESET);
        buf[p++] = '\r'; buf[p++] = '\n';
    }
    return p;
}

/* --- help overlay v2 (074): live parameter readout --------------
   One row per PARAM_FLAGS entry: live key, flag name, CURRENT value,
   range. Names and ranges come from PARAM_FLAGS (single source with
   the CLI parser); values from the same getters the resume line
   uses. Colorless by design - no second NO_COLOR strip site. */

/* Live-key labels per UI_PARAM_* id (ENUM order - gate is index 2,
   mod-depth 3, matching ui.h, NOT the old help card's ordering).
   "" = flag-only parameter (no live key). */
static const char PARAM_KEYS[UI_PARAM_COUNT][4] = {
    "s", "+/-", "g/G", "[/]", "c/C", "n/N", "m/M",
    "t", "r/R", "d/D", "f/F", "l/L", ""
};

/* Live value for PARAM_FLAGS[k]; named params return the index (map
   overlay maps it to a name). bar-ms uses the canonical expression
   from keys.c's resume-line builder. */
unsigned ui_param_current(int k) {
    switch (k) {
        case UI_PARAM_SCALE:          return gen_get_scale();
        case UI_PARAM_BAR_MS:
            return (unsigned)((uint64_t)gen_get_step_samples() * 48000u / SAMPLE_RATE);
        case UI_PARAM_GATE:           return gen_get_gate();
        case UI_PARAM_MOD_DEPTH:      return voice_get_mod_depth();
        case UI_PARAM_CUTOFF:         return voice_get_cutoff();
        case UI_PARAM_RESONANCE:      return voice_get_resonance();
        case UI_PARAM_LFO_DEPTH:      return voice_get_lfo_filter_depth();
        case UI_PARAM_FILTER_MODE:    return voice_get_filter_mode();
        case UI_PARAM_REVERB:         return reverb_get_wet();
        case UI_PARAM_DELAY:          return delay_get_wet();
        case UI_PARAM_FEEDBACK:       return delay_get_feedback();
        case UI_PARAM_COMP_THRESHOLD: return compressor_get_threshold();
        case UI_PARAM_SWING:          return gen_get_swing();
        default:                      return 0;
    }
}

/* Space-pad the current line (started at byte line_start) out to
   column col. */
static void pad_to(char *buf, int *p, int line_start, int col) {
    while (*p - line_start < col) buf[(*p)++] = ' ';
}

int ui_build_help_overlay(char *buf) {
    int p = 0;
    append_str(buf, &p,
        "\x1b[H\x1b[2J"
        "  stretto keys (live values)\r\n"
        "  ------------\r\n");
    for (int k = 0; k < UI_PARAM_COUNT; k++) {
        int ls = p;
        append_str(buf, &p, "  ");
        append_str(buf, &p, PARAM_KEYS[k][0] ? PARAM_KEYS[k] : "--");
        pad_to(buf, &p, ls, 9);
        append_str(buf, &p, PARAM_FLAGS[k].name + 2);   /* drop "--" */
        pad_to(buf, &p, ls, 26);
        if (PARAM_FLAGS[k].named == 1)
            append_str(buf, &p, ui_scale_name((int)ui_param_current(k)));
        else if (PARAM_FLAGS[k].named == 2)
            append_str(buf, &p, ui_filter_mode_name((int)ui_param_current(k)));
        else
            append_num(buf, &p, ui_param_current(k));
        pad_to(buf, &p, ls, 38);
        buf[p++] = '[';
        append_num(buf, &p, (unsigned)PARAM_FLAGS[k].min);
        buf[p++] = '-';
        append_num(buf, &p, (unsigned)PARAM_FLAGS[k].max);
        buf[p++] = ']';
        if (!PARAM_KEYS[k][0])
            append_str(buf, &p, "  (flag only)");
        append_str(buf, &p, "\r\n");
    }
    append_str(buf, &p,
        "\r\n"
        "  SPACE    force mutation now\r\n"
        "  ?        toggle this help\r\n"
        "  q        quit\r\n"
        "\r\n"
        "  (any key dismisses)\r\n");
    return p;
}

/* --- phase portrait ------------------------------------------- */

/* The vertical axis is the signal this many samples earlier. */
#define PORTRAIT_DELAY 220
/* Largest square: 120 columns of braille, 2 dots across each. */
#define PORTRAIT_DOTS  240
/* The zoom peak never falls below this, so silence cannot divide by
   zero. */
#define PORTRAIT_FLOOR 64

static int32_t sig_acc;                 /* one-pole low-pass state */
static int16_t sig_hist[PORTRAIT_DELAY + BUFFER_FRAMES];
static int32_t sig_peak;
static uint8_t dot_level[PORTRAIT_DOTS][PORTRAIT_DOTS];
static uint32_t dot_side;

/* Value in -peak..peak (clamped) to a dot index in 0..side-1. */
static uint32_t dot_pos(int32_t v, uint32_t side) {
    if (v > sig_peak) v = sig_peak;
    if (v < -sig_peak) v = -sig_peak;
    return (uint32_t)(v + sig_peak) * (side - 1u) / (uint32_t)(2 * sig_peak);
}

/* Filter one buffer, update the zoom, fade the old dots and plot the
   new ones on a side x side square. */
static void portrait_update(const int16_t *signal, uint32_t frames,
                            uint32_t side) {
    if (frames > BUFFER_FRAMES) frames = BUFFER_FRAMES;
    int16_t *now = sig_hist + PORTRAIT_DELAY;
    int32_t top = PORTRAIT_FLOOR;
    for (uint32_t i = 0; i < frames; i++) {
        int32_t mono = (signal[2 * i] + signal[2 * i + 1]) >> 1;
        sig_acc += mono - (sig_acc >> 6);
        int32_t x = sig_acc >> 6;
        now[i] = (int16_t)x;
        if (x < 0) x = -x;
        if (x > top) top = x;
    }
    int32_t decayed = (sig_peak * 251) >> 8;
    sig_peak = top > decayed ? top : decayed;

    /* A resize moves every position, so old dots are dropped. */
    if (side != dot_side) {
        memset(dot_level, 0, sizeof dot_level);
        dot_side = side;
    }
    uint8_t *d = &dot_level[0][0];
    for (uint32_t i = 0; i < PORTRAIT_DOTS * PORTRAIT_DOTS; i++) {
        uint32_t v = (d[i] * 205u) >> 8;
        d[i] = (uint8_t)(v >= 64u ? v : 0u);     /* gone below 25% */
    }
    for (uint32_t i = 0; i < frames; i++)
        dot_level[side - 1u - dot_pos(sig_hist[i], side)]
                 [dot_pos(now[i], side)] = 255;
    memmove(sig_hist, sig_hist + frames, PORTRAIT_DELAY * sizeof sig_hist[0]);
}

/* Write the square centred in cols x rows cells. A cell is 2x4 dots
   and takes the grey of its brightest one. */
static void portrait_emit(char *buf, int *p, uint32_t side,
                          uint32_t cols, uint32_t rows, int utf8) {
    static const uint8_t bits[4][2] = {
        { 0x01, 0x08 }, { 0x02, 0x10 }, { 0x04, 0x20 }, { 0x40, 0x80 },
    };
    uint32_t wide = (side + 1u) / 2u, tall = (side + 3u) / 4u;
    uint32_t left = (cols - wide) / 2u, top = (rows - tall) / 2u;
    uint32_t grey = 0;
    for (uint32_t r = 0; r < top + tall; r++) {
        if (r) append_str(buf, p, "\r\n");
        append_str(buf, p, "\x1b[2K");
        if (r < top) continue;
        for (uint32_t c = 0; c < left; c++) buf[(*p)++] = ' ';
        for (uint32_t c = 0; c < wide; c++) {
            uint32_t mask = 0, lit = 0, max = 0;
            for (uint32_t i = 0; i < 8; i++) {
                uint32_t v = dot_level[(r - top) * 4 + i / 2][c * 2 + i % 2];
                if (!v) continue;
                mask |= bits[i / 2][i % 2];
                lit++;
                if (v > max) max = v;
            }
            if (!mask) { buf[(*p)++] = ' '; continue; }
            /* 232..255 is the 256-colour grey ramp. */
            uint32_t g = 232u + max * 23u / 255u;
            if (g != grey) {
                append_str(buf, p, "\x1b[38;5;");
                append_num(buf, p, g);
                buf[(*p)++] = 'm';
                grey = g;
            }
            if (utf8) {                 /* U+2800 + mask */
                buf[(*p)++] = (char)0xE2;
                buf[(*p)++] = (char)(0xA0 | (mask >> 6));
                buf[(*p)++] = (char)(0x80 | (mask & 0x3F));
            } else {
                buf[(*p)++] = " .:-=+*#@"[lit];
            }
        }
    }
}

/* Strip SGR (color) escape sequences - ESC [ ... m - from buf in
   place, returning the new length. Functional escapes (cursor home /
   hide, erase-line, clear) end in other final bytes and are kept.
   Filtering at the single write site beats gating ~25 call sites
   whose color escapes are fused into compile-time string literals
   (e.g. " " COL_YELLOW "S:" COL_WHITE). Exposed (not static) so the
   unit suite can exercise it without a PTY. */
int ui_strip_sgr(char *buf, int len) {
    int w = 0, r = 0;
    while (r < len) {
        if (buf[r] == 0x1b && r + 1 < len && buf[r + 1] == '[') {
            int e = r + 2;
            while (e < len && !(buf[e] >= 0x40 && buf[e] <= 0x7e)) e++;
            if (e < len && buf[e] == 'm') {   /* SGR: drop it */
                r = e + 1;
                continue;
            }
            while (r <= e && r < len) buf[w++] = buf[r++];
            continue;
        }
        buf[w++] = buf[r++];
    }
    return w;
}

int ui_build_frame(char *out, const int16_t *signal, uint32_t frames,
                   unsigned tw, unsigned th, int utf8) {
    /* Rich panel on tall terminals: 5 lines + (th-6) portrait rows;
       fallback: 1 row + (th-2) rows. Both leave one spare row. th <= 2
       means the terminal GENUINELY reported 1-2 rows (ioctl failure
       keeps the 80x24 defaults) - draw 1 row (082). */
    int rich = th >= PANEL_MIN_ROWS;
    uint32_t cols = tw > 120u ? 120u : tw;
    uint32_t rows = rich ? th - 6u : (th > 2u ? th - 2u : 1u);
    if (rows > 256u) rows = 256u;
    /* Largest square of dots that fits; at most PORTRAIT_DOTS. */
    uint32_t side = 2u * cols < 4u * rows ? 2u * cols : 4u * rows;
    portrait_update(signal, frames, side);

    int p = 0;
    /* Cursor home, hide cursor. (Erase-line leads every status line
       inside the builders.) */
    append_str(out, &p, "\x1b[H\x1b[?25l");
    p += rich ? ui_build_status_panel(out + p, tw)
              : ui_build_status_row(out + p, tw);
    portrait_emit(out, &p, side, cols, rows, utf8);
    /* Erase from cursor to end of screen: cleans remnants after a
       terminal shrink. Functional escape - survives the NO_COLOR
       strip (082). */
    append_str(out, &p, COL_RESET "\x1b[0J");
    return p;
}

#ifndef _WIN32

/* Longest one frame may hold the audio loop, which runs every 21 ms. */
#define DRAW_WAIT_MS 8

static long now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000L + t.tv_nsec / 1000L;
}

void ui_write_frame(const char *buf, int len) {
    /* Raw mode makes stdout non-blocking. The audio loop waits with us,
       so a full terminal gets DRAW_WAIT_MS in all, then the rest of the
       frame is dropped; the next one starts again from the top. */
    int off = 0;
    long end = now_us() + DRAW_WAIT_MS * 1000L;
    while (off < len) {
        int w = (int)write(1, buf + off, (size_t)(len - off));
        long left = end - now_us();
        if (w > 0) {
            off += w;
            if (left <= 0) break;
        } else if (w < 0 && errno == EAGAIN) {
            /* whole ms only, so the wait ends before the deadline */
            struct pollfd out_ready = { 1, POLLOUT, 0 };
            if (left < 1000 ||
                poll(&out_ready, 1, (int)(left / 1000)) <= 0) break;
        } else if (w == 0 || errno != EINTR) {
            break;
        }
    }
}

static char *frame_buf(void) {
    static char out[UI_FRAME_CAP];
    return out;
}

#else

void ui_write_frame(const char *buf, int len) {
    if (!con_thread) { con_write(buf, len); return; }
    EnterCriticalSection(&con_lock);
    con_frame = buf;
    con_frame_len = len;
    LeaveCriticalSection(&con_lock);
    SetEvent(con_wake);
}

/* The buffer that is not being written. It may hold a frame still
   waiting: that one is taken back, so a slow window gets fewer frames,
   not older ones. */
static char *frame_buf(void) {
    static char out[2][UI_FRAME_CAP];
    if (!con_thread) return out[0];
    EnterCriticalSection(&con_lock);
    con_frame = NULL;
    char *b = con_sending == out[0] ? out[1] : out[0];
    LeaveCriticalSection(&con_lock);
    return b;
}

#endif

void ui_draw_portrait(int16_t *buf, uint32_t frames, int late) {
    unsigned int tw = 80, th = 24;
    ui_term_get_size(&tw, &th);

    /* Worst case is about 102 KB: 60 rows x 120 cells, each with its
       own colour escape, plus the status panel and the blank lines
       above the square. */
    char *out = frame_buf();
    int p = ui_build_frame(out, buf, frames, tw, th, term_utf8());
    if (late || text_waiting()) return;     /* text goes first */
    if (no_color_enabled()) p = ui_strip_sgr(out, p);
    ui_write_frame(out, p);
}
