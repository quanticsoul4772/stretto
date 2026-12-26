/* Unit tests for the audio loop in audio_winmm.c, compiled on Linux
 * against stand-ins for waveOut (windows.h and mmsystem.h next to this
 * file). The loop never returns, so each test ends it from inside
 * waveOutWrite. The real thing is covered by scripts/windows_smoke.py. */
#include "test.h"
#include "windows.h"
#include "mmsystem.h"
#include "../../audio.h"
#include "../../mixer.h"
#include "../../ui.h"
#include "../../keys.h"
#include "../../arena.h"
#include "../../audio_midi.h"
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define ui_term_read_key fake_read_key
#define keys_dispatch    fake_dispatch
#define render_chunk     fake_render
#define render_first     fake_render_first
#define audio_play       test_audio_play
#define atexit(f)        ((void)(at_exit = (f)))
#define ui_term_raw_mode() ((void)0)
#define keys_build_resume_line() ((void)0)
#define ui_term_restore_mode fake_restore
#define ui_draw_portrait                fake_draw
#define audio_midi_drain                fake_drain_midi
#define ui_get_resume_line()            "RESUME\n"
#define exit                            fake_exit
#define fprintf(f, ...)                 say(__VA_ARGS__)
#define fputs(s, f)                     say("%s", s)

static jmp_buf done;
static WAVEHDR *queue[16];
static int queued, writes, stop_at, most, firsts, late_renders;
static char log_[64];                   /* w wait, k keys, r render, s send */
static int log_n;

static void note(char c) { if (log_n < 63) log_[log_n++] = c; }

/* How it ended: the exit code, what was printed, and whether the
   terminal had been restored by then. */
static int exited, restored, said_raw, draws;
static int closes, restored_late;       /* calls to close the device */
static void (*at_exit)(void);
static char said[400]; static size_t said_n;
static void say(const char *f, ...) {
    va_list a;
    va_start(a, f);
    int n = vsnprintf(said + said_n, sizeof said - said_n, f, a);
    va_end(a);
    if (n > 0) said_n += (size_t)n;
    if (said_n >= sizeof said) said_n = sizeof said - 1;
    said_raw += !restored;
}
static void fake_restore(void) { restored = 1; }
static void fake_draw(int16_t *b, uint32_t n, int late) { (void)b; (void)n; (void)late; draws++; }
static void __attribute__((noreturn)) fake_exit(int code) {
    exited = code;
    restored_late = !restored;
    at_exit();
    longjmp(done, 1);
}

/* What goes wrong: from write number fail_at on every write fails, or
   buffers never finish. */
static int fail_at, stuck, waits, wait_fails, sleeps;
static const char *keys = "";           /* the first after 30 waits, */
static int next_key;                    /* each other one 10 later */
static int passes, drains;
static void fake_drain_midi(void) { drains++; }

HANDLE CreateEvent(void *s, int m, int i, const char *n) { (void)s; (void)m; (void)i; (void)n; return &queued; }
/* Waiting lets the oldest buffer finish playing. */
DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    (void)h;
    note('w');
    waits++;
    if (stuck || !queued) {             /* nothing will finish */
        if (ms == INFINITE) { exited = -2; longjmp(done, 1); }
        if (waits > 1000) { exited = -3; longjmp(done, 1); }
        if (wait_fails) return WAIT_FAILED;
        return WAIT_TIMEOUT;
    }
    if (queued > 0) {
        queue[0]->dwFlags |= WHDR_DONE;
        memmove(queue, queue + 1, (size_t)--queued * sizeof queue[0]);
    }
    return 0;
}
void Sleep(DWORD ms) { sleeps += ms >= 10; }
MMRESULT waveOutOpen(HWAVEOUT *h, UINT id, const WAVEFORMATEX *f, DWORD_PTR cb, DWORD_PTR inst, DWORD fl) {
    (void)id; (void)f; (void)cb; (void)inst; (void)fl;
    *h = (HWAVEOUT)&queued;
    return MMSYSERR_NOERROR;
}
MMRESULT waveOutPrepareHeader(HWAVEOUT h, WAVEHDR *w, UINT s) { (void)h; (void)w; (void)s; return 0; }
MMRESULT waveOutUnprepareHeader(HWAVEOUT h, WAVEHDR *w, UINT s) { (void)h; (void)w; (void)s; return 0; }
MMRESULT waveOutReset(HWAVEOUT h) { (void)h; closes++; return 0; }
MMRESULT waveOutClose(HWAVEOUT h) { (void)h; closes++; return 0; }
MMRESULT waveOutWrite(HWAVEOUT h, WAVEHDR *w, UINT s) {
    (void)h; (void)s;
    note('s');
    if (fail_at && writes + 1 >= fail_at) {     /* the flags stay as they are */
        if (++writes > fail_at + 1000) { exited = -1; longjmp(done, 1); }
        return 6;                       /* MMSYSERR_NODRIVER */
    }
    w->dwFlags &= ~WHDR_DONE;
    queue[queued++] = w;
    if (queued > most) most = queued;
    if (++writes == stop_at) longjmp(done, 1);
    return 0;
}
static int priority;
HANDLE GetCurrentThread(void) { return &priority; }
int SetThreadPriority(HANDLE t, int p) { *(int *)t = p; return 1; }
static int fake_read_key(char *c) {
    note('k');
    if (++passes > 100000) { exited = -4; longjmp(done, 1); }   /* spins */
    if (waits < next_key || !*keys) return 0;
    next_key = waits + 10;
    *c = *keys++;
    return 1;
}
static int fake_dispatch(char c) { return c == 'q' ? KEY_QUIT : KEY_CONSUMED; }
static void fake_render(int16_t *b, uint32_t n) { (void)b; (void)n; note('r'); }
static void fake_render_first(int16_t *b, uint32_t n) { (void)b; (void)n; late_renders += writes > 0; firsts++; note('r'); }

