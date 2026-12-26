#include "audio.h"
#include "mixer.h"
#include "ui.h"
#include "keys.h"
#include "arena.h"
#include "audio_midi.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <pulse/pulseaudio.h>

/* How much sound is queued, the server's own buffer included: what a key
   or note has to wait for. It starts short, and each time the server
   reports that it ran dry it doubles, up to the limit: three times. */
#define QUEUE_FRAMES      3072u     /* 64 ms */
#define QUEUE_MAX_FRAMES 24576u     /* 512 ms */
#define QUEUE_MAX_US    512000u
#define FRAME_BYTES          4u
/* A server asks for more several times in this time. If it does not (the
   sound device is suspended, the server hangs) the loop still looks at
   the keys this often. */
#define KEY_WAIT_US     100000u

/* Threaded-mainloop callbacks: each just signals the mainloop so
   the main thread can re-check stream/context state. */
static void pa_state_cb(pa_context *c, void *userdata) {
    (void)c;
    pa_threaded_mainloop_signal((pa_threaded_mainloop *)userdata, 0);
}
static void pa_stream_state_cb(pa_stream *s, void *userdata) {
    (void)s;
    pa_threaded_mainloop_signal((pa_threaded_mainloop *)userdata, 0);
}
static void pa_stream_write_cb(pa_stream *s, size_t length, void *userdata) {
    (void)s; (void)length;
    pa_threaded_mainloop_signal((pa_threaded_mainloop *)userdata, 0);
}

static void pa_timer_cb(pa_mainloop_api *a, pa_time_event *e,
                        const struct timeval *tv, void *userdata) {
    (void)a; (void)e; (void)tv;
    pa_threaded_mainloop_signal((pa_threaded_mainloop *)userdata, 0);
}

/* Written by the mainloop thread, which holds the mainloop lock then. */
static int ran_dry;
static void pa_underflow_cb(pa_stream *s, void *userdata) {
    (void)s; (void)userdata;
    ran_dry = 1;
}

/* Microseconds, the time the computer slept included: pa_rtclock_now()
   stands still then. */
static uint64_t clock_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static void restore_terminal(void) {
    ui_term_restore_mode();
}

/* The server or the device is gone. The terminal comes first: in raw mode
   stderr may be non-blocking, and a full terminal would swallow this.
   Called with the mainloop locked. */
static void lost(pa_threaded_mainloop *ml, pa_context *ctx) {
    const char *why = pa_strerror(pa_context_errno(ctx));
    pa_threaded_mainloop_unlock(ml);
    ui_term_restore_mode();
    fprintf(stderr, "stretto: no sound output (%s)\n%s",
            why, ui_get_resume_line());
    exit(1);
}

static void draw(int16_t *buf) {
    if (!ui_get_no_ui() && !ui_help_visible())
        ui_draw_portrait(buf, BUFFER_FRAMES, 0);
}

