/* audio_midi_winmm.c - Win32 midiIn backend.
 *
 * Init opens one device with midiInOpen(CALLBACK_FUNCTION). Windows then
 * calls midiInProc on a thread of its own for every message; it puts
 * Note On/Off, CC and pitch bend into the same SPSC ring the Linux
 * thread uses (research.md D2: there is no call to wait for input).
 *
 * The callback must not call any midiIn function: Microsoft documents
 * that as a possible deadlock. SysEx is out of scope (spec.md), so no
 * buffers are handed to the driver and none arrives.
 *
 * Status bytes count channels 0..15, midi_event_t 1..16: each parser
 * branch adds 1.
 *
 * Shutdown: audio_midi_winmm_close clears g_run, so that later callbacks
 * do nothing, then midiInStop, midiInReset, midiInClose. Only the tests
 * call it; the synth just exits.
 *
 * Unplugging (FR-034): no more messages arrive. Nothing is reopened, the
 * music plays on, and CC values stay.
 *
 * Compile guard: this .o is in Makefile's WIN_OBJS but not OBJS so
 * Linux builds never see any winmm symbols. The .c file pulls in
 * <windows.h> + <mmsystem.h> which CI's stock ubuntu runner cannot
 * satisfy on its own - WIN_OBJS is compiled via the cross-tool
 * x86_64-w64-mingw32-gcc (Makefile:55), and the link already pulls
 * -lwinmm because audio_winmm.c uses waveOut* (Makefile:63).
 */
#include "audio_midi.h"

#if defined(_WIN32) || defined(_WIN64)
#include <windows.h>
#include <mmsystem.h>  /* midiIn* */
#include <stdint.h>
#include <stdio.h>

static HMIDIIN g_hin = NULL;
/* Written and read with atomics, as in audio_midi_linux.c. */
static uint32_t g_run = 0u;
/* The device_index of the last successful init; -1 = first device. */
static int      g_current_device_index = -1;

static void CALLBACK midiInProc(HMIDIIN hMidiIn, UINT wMsg,
                                DWORD_PTR dwInstance, DWORD_PTR dwParam1,
                                DWORD_PTR dwParam2) {
    (void)hMidiIn;
    (void)dwInstance;
    (void)dwParam2;
    /* MIM_OPEN, MIM_CLOSE and the error messages need no answer. */
    if (wMsg != MIM_DATA || !__atomic_load_n(&g_run, __ATOMIC_ACQUIRE)) return;

    /* dwParam1 = short message:
         bits  0..7  = status
         bits  8..15 = data1 (key / CC#)
         bits 16..23 = data2 (velocity / value)
       dwParam2 = timestamp in ms (ignored - we use the
       audio thread's audio_midi_drain timing instead). */
    uint32_t raw = (uint32_t)dwParam1;
    uint8_t  status  = (uint8_t)(raw & 0xFFu);
    /* Data bytes are 7-bit by the MIDI spec; mask 0x7F (not
       0xFF) so a misbehaving driver can never hand the drain
       a CC number >= 128 (CC_MAP has exactly 128 entries). */
    uint8_t  data1   = (uint8_t)((raw >> 8)  & 0x7Fu);
    uint8_t  data2   = (uint8_t)((raw >> 16) & 0x7Fu);

    /* Clock, start/stop and the other system messages. */
    if (status >= 0xF0u) return;

    midi_event_t qev = {
        .type    = MIDI_EVENT_NONE,
        .channel = 0,
        .key     = 0,
        .value   = 0
    };
    switch (status & 0xF0u) {
        case 0x80u:  /* Note Off */
            qev.type    = MIDI_EVENT_NOTE_OFF;
            qev.channel = (uint8_t)((status & 0x0Fu) + 1u);
            qev.key     = data1;
            qev.value   = data2;
            break;
        case 0x90u:  /* Note On - V=0 -> NoteOff conversion happens
                        * in audio_midi.c's drain (FR-011), so
                        * we pass the raw velocity here. Same as
                        * audio_midi_linux.c's SND_SEQ_EVENT_NOTEON
                        * branch (no conversion at enqueue). */
            qev.type    = MIDI_EVENT_NOTE_ON;
            qev.channel = (uint8_t)((status & 0x0Fu) + 1u);
            qev.key     = data1;
            qev.value   = data2;
            break;
        case 0xB0u:  /* Control Change */
            qev.type    = MIDI_EVENT_CC;
            qev.channel = (uint8_t)((status & 0x0Fu) + 1u);
            qev.key     = data1;
            qev.value   = data2;
            break;
        case 0xE0u:  /* Pitch Bend (072/FR-015): data1 = LSB,
                        data2 = MSB per MIDI 1.0 - already the
                        packing midi_event_t carries, and both
                        bytes are 0x7F-masked above. */
            qev.type    = MIDI_EVENT_PITCH_BEND;
            qev.channel = (uint8_t)((status & 0x0Fu) + 1u);
            qev.key     = data1;
            qev.value   = data2;
            break;
        default:
            /* Poly AT (0xA0) / Program Change (0xC0) /
               Channel Pressure (0xD0) fall through; do NOT
               enqueue MIDI_EVENT_NONE (queue slots are
               precious). */
            return;
    }
    audio_midi_enqueue(&qev);
}