#include "../../audio_winmm.c"
#undef exit
#undef fprintf
#undef fputs

static void play_ui(int n) {
    stop_at = n;
    queued = writes = most = firsts = late_renders = log_n = 0;
    memset(log_, 0, sizeof log_);
    closes = restored_late = 0;
    waits = exited = restored = said_raw = draws = 0;
    next_key = 30;
    passes = drains = 0;
    said_n = 0;
    said[0] = 0;
    if (!setjmp(done)) test_audio_play();
}
static void play(int n) {
    ui_set_no_ui(1);
    play_ui(n);
}

TEST(winmm_queues_three_buffers) {
    play(20);
    ASSERT_EQ(most, 3);
    ASSERT_EQ(firsts, 1);
    ASSERT_EQ(late_renders, 0);         /* the very first one */
}

/* A key or note that comes while the loop waits must be in the very
   next buffer: wait, then keys, then render, then send. */
TEST(winmm_renders_after_the_wait) {
    play(12);
    char *w = strrchr(log_, 'w');
    ASSERT_TRUE(w && strcmp(w, "wkrs") == 0);
}

/* On a computer with every processor busy the sound had gaps without. */
TEST(winmm_loop_goes_before_other_threads) {
    priority = 0;
    play(5);
    ASSERT_EQ(priority, THREAD_PRIORITY_HIGHEST);
}

static void check_device_gone(int *failed, int at) {
    fail_at = at;
    play(0);
    fail_at = 0;
    ASSERT_EQ(exited, 1);
    ASSERT_EQ(writes, at);              /* not tried again and again */
    ASSERT_TRUE(restored);
    ASSERT_EQ(said_raw, 0);
    ASSERT_TRUE(strstr(said, "sound device") != NULL);
    ASSERT_TRUE(strstr(said, "RESUME\n") != NULL);
    ASSERT_EQ(closes, 0);               /* its driver might hang there */
}
/* A failed write leaves WHDR_DONE set, so the loop finds the buffer
   finished and never waits: it would spin, before all other threads. */
TEST(winmm_a_failed_write_is_an_error) { check_device_gone(failed, 10); }
TEST(winmm_a_failed_first_write_is_an_error) { check_device_gone(failed, 1); }

/* The device takes the buffers and never finishes one. */
TEST(winmm_q_works_while_no_buffer_finishes) {
    stuck = 1;
    keys = "q";
    play(0);
    stuck = 0;
    ASSERT_EQ(exited, 0);
    ASSERT_TRUE(restored);
    ASSERT_TRUE(strcmp(said, "RESUME\n") == 0);
    ASSERT_TRUE(waits >= 30);
    ASSERT_EQ(closes, 0);
}

/* A wait that fails returns at once: that must not become a spin. */
TEST(winmm_a_failed_wait_does_not_spin) {
    stuck = wait_fails = 1;
    sleeps = 0;
    keys = "q";
    play(0);
    stuck = wait_fails = 0;
    ASSERT_EQ(exited, 0);
    ASSERT_EQ(sleeps, waits);
    ASSERT_EQ(closes, 0);
}

TEST(winmm_q_closes_a_device_that_works) {
    keys = "q";
    play(0);
    ASSERT_EQ(exited, 0);
    ASSERT_EQ(restored_late, 0);
    ASSERT_TRUE(strcmp(said, "RESUME\n") == 0);
    ASSERT_EQ(closes, 2);
}

/* Other keys too, and what they change must be seen: without sound
   nothing else draws. */
TEST(winmm_a_key_draws_while_no_buffer_finishes) {
    stuck = 1;
    keys = "sq";
    ui_set_no_ui(0);
    play_ui(0);
    stuck = 0;
    ASSERT_EQ(exited, 0);
    ASSERT_EQ(draws, 1);
    /* MIDI too, or 256 events later Note Offs would be lost */
    ASSERT_TRUE(drains >= 30);
}

int main(void) {
    return RUN_ALL();
}
