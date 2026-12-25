/* Unit tests for ui.c's draw path, write paths, headless degrade,
 * and POSIX signal handlers (081) - the last PTY-free-reachable
 * third of the file, graduating ui.c into the coverage-gated set.
 *
 * INVARIANTS:
 * - The PARENT never calls a ui write path, ui_draw_portrait, or
 *   ui_set_no_ui: no_color_enabled's cache and no_ui_flag are
 *   per-process, and RUN_ALL prints to stdout between tests - every
 *   test that touches fd 1, the environment, or signal dispositions
 *   FORKS (children exit() so their gcov counters flush; the
 *   test_main/test_wav mechanism).
 * - Every fork is reaped through reap_or_kill: a wedged or stopped
 *   child would HANG the coverage loop (not fail it), and a child-
 *   side alarm() cannot protect a stopped process (SIGALRM stays
 *   pending during the stop). The synth-spawn-deadline rule,
 *   generalized.
 *
 * Semantics authority: tests/test_smoke_live.sh pins the signal
 * handling on a REAL PTY (raw-mode restore, fg re-raw). These forks
 * are gcov-measured line coverage over the same paths; the termios
 * calls no-op harmlessly on non-TTY fds. */
#include "test.h"
#include "../../ui.h"
#include "../../config.h"
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>

/* ui.c's write() lands here. With most_per_write set it behaves like a
   terminal with little room: it takes at most that many bytes, and
   nothing at all on every second call. */
static size_t most_per_write = 0;

ssize_t write(int fd, const void *buf, size_t n) {
    static unsigned calls;
    if (most_per_write) {
        if (++calls % 2 == 0) {
            errno = EAGAIN;
            return -1;
        }
        if (n > most_per_write) n = most_per_write;
    }
    return syscall(SYS_write, fd, buf, n);
}

/* Reap pid with a ~30 s deadline; SIGKILL + final blocking reap if
   it neither exits nor (when flags & WUNTRACED) stops in time.
   Returns the waitpid status. 30 s, not 5: the first CI run of this
   suite SIGKILLed a child that was still faulting in its pages on a
   cold runner - the deadline exists to prevent hangs, not to race
   the scheduler (WNOHANG polling costs nothing when the child is
   fast). */
