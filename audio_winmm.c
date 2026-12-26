#include "audio.h"
#include "mixer.h"
#include "ui.h"
#include "keys.h"
#include "arena.h"
#include "audio_midi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>
#include <mmsystem.h>

/* Three cycling buffers of BUFFER_FRAMES each (~21 ms at 48 kHz), 64 ms
   in all: what a key or note has to wait for. When one has played, the
   loop has the time of the other two to refill it: measured, it may be
   30 ms late. Delays of up to 31 ms were seen on a busy computer, which
   is why the loop also gets a higher priority below. With two buffers,
   16 ms late was already a gap. CALLBACK_EVENT means the
   main thread waits on a single event handle for buffer completion - no
   callback function needed. */
#define WAVE_BUFFERS 3
/* A buffer finishes every 21 ms. If none does, the loop still looks at the
   keys this often. */
#define KEY_WAIT_MS 100
static HWAVEOUT hwo;
static WAVEHDR  wave_hdrs[WAVE_BUFFERS];
static int16_t *wave_bufs[WAVE_BUFFERS];
static HANDLE   wave_event;

static void win_cleanup(void) {
    if (hwo) {
        for (int i = 0; i < WAVE_BUFFERS; i++) {
            if (wave_hdrs[i].lpData)
                waveOutUnprepareHeader(hwo, &wave_hdrs[i], sizeof(WAVEHDR));
        }
        waveOutReset(hwo);
        waveOutClose(hwo);
        hwo = NULL;
    }
    ui_term_restore_mode();
}

/* Prints the resume line and ends. A device that is gone or stuck is not
   closed: its driver might hang, and Windows cleans up anyway. */
static void leave(int code, int works) {
    if (!works) hwo = NULL;
    ui_term_restore_mode();
    fputs(ui_get_resume_line(), stderr);
    exit(code);
}

/* A failed write leaves the buffer marked as finished, or, the first time,
   as never started: the loop would spin or wait forever. */
static void submit(int i) {
    MMRESULT mr = waveOutWrite(hwo, &wave_hdrs[i], sizeof(WAVEHDR));
    if (mr == MMSYSERR_NOERROR) return;
    ui_term_restore_mode();
    fprintf(stderr, "stretto: the sound device is gone (waveOut error %u)\n",
            (unsigned)mr);
    leave(1, 0);
}

static void draw(int i) {
    if (!ui_get_no_ui() && !ui_help_visible()) {
        ui_draw_portrait(wave_bufs[i], BUFFER_FRAMES,
                         (wave_hdrs[i].dwFlags & WHDR_DONE) != 0);
    }
}

void audio_play(void) {
    if (!ui_get_no_ui()) {
        ui_term_raw_mode();
    }
    atexit(win_cleanup);
    /* Initial resume-line snapshot (seed + any CLI-flag params). No
       signal handlers on Windows - Ctrl-C arrives as keystroke 0x03
       through the 'q' path, which prints the line below; a hard
       console-kill in --no-ui mode prints nothing (documented). */
    keys_build_resume_line();

    WAVEFORMATEX wf;
    memset(&wf, 0, sizeof(wf));
    wf.wFormatTag      = WAVE_FORMAT_PCM;
    wf.nChannels       = 2;
    wf.nSamplesPerSec  = SAMPLE_RATE;
    wf.wBitsPerSample  = 16;
    wf.nBlockAlign     = (WORD)(wf.nChannels * wf.wBitsPerSample / 8);
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

    wave_event = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!wave_event) {
        fprintf(stderr, "stretto: CreateEvent failed\n");
        exit(1);
    }

    MMRESULT mr = waveOutOpen(&hwo, WAVE_MAPPER, &wf,
                              (DWORD_PTR)wave_event, 0, CALLBACK_EVENT);
    if (mr != MMSYSERR_NOERROR) {
        fprintf(stderr, "stretto: waveOutOpen failed (code %u)\n", (unsigned)mr);
        exit(1);
    }

    size_t buf_bytes = BUFFER_FRAMES * 2u * sizeof(int16_t);
    for (int i = 0; i < WAVE_BUFFERS; i++) {
        wave_bufs[i] = arena_alloc(buf_bytes);
        memset(&wave_hdrs[i], 0, sizeof(WAVEHDR));
        wave_hdrs[i].lpData         = (LPSTR)wave_bufs[i];
        wave_hdrs[i].dwBufferLength = (DWORD)buf_bytes;
        waveOutPrepareHeader(hwo, &wave_hdrs[i], sizeof(WAVEHDR));
    }

    /* Prime all the buffers and submit them so playback starts
       immediately. */
    for (int i = 0; i < WAVE_BUFFERS; i++) {
        if (i == 0) render_first(wave_bufs[i], BUFFER_FRAMES);
        else        render_chunk(wave_bufs[i], BUFFER_FRAMES);
        submit(i);
    }

    /* With every processor busy this thread otherwise waits its turn too
       long, and the sound has gaps. It is busy for less than 2% of the time. */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    int next = 0;
    for (;;) {
        int works = 1;
        if (!(wave_hdrs[next].dwFlags & WHDR_DONE)) {
            DWORD r = WaitForSingleObject(wave_event, KEY_WAIT_MS);
            if (r == WAIT_FAILED) Sleep(KEY_WAIT_MS);   /* it did not wait */
            works = r == WAIT_OBJECT_0;
        }

        /* Keys after the wait, right before rendering: one that came
           meanwhile is then in this chunk, not in the one after it. */
        char ch;
        int pressed = 0;
        while (ui_term_read_key(&ch)) {
            pressed = 1;
            /* Last-built snapshot = state at the user's last action;
               covers interactive Ctrl-C too (arrives as keystroke 0x03
               through this path). */
            if (keys_dispatch(ch) == KEY_QUIT) leave(0, works);
        }
        if (!(wave_hdrs[next].dwFlags & WHDR_DONE)) {
            /* Not finished yet. Nothing is rendered, which would take the
               MIDI events: a full queue would lose Note Offs. A key may
               have changed the status lines or closed the help. */
            audio_midi_drain();
            if (pressed) draw(next);
            continue;
        }

        render_chunk(wave_bufs[next], BUFFER_FRAMES);
        submit(next);
        next = (next + 1) % WAVE_BUFFERS;
        draw(next);
    }
}
