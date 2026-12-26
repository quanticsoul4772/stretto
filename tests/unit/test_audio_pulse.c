/* Unit tests for the audio loop in audio_pulse.c against a stand-in
 * PulseAudio: how much sound is queued, and what happens when it runs
 * dry. The loop never returns, so each test ends it from inside
 * pa_stream_write. The real server is covered by the live smoke test. */
#include "test.h"
#include <pulse/pulseaudio.h>
#include <setjmp.h>
#include <string.h>
#include <time.h>

#define pa_threaded_mainloop_new        fake_ml_new
#define pa_threaded_mainloop_get_api    fake_ml_api
#define pa_threaded_mainloop_start      fake_ml_int
#define pa_threaded_mainloop_stop       fake_ml_void
#define pa_threaded_mainloop_free       fake_ml_void
#define pa_threaded_mainloop_lock       fake_lock
#define pa_threaded_mainloop_unlock     fake_unlock
#define pa_threaded_mainloop_wait       fake_wait
#define pa_threaded_mainloop_signal     fake_signal
#define pa_context_new                  fake_ctx_new
#define pa_context_set_state_callback   fake_ctx_cb
#define pa_context_connect              fake_ctx_connect
#define pa_context_get_state            fake_ctx_state
#define pa_context_errno                fake_ctx_errno
#define pa_context_disconnect           fake_ctx_void
#define pa_context_unref                fake_ctx_void
#define pa_stream_new                   fake_stream_new
#define pa_stream_set_state_callback    fake_stream_cb
#define pa_stream_set_write_callback    fake_write_cb
#define pa_stream_set_underflow_callback fake_underflow_cb
#define pa_stream_connect_playback      fake_connect
#define pa_stream_get_state             fake_stream_state
#define pa_stream_writable_size         fake_writable
#define pa_stream_write                 fake_write
#define pa_stream_set_buffer_attr       fake_set_attr
#define pa_stream_drain                 fake_drain
#define pa_stream_unref                 fake_stream_unref
#define pa_operation_unref              fake_op_unref
#define clock_gettime                   fake_clock
#define pa_strerror(e)                  ((void)(e), "")
#define ui_term_read_key                fake_read_key
#define keys_dispatch                   fake_dispatch
#define render_chunk                    fake_render
#define render_first                    fake_render_first
#define audio_play                      test_audio_play
#define atexit(f)                       ((void)(f))
#define ui_install_signal_handlers      fake_handlers

#define CHUNK (1024 * 4)
static int ml, ctx, st, op;             /* the handles are their addresses */
static jmp_buf done;
static int locked, unlocked_calls, wrong_clock;
static pa_usec_t now_us;
static uint32_t queued;                 /* bytes the server holds */
static pa_buffer_attr attr;
static pa_stream_flags_t flags;
static int attr_sets, writes, firsts;
static pa_stream_notify_cb_t on_underflow;
static void *underflow_data;
static char log_[64]; static int log_n; /* w wait, k keys, r render, s send */
static void (*each_write)(int n);       /* the test's script */

static void note(char c) { if (log_n < 63) log_[log_n++] = c; }
static void need_lock(void) { unlocked_calls += !locked; }

static pa_threaded_mainloop *fake_ml_new(void) { return (void *)&ml; }
static pa_mainloop_api *fake_ml_api(pa_threaded_mainloop *m) { (void)m; return NULL; }
static int fake_ml_int(pa_threaded_mainloop *m) { (void)m; return 0; }
static void fake_ml_void(pa_threaded_mainloop *m) { (void)m; }
static void fake_lock(pa_threaded_mainloop *m) { (void)m; locked = 1; }
static void fake_unlock(pa_threaded_mainloop *m) { (void)m; locked = 0; }
static void fake_signal(pa_threaded_mainloop *m, int w) { (void)m; (void)w; }
static pa_context *fake_ctx_new(pa_mainloop_api *a, const char *n) { (void)a; (void)n; return (void *)&ctx; }
static void fake_ctx_cb(pa_context *c, pa_context_notify_cb_t cb, void *u) { (void)c; (void)cb; (void)u; }
static int fake_ctx_connect(pa_context *c, const char *s, pa_context_flags_t f, const pa_spawn_api *a) { (void)c; (void)s; (void)f; (void)a; return 0; }
static pa_context_state_t fake_ctx_state(const pa_context *c) { (void)c; return PA_CONTEXT_READY; }
static int fake_ctx_errno(const pa_context *c) { (void)c; return 0; }
static void fake_ctx_void(pa_context *c) { (void)c; }
static pa_stream *fake_stream_new(pa_context *c, const char *n, const pa_sample_spec *s, const pa_channel_map *m) { (void)c; (void)n; (void)s; (void)m; return (void *)&st; }
static void fake_stream_cb(pa_stream *s, pa_stream_notify_cb_t cb, void *u) { (void)s; (void)cb; (void)u; }
static void fake_write_cb(pa_stream *s, pa_stream_request_cb_t cb, void *u) { (void)s; (void)cb; (void)u; }
static void fake_underflow_cb(pa_stream *s, pa_stream_notify_cb_t cb, void *u) { (void)s; on_underflow = cb; underflow_data = u; }
static int fake_connect(pa_stream *s, const char *d, const pa_buffer_attr *a, pa_stream_flags_t f, const pa_cvolume *v, pa_stream *y) {
    (void)s; (void)d; (void)v; (void)y;
    attr = *a;
    flags = f;
    return 0;
}
static pa_stream_state_t fake_stream_state(const pa_stream *s) { (void)s; return PA_STREAM_READY; }
static size_t fake_writable(const pa_stream *s) {
    (void)s;
    need_lock();
    return queued < attr.tlength ? attr.tlength - queued : 0;
}
/* Waiting lets the server play 10 ms, or what there is. */
static void fake_wait(pa_threaded_mainloop *m) {
    (void)m;
    need_lock();
    note('w');
    now_us += 10000;
    queued -= queued < 1920 ? queued : 1920;
}
static int fake_write(pa_stream *s, const void *b, size_t n, pa_free_cb_t f, int64_t o, pa_seek_mode_t m) {
    (void)s; (void)b; (void)f; (void)o; (void)m;
    need_lock();
    note('s');
    queued += (uint32_t)n;
    writes++;
    each_write(writes);
    return 0;
}
static pa_operation *fake_set_attr(pa_stream *s, const pa_buffer_attr *a, pa_stream_success_cb_t cb, void *u) {
    (void)s; (void)cb; (void)u;
    need_lock();
    attr = *a;
    attr_sets++;
    return (void *)&op;
}
static pa_operation *fake_drain(pa_stream *s, pa_stream_success_cb_t cb, void *u) { (void)s; (void)cb; (void)u; return NULL; }
static void fake_stream_unref(pa_stream *s) { (void)s; }
static void fake_op_unref(pa_operation *o) { (void)o; }
/* The loop must ask for the clock that goes on while the computer sleeps. */
static int fake_clock(clockid_t id, struct timespec *t) {
    wrong_clock += id != CLOCK_BOOTTIME;
    t->tv_sec = (time_t)(now_us / 1000000);
    t->tv_nsec = (long)(now_us % 1000000) * 1000;
    return 0;
}
static int fake_read_key(char *c) { (void)c; note('k'); return 0; }
static void fake_handlers(void) { }
static int fake_dispatch(char c) { (void)c; return 0; }
static void fake_render(int16_t *b, uint32_t n) { (void)b; (void)n; note('r'); }
static void fake_render_first(int16_t *b, uint32_t n) { (void)b; (void)n; firsts++; note('r'); }