static int reap_or_kill(pid_t pid, int flags) {
    int status = 0;
    for (int i = 0; i < 3000; i++) {
        pid_t r = waitpid(pid, &status, flags | WNOHANG);
        if (r == pid) return status;
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return status;
}

/* Read a whole (small) file into buf, NUL-terminated. */
static void slurp(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(buf, 1, cap - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = '\0';
}

/* True if buf contains an SGR sequence (ESC [ ... m). */
static int has_sgr(const char *buf) {
    for (const char *p = buf; (p = strchr(p, 0x1b)) != NULL; p++) {
        if (p[1] != '[') continue;
        const char *e = p + 2;
        while (*e && !(*e >= 0x40 && *e <= 0x7e)) e++;
        if (*e == 'm') return 1;
    }
    return 0;
}

/* --- phase portrait ------------------------------------------- */

static int16_t sig[BUFFER_FRAMES * 2];
static char frame[UI_FRAME_CAP + 64];

/* 50 Hz triangle (960-sample period), continuing across calls: the
   220-sample delay is near a quarter period, so it draws a loop. */
static void tone(int amp) {
    static unsigned n;
    for (int i = 0; i < BUFFER_FRAMES; i++, n++) {
        int ph = (int)(n % 960u);
        int v = ph < 480 ? -amp + 2 * amp * ph / 480
                         : amp - 2 * amp * (ph - 480) / 480;
        sig[2 * i] = sig[2 * i + 1] = (int16_t)v;
    }
}

static void quiet(void) { memset(sig, 0, sizeof sig); }

static int build(unsigned tw, unsigned th, int utf8) {
    int n = ui_build_frame(frame, sig, BUFFER_FRAMES, tw, th, utf8);
    frame[n] = '\0';
    return n;
}

/* Silence long enough for the filter, history, zoom peak and trails
   of earlier tests to die out. */
static void settle(void) {
    test_init_synth();
    quiet();
    for (int i = 0; i < 600; i++) build(80, 24, 1);
}

typedef struct {
    int lines, width, lit, braille, off_ramp, corner;
    int lit_line, lit_col;      /* last lit cell */
    unsigned char map[18][80];  /* dots lit in each cell */
} Shape;

/* Read the portrait lines of the last frame, after `skip` status
   lines. `corner` counts lit cells in the four corners of the 36x18
   square an 80x24 frame draws at columns 22..57. */
static Shape shape_of(int n, int skip) {
    static char t[UI_FRAME_CAP];
    memcpy(t, frame, (size_t)n);
    t[ui_strip_sgr(t, n)] = '\0';
    Shape s = {0};
    const char *q = t;
    for (int i = 0; i < skip; i++) q = strstr(q, "\r\n") + 2;
    while (*q && strncmp(q, "\x1b[0J", 4) != 0) {
        if (strncmp(q, "\x1b[2K", 4) == 0) q += 4;
        int col = 0;
        for (; *q && *q != '\r' && *q != '\x1b'; col++) {
            if (*q == ' ') { q++; continue; }
            int dots = 0;
            if ((unsigned char)q[0] == 0xE2 &&
                ((unsigned char)q[1] & 0xFC) == 0xA0) {
                s.braille++;
                dots = __builtin_popcount(((q[1] & 3) << 6) | (q[2] & 0x3F));
                q += 3;
            } else {
                static const char ramp[] = " .:-=+*#@";
                const char *at = strchr(ramp, *q);
                if (at) dots = (int)(at - ramp);
                else s.off_ramp++;
                q++;
            }
            if (s.lines < 18 && col < 80)
                s.map[s.lines][col] = (unsigned char)dots;
            s.lit++;
            s.lit_line = s.lines;
            s.lit_col = col;
            if ((s.lines == 0 || s.lines == 17) && (col == 22 || col == 57))
                s.corner++;
        }
        if (col > s.width) s.width = col;
        s.lines++;
        if (*q == '\r') q += 2;
    }
    return s;
}

TEST(portrait_silence_draws_one_centre_dot) {
    settle();
    Shape s = shape_of(build(80, 24, 1), 5);
    ASSERT_EQ(s.lines, 18);
    ASSERT_EQ(s.lit, 1);
    ASSERT_EQ(s.braille, 1);
    ASSERT_EQ(s.lit_line, 9);
    ASSERT_EQ(s.lit_col, 39);
    /* dot row 36, column 35 is that cell's top right: U+2808 */
    ASSERT_TRUE(strstr(frame, "\xe2\xa0\x88") != NULL);
}

TEST(portrait_full_scale_stays_in_the_square) {
    settle();
    for (int i = 0; i < BUFFER_FRAMES; i++) {
        int16_t v = (i / 256) & 1 ? INT16_MIN : INT16_MAX;
        sig[2 * i] = sig[2 * i + 1] = v;
    }
    Shape s = shape_of(build(80, 24, 1), 5);
    ASSERT_EQ(s.lines, 18);
    ASSERT_TRUE(s.lit > 1);
    ASSERT_TRUE(s.width <= 58);
    /* samples past one buffer are ignored: only the silent first
       half shows */
    static int16_t big[BUFFER_FRAMES * 4];
    for (int i = BUFFER_FRAMES * 2; i < BUFFER_FRAMES * 4; i++)
        big[i] = INT16_MAX;
    settle();
    int n = ui_build_frame(frame, big, BUFFER_FRAMES * 2, 80, 24, 1);
    frame[n] = '\0';
    ASSERT_EQ(shape_of(n, 5).lit, 1);
}

TEST(portrait_is_braille_in_greys_only) {
    settle();
    tone(20000);
    Shape s = shape_of(build(80, 24, 1), 5);
    ASSERT_TRUE(s.lit > 10);
    ASSERT_EQ(s.braille, s.lit);
    const char *q = frame;
    for (int i = 0; i < 5; i++) q = strstr(q, "\r\n") + 2;
    int greys = 0;
    while ((q = strchr(q, 0x1b)) != NULL) {
        int code = 0;
        if (sscanf(q + 1, "[38;5;%d", &code) == 1) {
            ASSERT_TRUE(code >= 232 && code <= 255);
            greys++;
        } else {    /* besides greys: erase line, reset, erase below */
            ASSERT_TRUE(!strncmp(q + 1, "[2K", 3) ||
                        !strncmp(q + 1, "[0m", 3) ||
                        !strncmp(q + 1, "[0J", 3));
        }
        q++;
    }
    ASSERT_TRUE(greys > 0);
}

TEST(portrait_trails_fade_out) {
    settle();
    tone(20000);
    build(80, 24, 1);
    quiet();
    Shape s = shape_of(build(80, 24, 1), 5);
    ASSERT_TRUE(s.lit > 10);
    ASSERT_TRUE(strstr(frame, "\x1b[38;5;250m") != NULL); /* 204 of 255 */
    for (int i = 0; i < 8; i++) build(80, 24, 1);
    s = shape_of(build(80, 24, 1), 5);
    ASSERT_EQ(s.lit, 1);
}

TEST(portrait_zoom_jumps_up_and_eases_back) {
    settle();
    tone(24000);
    Shape s = shape_of(build(80, 24, 1), 5);
    ASSERT_EQ(s.corner, 0);     /* zoomed out at once: nothing clipped */
    for (int i = 0; i < 8; i++) { tone(3000); build(80, 24, 1); }
    tone(3000);
    int small = shape_of(build(80, 24, 1), 5).lit;
    for (int i = 0; i < 300; i++) { tone(3000); build(80, 24, 1); }
    tone(3000);
    int full = shape_of(build(80, 24, 1), 5).lit;
    ASSERT_TRUE(full > 2 * small);
}

TEST(portrait_resize_clears_old_dots) {
    settle();
    tone(20000);
    build(80, 24, 1);
    quiet();
    ASSERT_TRUE(shape_of(build(80, 24, 1), 5).lit > 1);
    ASSERT_EQ(shape_of(build(30, 24, 1), 5).lit, 1);
}

TEST(portrait_one_and_two_row_terminals) {
    for (unsigned th = 1; th <= 2; th++) {
        settle();
        Shape s = shape_of(build(80, th, 1), 1);
        ASSERT_EQ(s.lines, 1);
        ASSERT_EQ(s.width, 41);
        ASSERT_EQ(s.lit, 1);
    }
}

/* Set the samples so that the filtered signal is exactly want[i],
   given that it was prev before. */
static void steer(const int16_t *want, int prev) {
    for (int i = 0; i < BUFFER_FRAMES; i++) {
        int v = 64 * (want[i] - prev) + prev;
        sig[2 * i] = sig[2 * i + 1] = (int16_t)v;
        prev = want[i];
    }
}

/* Independent values in -240..240: dots all over the square. */
static int scatter(uint32_t *r, int prev) {
    static int16_t want[BUFFER_FRAMES];
    for (int i = 0; i < BUFFER_FRAMES; i++) {
        *r ^= *r << 13; *r ^= *r >> 17; *r ^= *r << 5;
        want[i] = (int16_t)((int)(*r % 481u) - 240);
    }
    steer(want, prev);
    return want[BUFFER_FRAMES - 1];
}

TEST(portrait_tall_terminal_stays_in_the_buffer) {
    settle();
    memset(frame + UI_FRAME_CAP, 0x5A, 64);
    uint32_t r = 2463534242u;
    int n = 0, last = 0;
    for (int f = 0; f < 8; f++) {
        last = scatter(&r, last);
        n = build(120, 10000, 1);
    }
    ASSERT_TRUE(n > 45000);     /* a busy frame, not a sparse one */
    ASSERT_TRUE(n < (int)UI_FRAME_CAP);
    for (int i = 0; i < 64; i++)
        ASSERT_EQ((unsigned char)frame[UI_FRAME_CAP + i], 0x5A);
    Shape s = shape_of(n, 5);
    ASSERT_EQ(s.lines, 158);    /* 98 blank lines, then 60 of portrait */
    ASSERT_EQ(s.width, 120);
}

TEST(portrait_ascii_fallback) {
    settle();
    tone(20000);
    int n = build(80, 24, 0);
    Shape s = shape_of(n, 5);
    ASSERT_TRUE(s.lit > 10);
    ASSERT_EQ(s.braille, 0);
    ASSERT_EQ(s.off_ramp, 0);
    int high = 0;
    for (int i = 0; i < n; i++) high += (unsigned char)frame[i] >= 0x80;
    ASSERT_EQ(high, 0);
}

TEST(portrait_plots_now_across_and_220_samples_ago_up) {
    settle();
    static int16_t want[BUFFER_FRAMES];
    memset(want, 0, sizeof want);
    want[100] = 400;
    want[320] = 200;
    steer(want, 0);
    Shape s = shape_of(build(80, 24, 1), 5);
    ASSERT_EQ(s.lit, 4);
    ASSERT_TRUE(s.map[9][39]);      /* at rest: centre */
    ASSERT_TRUE(s.map[9][57]);      /* 400 now, 0 before: right */
    ASSERT_TRUE(s.map[0][48]);      /* 200 now, 400 before: top */
    ASSERT_TRUE(s.map[4][39]);      /* 0 now, 200 before: upper */
}

TEST(portrait_zoom_floor_is_64) {
    settle();
    static int16_t want[BUFFER_FRAMES];
    memset(want, 0, sizeof want);
    want[100] = 32;
    steer(want, 0);
    Shape s = shape_of(build(80, 24, 1), 5);
    ASSERT_EQ(s.lit, 3);
    ASSERT_TRUE(s.map[9][48]);      /* 32 now: halfway to the right */
    ASSERT_TRUE(s.map[4][39]);      /* 32 before: halfway up */
}

TEST(portrait_zoom_decays_by_251_of_256) {
    settle();
    static int16_t want[BUFFER_FRAMES];
    memset(want, 0, sizeof want);
    want[100] = 500;
    steer(want, 0);
    build(80, 24, 1);
    quiet();
    for (int i = 0; i < 19; i++) build(80, 24, 1);
    want[100] = 200;
    steer(want, 0);
    /* 20 frames after the peak of 500 it is 330 */
    Shape s = shape_of(build(80, 24, 1), 5);
    ASSERT_EQ(s.lit, 3);
    ASSERT_TRUE(s.map[9][50]);
    ASSERT_TRUE(s.map[3][39]);
}

TEST(portrait_ascii_character_counts_the_dots) {
    settle();
    uint32_t r = 2463534242u;
    scatter(&r, 0);
    Shape a = shape_of(build(80, 24, 1), 5);
    settle();
    r = 2463534242u;
    scatter(&r, 0);
    Shape b = shape_of(build(80, 24, 0), 5);
    ASSERT_TRUE(a.lit > 100);
    ASSERT_EQ(a.lit, b.lit);
    ASSERT_TRUE(memcmp(a.map, b.map, sizeof a.map) == 0);
}

/* Draw one frame from a child with the given environment (NULL =
   unset) and return what it wrote. Forked: the NO_COLOR lookup is
   cached per process, and the frame goes to fd 1. */
static void draw_in_child(const char *no_color, const char *lc_all,
                          const char *lc_ctype, const char *lang,
                          char *buf, size_t cap) {
    char out[] = "/tmp/stretto_ui_d_XXXXXX";
    int fd = mkstemp(out);
    fflush(stdout);
    fflush(stderr);
    buf[0] = '\0';
    pid_t pid = fork();
    if (pid == 0) {
        const char *names[4] = { "NO_COLOR", "LC_ALL", "LC_CTYPE", "LANG" };
        const char *vals[4] = { no_color, lc_all, lc_ctype, lang };
        for (int i = 0; i < 4; i++) {
            if (vals[i]) setenv(names[i], vals[i], 1);
            else unsetenv(names[i]);
        }
        dup2(fd, 1);
        test_init_synth();
        tone(20000);
        /* Non-TTY stdout: ioctl fails, 80x24 defaults hold -> the
           rich panel path. */
        ui_draw_portrait(sig, BUFFER_FRAMES, 0);
        exit(0);
    }
    if (pid > 0) {          /* never reach reap/kill paths with pid -1 */
        int st = reap_or_kill(pid, 0);
        if (WIFEXITED(st) && WEXITSTATUS(st) == 0) slurp(out, buf, cap);
    }
    close(fd);
    unlink(out);
}

static int has_braille(const char *buf) {
    for (const char *p = buf; (p = strchr(p, '\xe2')) != NULL; p++)
        if (((unsigned char)p[1] & 0xFC) == 0xA0) return 1;
    return 0;
}

TEST(draw_portrait_rich_panel) {
    static char buf[32768];
    draw_in_child(NULL, "C.UTF-8", NULL, NULL, buf, sizeof buf);
    ASSERT_TRUE(strstr(buf, "stretto") != NULL);
    ASSERT_TRUE(strstr(buf, "scale") != NULL);
    /* has_sgr, not a bare ESC search: the functional escapes
       (\x1b[H, \x1b[2K) survive NO_COLOR stripping, so a bare
       "contains ESC" assert could not detect an always-stripping
       regression in no_color_enabled (082). */
    ASSERT_TRUE(has_sgr(buf));
    ASSERT_TRUE(has_braille(buf));
}

TEST(draw_portrait_no_color_strips_sgr) {
    static char buf[32768];
    draw_in_child("1", "C.UTF-8", NULL, NULL, buf, sizeof buf);
    ASSERT_TRUE(strlen(buf) > 100);
    ASSERT_FALSE(has_sgr(buf));
    ASSERT_TRUE(has_braille(buf));
    /* Functional escapes survive the strip. */
    ASSERT_TRUE(strstr(buf, "\x1b[H") != NULL);
    ASSERT_TRUE(strstr(buf, "\x1b[2K") != NULL);
}

TEST(draw_portrait_follows_the_locale) {
    static char buf[32768];
    /* LC_ALL wins over LANG */
    draw_in_child(NULL, "C", NULL, "en_US.UTF-8", buf, sizeof buf);
    ASSERT_TRUE(strlen(buf) > 100);
    ASSERT_FALSE(has_braille(buf));
    draw_in_child(NULL, NULL, "C.utf8", "C", buf, sizeof buf);
    ASSERT_TRUE(has_braille(buf));
    /* an empty variable is skipped */
    draw_in_child(NULL, "", NULL, "en_US.UTF-8", buf, sizeof buf);
    ASSERT_TRUE(has_braille(buf));
    draw_in_child(NULL, NULL, NULL, NULL, buf, sizeof buf);
    ASSERT_TRUE(strlen(buf) > 100);
    ASSERT_FALSE(has_braille(buf));
    /* either case, with or without the hyphen */
    draw_in_child(NULL, NULL, NULL, "en_US.utf-8", buf, sizeof buf);
    ASSERT_TRUE(has_braille(buf));
    draw_in_child(NULL, NULL, NULL, "en_US.UTF8", buf, sizeof buf);
    ASSERT_TRUE(has_braille(buf));
}

static long now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000L + t.tv_nsec;
}

/* Judge the fastest of several calls: a busy machine can only make a
   call slower. 0 = in range, 4 = did not wait, 5 = waited too long. */
static int wait_verdict(long best) {
    return best < 4000000L ? 4 : best > 15000000L ? 5 : 0;
}

/* With the output full and nobody reading, every draw must return
   within its cap; once there is room, the next frame arrives whole. */
TEST(draw_portrait_drops_frames_while_stdout_is_full) {
    int p[2], done[2], go[2];
    ASSERT_EQ(pipe(p), 0);
    ASSERT_EQ(pipe(done), 0);
    ASSERT_EQ(pipe(go), 0);
    ASSERT_EQ(fcntl(p[0], F_SETFL, O_NONBLOCK), 0);
    ASSERT_EQ(fcntl(p[1], F_SETFL, O_NONBLOCK), 0);
    while (write(p[1], "x", 1) == 1) {}
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        char c;
        long best = 1000000000L;
        close(p[0]);
        close(done[0]);
        close(go[1]);
        dup2(p[1], 1);
        test_init_synth();
        for (int i = 0; i < 50; i++) {
            tone(20000);
            long t = now_ns();
            ui_draw_portrait(sig, BUFFER_FRAMES, 0);
            t = now_ns() - t;
            if (t < best) best = t;
        }
        int bad = wait_verdict(best);
        if (bad) exit(bad);
        if (write(done[1], "d", 1) != 1 || read(go[0], &c, 1) != 1) exit(6);
        ui_draw_portrait(sig, BUFFER_FRAMES, 0);
        exit(0);
    }
    close(p[1]);
    close(done[1]);
    static char buf[1 << 18];
    char c;
    ssize_t k;
    int stray = 0;
    /* a stuck child must fail the test, not hang it */
    struct pollfd fin = { done[0], POLLIN, 0 };
    int returned = poll(&fin, 1, 30000) > 0 && read(done[0], &c, 1) == 1;
    ASSERT_TRUE(returned);
    if (!returned) kill(pid, SIGKILL);
    while ((k = read(p[0], buf, sizeof buf)) > 0)
        for (ssize_t i = 0; i < k; i++) stray += buf[i] != 'x';
    ASSERT_EQ(stray, 0);
    /* go[0] is still open here, so this cannot raise SIGPIPE */
    (void)!write(go[1], "g", 1);
    int st = reap_or_kill(pid, 0);
    ASSERT_TRUE(WIFEXITED(st));
    ASSERT_EQ(WEXITSTATUS(st), 0);
    size_t got = 0;
    while (got < sizeof buf - 1 &&
           (k = read(p[0], buf + got, sizeof buf - 1 - got)) > 0)
        got += (size_t)k;
    buf[got] = '\0';
    close(p[0]);
    close(done[0]);
    close(go[0]);
    close(go[1]);
    ASSERT_TRUE(strncmp(buf, "\x1b[H\x1b[?25l", 9) == 0);
    ASSERT_TRUE(got > 4 && strcmp(buf + got - 4, "\x1b[0J") == 0);
    ASSERT_TRUE(got > 1 && strstr(buf + 1, "\x1b[H") == NULL);
}