void audio_play(void) {
    /* --no-ui skips all terminal setup. Without the flag,
       ui_term_raw_mode itself degrades to headless when stdin or
       stdout is not a TTY (isatty check - parity with the Windows
       GetConsoleMode path), so redirected invocations run instead
       of dying on ENOTTY.

       atexit is registered BEFORE raw mode engages: restore_terminal
       no-ops until ui_term_raw_mode saves state, and registering
       first means the exit(1) paths inside raw-mode setup (fcntl
       failure after termios is already raw) still restore. The
       signal handlers cover the non-exit() deaths (Ctrl-C, SIGTERM,
       SIGQUIT, SIGHUP) that atexit can never see; they restore the
       terminal async-signal-safely and re-raise. Installed BEFORE
       raw mode engages, for the same reason atexit is registered
       first: a Ctrl-C landing inside raw-mode setup must already
       have the restoring handler, not the default disposition
       (which would kill the process with the terminal left raw).
       Installed in --no-ui mode too: with no terminal state saved
       the handler is a plain re-raise, so behavior there is
       unchanged. */
    atexit(restore_terminal);
    ui_install_signal_handlers();
    if (!ui_get_no_ui()) {
        ui_term_raw_mode();
    }
    /* Initial resume-line snapshot (seed + any CLI-flag params) so a
       session killed before its first keypress - including headless
       --no-ui runs - is still recallable via the signal handler. */
    keys_build_resume_line();

    /* Full pa_stream API with a threaded mainloop, matching what
       paplay does. pa_simple's internal helper thread was getting
       under-scheduled by WSLg; running PA's event loop in our own
       pa_threaded_mainloop with INTERPOLATE_TIMING +
       AUTO_TIMING_UPDATE flags avoids that. */
    pa_threaded_mainloop *ml = pa_threaded_mainloop_new();
    if (!ml) { fprintf(stderr, "pa: mainloop alloc\n"); exit(1); }

    pa_context *ctx = pa_context_new(pa_threaded_mainloop_get_api(ml), "stretto");
    pa_context_set_state_callback(ctx, pa_state_cb, ml);

    /* The two branches below are the ones an UNREACHABLE server hits
       (sync connect failure, or the async FAILED state - the usual
       path for a missing pipewire-pulse socket). Both print the
       legible no-server message; the later stream-setup branches stay
       terse (unreachable without a server). tests/test_cli.sh greps
       the "pipewire-pulse" substring - keep it if rewording. */
    if (pa_context_connect(ctx, NULL, 0, NULL) < 0) {
        fprintf(stderr,
            "stretto: cannot reach a PulseAudio/PipeWire server (%s)\n"
            "  on PipeWire systems, make sure the pipewire-pulse service is running\n"
            "  no audio server is needed to render: stretto --render 10 demo.wav --seed 42\n",
            pa_strerror(pa_context_errno(ctx)));
        exit(1);
    }
    if (pa_threaded_mainloop_start(ml) < 0) {
        fprintf(stderr, "pa: mainloop start\n");
        exit(1);
    }

    pa_threaded_mainloop_lock(ml);
    for (;;) {
        pa_context_state_t st = pa_context_get_state(ctx);
        if (st == PA_CONTEXT_READY) break;
        if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED) {
            fprintf(stderr,
                "stretto: cannot reach a PulseAudio/PipeWire server (%s)\n"
                "  on PipeWire systems, make sure the pipewire-pulse service is running\n"
                "  no audio server is needed to render: stretto --render 10 demo.wav --seed 42\n",
                pa_strerror(pa_context_errno(ctx)));
            exit(1);
        }
        pa_threaded_mainloop_wait(ml);
    }

    pa_sample_spec ss;
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = SAMPLE_RATE;
    ss.channels = 2;

    pa_stream *stream = pa_stream_new(ctx, "music", &ss, NULL);
    pa_stream_set_state_callback(stream, pa_stream_state_cb, ml);
    pa_stream_set_write_callback(stream, pa_stream_write_cb, ml);
    pa_stream_set_underflow_callback(stream, pa_underflow_cb, NULL);

    pa_buffer_attr ba;
    ba.maxlength = (uint32_t)-1;
    ba.tlength = QUEUE_FRAMES * FRAME_BYTES;
    ba.prebuf = (uint32_t)-1;
    ba.minreq = (uint32_t)-1;
    ba.fragsize = (uint32_t)-1;

    /* ADJUST_LATENCY makes tlength the whole delay. Without it the server
       puts a buffer of its own, nearly as long, on top. */
    if (pa_stream_connect_playback(stream, NULL, &ba,
            PA_STREAM_INTERPOLATE_TIMING | PA_STREAM_AUTO_TIMING_UPDATE |
            PA_STREAM_ADJUST_LATENCY,
            NULL, NULL) < 0) {
        lost(ml, ctx);
    }
    for (;;) {
        pa_stream_state_t sst = pa_stream_get_state(stream);
        if (sst == PA_STREAM_READY) break;
        if (sst == PA_STREAM_FAILED || sst == PA_STREAM_TERMINATED) lost(ml, ctx);
        pa_threaded_mainloop_wait(ml);
    }
    pa_time_event *timer = pa_context_rttime_new(
        ctx, pa_rtclock_now() + KEY_WAIT_US, pa_timer_cb, ml);
    pa_threaded_mainloop_unlock(ml);

    int16_t *buf = arena_alloc(BUFFER_FRAMES * 2 * sizeof(int16_t));
    size_t buf_bytes = BUFFER_FRAMES * 2u * sizeof(int16_t);

    uint64_t last = clock_us(), stopped = 0;
    void (*render)(int16_t *, uint32_t) = render_first;
    for (;;) {
        /* Wait first and render afterwards: a key or note that comes
           meanwhile is then in this chunk, not in the one after it. Any
           request is answered with a whole chunk; the server takes more
           than it asked for. Waiting until a whole one fits would leave
           up to a chunk of the short queue unused. */
        pa_threaded_mainloop_lock(ml);
        size_t room = pa_stream_writable_size(stream);
        if (room == 0) {
            pa_context_rttime_restart(ctx, timer, pa_rtclock_now() + KEY_WAIT_US);
            pa_threaded_mainloop_wait(ml);
            room = pa_stream_writable_size(stream);
        }
        if (room == (size_t)-1) lost(ml, ctx);
        /* Ctrl-Z, the computer slept, or the device was suspended: the
           longest queue would have run dry too, so that does not count.
           The report may come late. */
        uint64_t now = clock_us();
        if (now - last > QUEUE_MAX_US) stopped = now;
        if (room) last = now;
        if (room && ran_dry) {
            ran_dry = 0;
            if (now - stopped > QUEUE_MAX_US &&
                ba.tlength < QUEUE_MAX_FRAMES * FRAME_BYTES) {
                ba.tlength *= 2;
                pa_operation *op = pa_stream_set_buffer_attr(stream, &ba, NULL, NULL);
                if (op) pa_operation_unref(op);
            }
        }
        pa_threaded_mainloop_unlock(ml);

        char ch;
        int pressed = 0;
        while (ui_term_read_key(&ch)) {
            pressed = 1;
            if (keys_dispatch(ch) == KEY_QUIT) {
                pa_threaded_mainloop_lock(ml);
                pa_operation *op = pa_stream_drain(stream, NULL, NULL);
                if (op) pa_operation_unref(op);
                pa_threaded_mainloop_unlock(ml);
                pa_threaded_mainloop_stop(ml);
                pa_stream_unref(stream);
                pa_context_disconnect(ctx);
                pa_context_unref(ctx);
                pa_threaded_mainloop_free(ml);
                /* Last-built snapshot = state at the user's last
                   action (no rebuild: post-keypress mutate() drift is
                   deliberately not captured). Restored first: in raw
                   mode stderr may be non-blocking, and a full terminal
                   would swallow the line. */
                ui_term_restore_mode();
                fputs(ui_get_resume_line(), stderr);
                exit(0);
            }
        }

        if (room == 0) {
            /* Nothing is rendered, which would do this. If the events were
               left waiting, a full queue would lose Note Offs. */
            audio_midi_drain();
            /* No sound to draw with, but a key may have changed the status
               lines or closed the help. */
            if (pressed) draw(buf);
            continue;
        }

        render(buf, BUFFER_FRAMES);
        render = render_chunk;

        pa_threaded_mainloop_lock(ml);
        if (pa_stream_write(stream, buf, buf_bytes, NULL, 0, PA_SEEK_RELATIVE) < 0) {
            lost(ml, ctx);
        }
        pa_threaded_mainloop_unlock(ml);

        draw(buf);
    }
}