#include "../../audio_pulse.c"

static void play(void (*script)(int)) {
    ui_set_no_ui(1);
    each_write = script;
    now_us = 1000000000;
    queued = 0;
    attr_sets = writes = firsts = log_n = locked = unlocked_calls = 0;
    memset(log_, 0, sizeof log_);
    ran_dry = 0;                        /* audio_pulse.c's own */
    if (!setjmp(done)) test_audio_play();
}
static void starve(void) {
    queued = 0;
    if (on_underflow) on_underflow((pa_stream *)&st, underflow_data);
}
static double ms(uint32_t bytes) { return bytes / 192.0; }

static void ten(int n) { if (n == 10) longjmp(done, 1); }

TEST(pulse_starts_with_a_short_queue) {
    play(ten);
    ASSERT_BETWEEN(ms(attr.tlength), 40, 100);
    /* Without this the server adds a buffer of its own on top. */
    ASSERT_TRUE(flags & PA_STREAM_ADJUST_LATENCY);
    ASSERT_EQ(attr_sets, 0);
    ASSERT_EQ(firsts, 1);
    ASSERT_EQ(unlocked_calls, 0);
}

/* A key or note that comes while the loop waits must be in the very
   next chunk: wait, then keys, then render, then send. */
TEST(pulse_renders_after_the_wait) {
    play(ten);
    char *w = strrchr(log_, 'w');
    ASSERT_TRUE(w != NULL);
    ASSERT_TRUE(w && strcmp(w, "wkrs") == 0);
}

/* The queue is topped up whenever the server asks for anything, so
   after each send it holds all that was asked for. */
static int short_sends;
static void full(int n) {
    if (n > 5) short_sends += queued < attr.tlength;
    if (n == 40) longjmp(done, 1);
}
TEST(pulse_keeps_the_queue_full) {
    short_sends = 0;
    play(full);
    ASSERT_EQ(short_sends, 0);
}

static void one_underrun(int n) {
    if (n == 20) starve();
    if (n == 60) longjmp(done, 1);
}
TEST(pulse_underrun_lengthens_the_queue) {
    play(ten);
    uint32_t before = attr.tlength;
    play(one_underrun);
    ASSERT_EQ(attr_sets, 1);
    ASSERT_TRUE(attr.tlength > before);
    ASSERT_EQ(unlocked_calls, 0);
}

static void underruns(int n) {
    if (n % 40 == 0) starve();
    if (n == 2000) longjmp(done, 1);
}
TEST(pulse_queue_has_a_limit) {
    play(underruns);
    ASSERT_EQ(ms(attr.tlength), 512);
    ASSERT_EQ(attr_sets, 3);
}

/* Stopped with Ctrl-Z, or the computer slept: no queue would have been
   long enough, so it stays short. The report can come a little later. */
static void stopped(int n) {
    if (n == 20) { now_us += 5000000; queued = 0; }
    if (n == 23) starve();
    if (n == 60) longjmp(done, 1);
}
TEST(pulse_a_long_stop_does_not_lengthen_it) {
    play(stopped);
    ASSERT_EQ(attr_sets, 0);
    ASSERT_EQ(wrong_clock, 0);
}

int main(void) {
    return RUN_ALL();
}