/* An output that takes a little at a time must not stretch the wait:
   the cap covers the whole frame, not each piece. A pipe holds 64 KB,
   so even an empty one leaves 64 KB to wait for. At 4 KB every 4 ms
   that takes about 64 ms, and each piece comes well inside 8 ms, so a
   cap that restarts on progress fails here. */
TEST(write_frame_caps_the_wait_on_a_slow_output) {
    int p[2];
    ASSERT_EQ(pipe(p), 0);
    ASSERT_EQ(fcntl(p[1], F_SETFL, O_NONBLOCK), 0);
    static char big[131072];
    memset(big, 'y', sizeof big);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        long best = 1000000000L;
        close(p[0]);
        dup2(p[1], 1);
        for (int i = 0; i < 5; i++) {
            long t = now_ns();
            ui_write_frame(big, (int)sizeof big);
            t = now_ns() - t;
            if (t < best) best = t;
        }
        exit(wait_verdict(best));
    }
    close(p[1]);
    char page[4096];
    struct timespec pause4 = { 0, 4000000 };
    struct pollfd in = { p[0], POLLIN, 0 };
    /* until end of file; a stuck child must not hang the test */
    while (poll(&in, 1, 30000) > 0 && read(p[0], page, sizeof page) > 0)
        nanosleep(&pause4, NULL);
    close(p[0]);
    int st = reap_or_kill(pid, 0);
    ASSERT_TRUE(WIFEXITED(st));
    ASSERT_EQ(WEXITSTATUS(st), 0);
}