int audio_midi_winmm_init(int device_index) {
    /* The same device again is a no-op, another one closes and reopens. */
    if (g_hin != NULL && g_current_device_index == device_index) return 0;
    if (g_hin != NULL) audio_midi_winmm_close();

    /* device_index >= 0 is the raw device id (dense ordinal, same as
     * --midi-list-devices output). device_index < 0 (wildcard --midi)
     * opens the FIRST device: Win32 has no MIDI *input* mapper -
     * WAVE_MAPPER/MIDI_MAPPER exist for output only, and
     * midiInOpen((UINT)-1) fails with MMSYSERR_BADDEVICEID even with
     * hardware attached (the old code did exactly that). One handle =
     * one device on this backend, so Windows wildcard is
     * "first available device", not Linux's subscribe-to-all;
     * documented in --help / the man page. */
    UINT devid;
    if (device_index < 0) {
        if (midiInGetNumDevs() == 0) return -1;
        devid = 0;
    } else {
        UINT n = midiInGetNumDevs();
        if ((UINT)device_index >= n) return -1;
        devid = (UINT)device_index;
    }

    MMRESULT mr = midiInOpen(&g_hin, devid,
                             (DWORD_PTR)midiInProc, 0, CALLBACK_FUNCTION);
    if (mr != MMSYSERR_NOERROR) {
        g_hin = NULL;
        return device_index < 0 ? -2 : -1;
    }
    __atomic_store_n(&g_run, 1u, __ATOMIC_RELEASE);
    if (midiInStart(g_hin) != MMSYSERR_NOERROR) {
        audio_midi_winmm_close();
        return device_index < 0 ? -2 : -1;
    }
    g_current_device_index = device_index;
    return 0;
}

void audio_midi_winmm_close(void) {
    if (g_hin == NULL) return;
    __atomic_store_n(&g_run, 0u, __ATOMIC_RELEASE);
    midiInStop(g_hin);
    midiInReset(g_hin);
    midiInClose(g_hin);
    g_hin = NULL;
}

int audio_midi_winmm_list_devices(midi_input_device_t *out, int32_t *count) {
    *count = 0;
    UINT devs = midiInGetNumDevs();
    for (UINT i = 0; i < devs && *count < MIDI_LIST_DEVICES_CAP; i++) {
        MIDIINCAPS caps;
        /* A device that cannot be read is left out; the others keep the
           index that --midi N takes. */
        if (midiInGetDevCaps(i, &caps, sizeof caps) != MMSYSERR_NOERROR) continue;
        midi_input_device_t *d = &out[(*count)++];
        d->index = (int32_t)i;
        snprintf(d->name, sizeof d->name, "%.63s", caps.szPname);
    }
    return 0;
}

#endif
