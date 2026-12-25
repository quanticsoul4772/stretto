/* Unit tests for the audio loop in audio_winmm.c, compiled on Linux
 * against stand-ins for waveOut (windows.h and mmsystem.h next to this
 * file). The loop never returns, so each test ends it from inside
 * waveOutWrite. The real thing is covered by scripts/windows_smoke.py. */
#include "test.h"
#include "windows.h"
#include "mmsystem.h"
#include <setjmp.h>
#include <string.h>

#define ui_term_read_key fake_read_key
#define keys_dispatch    fake_dispatch
#define render_chunk     fake_render
#define render_first     fake_render_first
#define audio_play       test_audio_play
#define atexit(f)        ((void)(f))

static jmp_buf done;
static WAVEHDR *queue[16];
static int queued, writes, stop_at, most, firsts, late_renders;
static char log_[64];                   /* w wait, k keys, r render, s send */
static int log_n;

static void note(char c) { if (log_n < 63) log_[log_n++] = c; }

HANDLE CreateEvent(void *s, int m, int i, const char *n) { (void)s; (void)m; (void)i; (void)n; return &queued; }
/* Waiting lets the oldest buffer finish playing. */
DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    (void)h; (void)ms;
    note('w');
    if (queued > 0) {
        queue[0]->dwFlags |= WHDR_DONE;
        memmove(queue, queue + 1, (size_t)--queued * sizeof queue[0]);
    }
    return 0;
}
MMRESULT waveOutOpen(HWAVEOUT *h, UINT id, const WAVEFORMATEX *f, DWORD_PTR cb, DWORD_PTR inst, DWORD fl) {
    (void)id; (void)f; (void)cb; (void)inst; (void)fl;
    *h = (HWAVEOUT)&queued;
    return MMSYSERR_NOERROR;
}
MMRESULT waveOutPrepareHeader(HWAVEOUT h, WAVEHDR *w, UINT s) { (void)h; (void)w; (void)s; return 0; }
MMRESULT waveOutUnprepareHeader(HWAVEOUT h, WAVEHDR *w, UINT s) { (void)h; (void)w; (void)s; return 0; }
MMRESULT waveOutReset(HWAVEOUT h) { (void)h; return 0; }
MMRESULT waveOutClose(HWAVEOUT h) { (void)h; return 0; }
MMRESULT waveOutWrite(HWAVEOUT h, WAVEHDR *w, UINT s) {
    (void)h; (void)s;
    note('s');
    w->dwFlags &= ~WHDR_DONE;
    queue[queued++] = w;
    if (queued > most) most = queued;
    if (++writes == stop_at) longjmp(done, 1);
    return 0;
}
static int priority;
HANDLE GetCurrentThread(void) { return &priority; }
int SetThreadPriority(HANDLE t, int p) { *(int *)t = p; return 1; }
static int fake_read_key(char *c) { (void)c; note('k'); return 0; }
static int fake_dispatch(char c) { (void)c; return 0; }
static void fake_render(int16_t *b, uint32_t n) { (void)b; (void)n; note('r'); }
static void fake_render_first(int16_t *b, uint32_t n) { (void)b; (void)n; late_renders += writes > 0; firsts++; note('r'); }

#include "../../audio_winmm.c"

static void play(int n) {
    ui_set_no_ui(1);
    stop_at = n;
    queued = writes = most = firsts = late_renders = log_n = 0;
    memset(log_, 0, sizeof log_);
    if (!setjmp(done)) test_audio_play();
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

int main(void) {
    return RUN_ALL();
}