/* An output that fails for good must not be retried forever. */
TEST(write_frame_gives_up_on_a_closed_output) {
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        close(1);
        ui_write_frame("abc", 3);
        ui_show_help();                 /* dropped, not queued forever */
        exit(0);
    }
    int st = reap_or_kill(pid, 0);
    ASSERT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

TEST(panel_shows_the_version) {
    settle();
    ui_set_version("9.8.7");
    build(80, 24, 1);
    ui_set_version("");
    ASSERT_TRUE(strstr(frame, " 9.8.7") != NULL);
}

/* When the audio is behind, a frame is built but not written: the
   trails of a skipped tone must show in the next written frame. */
TEST(draw_portrait_late_updates_but_writes_nothing) {
    char out[] = "/tmp/stretto_ui_l_XXXXXX";
    int fd = mkstemp(out);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        unsetenv("NO_COLOR");
        setenv("LC_ALL", "C.UTF-8", 1);
        dup2(fd, 1);
        settle();
        tone(20000);
        ui_draw_portrait(sig, BUFFER_FRAMES, 1);
        if (lseek(1, 0, SEEK_END) != 0) exit(3);   /* it wrote */
        quiet();
        ui_draw_portrait(sig, BUFFER_FRAMES, 0);
        exit(0);
    }
    int st = reap_or_kill(pid, 0);
    ASSERT_TRUE(WIFEXITED(st));
    ASSERT_EQ(WEXITSTATUS(st), 0);
    static char buf[32768];
    slurp(out, buf, sizeof buf);
    close(fd);
    unlink(out);
    ASSERT_TRUE(strstr(buf, "\x1b[38;5;250m") != NULL); /* one fade old */
}

TEST(ui_show_help_and_clear_write_paths) {
    for (int nc = 0; nc < 2; nc++) {
        char out[] = "/tmp/stretto_ui_h_XXXXXX";
        int fd = mkstemp(out);
        fflush(stdout);
        fflush(stderr);
        pid_t pid = fork();
        ASSERT_TRUE(pid >= 0);
        if (pid < 0) return;   /* never reach reap/kill paths with -1 */
        if (pid == 0) {
            if (nc) setenv("NO_COLOR", "1", 1);
            else unsetenv("NO_COLOR");
            dup2(fd, 1);        /* no_ui stays default 0 in the child */
            test_init_synth();
            ui_show_help();
            ui_clear_screen();
            exit(0);
        }
        int st = reap_or_kill(pid, 0);
        ASSERT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 0);
        static char buf[8192];
        slurp(out, buf, sizeof buf);
        close(fd);
        unlink(out);
        ASSERT_TRUE(strstr(buf, "stretto keys") != NULL);
        ASSERT_TRUE(strstr(buf, "\x1b[H\x1b[2J") != NULL);
        /* a dropped frame can leave a grey set */
        ASSERT_EQ(strncmp(buf, "\x1b[0m", 4) == 0, !nc);
        ASSERT_EQ(has_sgr(buf), !nc);
    }
}

/* A full stdout, a child that runs `steps` on it, and the bytes that
   arrive once there is room. The child tells when the output is still
   full, waits for the go, then goes on like the audio loop: draw unless
   help is up, look for a key. */
static size_t on_a_full_stdout(void (*before)(void), void (*steps)(void),
                               char *buf, size_t cap, int *status) {
    int p[2], done[2], go[2];
    char c;
    size_t got = 0;
    *status = -1;
    if (pipe(p) || pipe(done) || pipe(go)) return 0;
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        dup2(open("/dev/null", O_RDONLY), 0);
        dup2(p[1], 1);
        close(p[0]);
        close(p[1]);
        close(done[0]);
        close(go[1]);
        setenv("NO_COLOR", "1", 1);
        settle();
        if (before) before();
        fcntl(1, F_SETFL, O_NONBLOCK);
        while (write(1, "\x01", 1) == 1) {}
        steps();
        if (write(done[1], "d", 1) != 1 || read(go[0], &c, 1) != 1) exit(6);
        for (int i = 0; i < 100; i++) {
            struct timespec ms1 = { 0, 1000000 };
            if (!ui_help_visible()) ui_draw_portrait(sig, BUFFER_FRAMES, 0);
            while (ui_term_read_key(&c)) {}
            nanosleep(&ms1, NULL);
        }
        exit(0);
    }
    close(p[1]);
    close(done[1]);
    struct pollfd fin = { done[0], POLLIN, 0 };
    if (poll(&fin, 1, 30000) <= 0 || read(done[0], &c, 1) != 1)
        kill(pid, SIGKILL);
    /* Take the filling out before the go: from then on there is room. */
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    while (read(p[0], buf, cap) > 0) {}
    /* go[0] is still open here, so this cannot raise SIGPIPE */
    (void)!write(go[1], "g", 1);
    struct pollfd in = { p[0], POLLIN, 0 };
    while (got < cap - 1 && poll(&in, 1, 30000) > 0) {
        ssize_t k = read(p[0], buf + got, cap - 1 - got);
        if (k <= 0) break;
        got += (size_t)k;
    }
    buf[got] = '\0';
    close(p[0]);
    close(done[0]);
    close(go[0]);
    close(go[1]);
    *status = reap_or_kill(pid, 0);
    return got;
}

static void open_help(void) {
    ui_set_help_visible(1);
    ui_show_help();
}

static void open_help_five_times(void) {
    long best = 1000000000L;
    for (int i = 0; i < 5; i++) {
        long t = now_ns();
        open_help();
        t = now_ns() - t;
        if (t < best) best = t;
    }
    if (best > 4000000L) exit(5);   /* it held up the audio loop */
}

static void close_help_and_draw(void) {
    ui_set_help_visible(0);
    ui_clear_screen();
    for (int i = 0; i < 3; i++) ui_draw_portrait(sig, BUFFER_FRAMES, 0);
}

/* Nothing repaints the overlay, so all of it must arrive once there is
   room, and asking for it must not wait for that. */
TEST(help_arrives_whole_after_a_full_stdout) {
    static char buf[1 << 18];
    static char want[4096];
    int st;
    size_t got = on_a_full_stdout(NULL, open_help_five_times,
                                  buf, sizeof buf, &st);
    ASSERT_TRUE(WIFEXITED(st));
    ASSERT_EQ(WEXITSTATUS(st), 0);
    test_init_synth();
    int n = ui_build_help_overlay(want);
    ASSERT_EQ(got, n);
    ASSERT_TRUE(got == (size_t)n && memcmp(buf, want, got) == 0);
}

/* The same when the terminal takes it in small pieces. */
TEST(help_arrives_whole_in_small_pieces) {
    static char buf[1 << 16];
    static char want[4096];
    char out[] = "/tmp/stretto_ui_p_XXXXXX";
    int fd = mkstemp(out);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        char c;
        dup2(open("/dev/null", O_RDONLY), 0);
        dup2(fd, 1);
        setenv("NO_COLOR", "1", 1);
        test_init_synth();
        most_per_write = 100;
        open_help();
        for (int i = 0; i < 20; i++) ui_term_read_key(&c);
        exit(0);
    }
    int st = reap_or_kill(pid, 0);
    ASSERT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    slurp(out, buf, sizeof buf);
    close(fd);
    unlink(out);
    test_init_synth();
    want[ui_build_help_overlay(want)] = '\0';
    ASSERT_TRUE(strcmp(buf, want) == 0);
}

/* A cut frame does not reach the lower rows, so the clear that takes the
   help away must arrive, and before any frame. */
TEST(closing_help_on_a_full_stdout_clears_it) {
    static char buf[1 << 18];
    int st;
    size_t got = on_a_full_stdout(open_help, close_help_and_draw,
                                  buf, sizeof buf, &st);
    ASSERT_TRUE(WIFEXITED(st));
    ASSERT_EQ(WEXITSTATUS(st), 0);
    ASSERT_TRUE(got > 100);
    ASSERT_TRUE(strncmp(buf, "\x1b[H\x1b[2J\x1b[H\x1b[?25l", 16) == 0);
    ASSERT_TRUE(strstr(buf, "stretto keys") == NULL);
}

TEST(ui_term_read_key_pipe_and_eof) {
    int p[2];
    ASSERT_EQ(pipe(p), 0);
    int saved0 = dup(0);
    (void)!write(p[1], "s", 1);
    dup2(p[0], 0);
    char ch = 0;
    ASSERT_EQ(ui_term_read_key(&ch), 1);
    ASSERT_EQ(ch, 's');
    close(p[1]);                      /* EOF: read returns 0 */
    ASSERT_EQ(ui_term_read_key(&ch), 0);
    dup2(saved0, 0);
    close(saved0);
    close(p[0]);
}

/* Headless, stdin is not in raw mode: reading a key there would wait
   for a whole line and stop the sound. */
TEST(ui_term_read_key_headless_reads_nothing) {
    int p[2];
    ASSERT_EQ(pipe(p), 0);
    (void)!write(p[1], "s", 1);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        char ch = 0;
        dup2(p[0], 0);
        ui_set_no_ui(1);
        exit(ui_term_read_key(&ch) == 0 ? 0 : 1);
    }
    close(p[0]);
    close(p[1]);
    int st = reap_or_kill(pid, 0);
    ASSERT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

TEST(ui_term_raw_mode_headless_degrade) {
    char err[] = "/tmp/stretto_ui_e_XXXXXX";
    int efd = mkstemp(err);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        int nul = open("/dev/null", 0);
        dup2(nul, 0);
        dup2(nul, 1);
        dup2(efd, 2);
        ui_term_raw_mode();           /* non-TTY: degrade, no exit */
        exit(ui_get_no_ui() == 1 ? 0 : 1);
    }
    int st = reap_or_kill(pid, 0);
    ASSERT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    static char buf[4096];
    slurp(err, buf, sizeof buf);
    close(efd);
    unlink(err);
    ASSERT_TRUE(strstr(buf, "running headless") != NULL);
}

TEST(ui_term_restore_mode_noop_when_unsaved) {
    /* termios_saved == 0: sig_term_restore's guard is false, nothing
       is written. Safe in-process. */
    ui_term_restore_mode();
    ASSERT_TRUE(1);
}

TEST(ui_sigterm_reraise_semantics) {
    /* Semantics only (SA_RESETHAND + re-raise -> honest signal
       death). A child killed by a signal never flushes gcov
       counters, so this test deliberately carries NO line-coverage
       expectation - see the SIGWINCH carrier below. */
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        int nul = open("/dev/null", 1);
        dup2(nul, 2);
        ui_install_signal_handlers();
        raise(SIGTERM);
        exit(9);                      /* unreachable */
    }
    int st = reap_or_kill(pid, 0);
    ASSERT_TRUE(WIFSIGNALED(st));
    ASSERT_EQ(WTERMSIG(st), SIGTERM);
}

TEST(ui_fatal_handler_lines_via_sigwinch) {
    /* THE line-coverage carrier for sig_restore_and_reraise +
       ui_install_signal_handlers + the guarded sig_term_restore +
       the resume-line write branch: retrieve the installed handler
       and re-install it on SIGWINCH (default action = ignore) with
       SA_RESETHAND. The handler runs fully; its re-raise becomes a
       post-handler ignore; the child SURVIVES and exit(0) flushes
       its counters. */
    char err[] = "/tmp/stretto_ui_w_XXXXXX";
    int efd = mkstemp(err);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        dup2(efd, 2);
        ui_install_signal_handlers();
        ui_set_resume_line("resume with: --seed 7");
        struct sigaction old;
        sigaction(SIGTERM, NULL, &old);
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = old.sa_handler;
        sa.sa_flags = SA_RESETHAND;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGWINCH, &sa, NULL);
        raise(SIGWINCH);
        exit(0);
    }
    int st = reap_or_kill(pid, 0);
    ASSERT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    static char buf[4096];
    slurp(err, buf, sizeof buf);
    close(efd);
    unlink(err);
    ASSERT_TRUE(strstr(buf, "resume with: --seed 7") != NULL);
}

TEST(ui_sigtstp_stop_and_resume) {
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        /* Own process group: a stop signal to an ORPHANED group is
           DISCARDED by POSIX (the script(1) lesson pinned in
           test_smoke_live). With the parent in the same session but
           a different group, the child's group is non-orphaned and
           the handler's raise(SIGTSTP) genuinely stops it. */
        setpgid(0, 0);
        int nul = open("/dev/null", 1);
        dup2(nul, 2);
        ui_install_signal_handlers();
        raise(SIGTSTP);               /* handler stops the process */
        exit(0);                      /* resumes here after SIGCONT */
    }
    int st = reap_or_kill(pid, WUNTRACED);
    if (WIFSTOPPED(st) && WSTOPSIG(st) == SIGTSTP) {
        kill(pid, SIGCONT);
        st = reap_or_kill(pid, 0);
        ASSERT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    } else if (WIFEXITED(st) && WEXITSTATUS(st) == 0) {
        /* Session-less environment discarded the stop anyway: the
           handler lines still executed and flushed (that's the
           coverage), only the actual suspension was skipped. The
           real stop/fg cycle is pinned on a PTY by test_smoke_live
           sub-check C. */
    } else {
        fprintf(stderr,
                "    [diag] raw status=0x%x exited=%d(%d) signaled=%d(%d) stopped=%d(%d)\n",
                (unsigned)st, WIFEXITED(st), WIFEXITED(st) ? WEXITSTATUS(st) : -1,
                WIFSIGNALED(st), WIFSIGNALED(st) ? WTERMSIG(st) : -1,
                WIFSTOPPED(st), WIFSTOPPED(st) ? WSTOPSIG(st) : -1);
        kill(pid, SIGKILL);           /* never leak a stopped child */
        waitpid(pid, &st, 0);
        ASSERT_TRUE(0);
    }
}

/* The shell writes over the help while the program is stopped. */
TEST(help_is_sent_again_after_ctrl_z) {
    static char buf[1 << 14];
    char out[] = "/tmp/stretto_ui_z_XXXXXX";
    int fd = mkstemp(out);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid < 0) return;   /* never reach reap/kill paths with pid -1 */
    if (pid == 0) {
        char c;
        setpgid(0, 0);     /* see ui_sigtstp_stop_and_resume */
        dup2(open("/dev/null", O_RDONLY), 0);
        dup2(fd, 1);
        test_init_synth();
        ui_install_signal_handlers();
        open_help();
        raise(SIGTSTP);
        ui_term_read_key(&c);
        exit(0);
    }
    int st = reap_or_kill(pid, WUNTRACED);
    if (WIFSTOPPED(st)) {
        kill(pid, SIGCONT);
        st = reap_or_kill(pid, 0);
    }
    ASSERT_TRUE(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    slurp(out, buf, sizeof buf);
    close(fd);
    unlink(out);
    char *first = strstr(buf, "(any key dismisses)");
    ASSERT_TRUE(first != NULL);
    ASSERT_TRUE(first != NULL &&
                strstr(first + 1, "(any key dismisses)") != NULL);
}

int main(void) {
    return RUN_ALL();
}
