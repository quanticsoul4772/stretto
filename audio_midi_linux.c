/* audio_midi_linux.c - libasound ALSA sequencer backend.
 *
 * Init opens an input handle to "default", names the client "Stretto",
 * creates one port "Stretto Input" and connects it to one device
 * (--midi N) or to every listed one (--midi). One pthread polls for
 * 100 ms at a time and puts Note On/Off, CC and pitch bend into the SPSC
 * ring through audio_midi_enqueue(). Other events are dropped: the ring
 * has 256 slots, so MIDI_EVENT_NONE is never queued.
 *
 * ALSA counts channels 0..15, midi_event_t 1..16: each parser branch
 * adds 1.
 *
 * Shutdown: audio_midi_linux_close clears g_run and joins the thread,
 * which looks at it at least every 100 ms.
 *
 * Unplugging (FR-034): the kernel removes the connection and tells us
 * with PORT_UNSUBSCRIBED (sound/core/seq/seq_ports.c). PORT_EXIT and
 * CLIENT_EXIT go only to clients connected to System:Announce, which we
 * are not. The other keyboards go on; the thread ends with the last one.
 * Nothing is reopened, the music plays on, and CC values stay.
 *
 * Compile guard: this .o is in Makefile's OBJS but not WIN_OBJS so
 * Windows builds never see these symbols. The .c file pulls in
 * alsa/asoundlib.h + pthread.h + poll.h + string.h but only on
 * Linux. ci.yml installs libasound2-dev on stock Ubuntu runners so
 * the pkg-config gate in the Makefile becomes active (linker pulls
 * -lasound there) while dev boxes without libasound2-dev still
 * build partial artifacts (compile fails on missing header).
 */
#include "audio_midi.h"
#include <alsa/asoundlib.h>
#include <pthread.h>
#include <poll.h>
#include <stdint.h>

/* Reserve a fixed-size pollfd array so the worker is portable to
   both gcc and clang (no __builtin_alloca). A single SND_SEQ_OPEN_INPUT
   handle gives exactly 1 POLLIN fd; we leave a margin of 4 in case
   future expanded subscriptions add more. */
#define ALSA_MAX_PFDS   4
#define ALSA_POLL_MS  100

static snd_seq_t *g_seq   = NULL;
static int        g_port  = -1;
static pthread_t  g_thread;
/* atomic: cleared by audio_midi_linux_close to wake the worker; the
 * worker polls with __atomic_load_n / __ATOMIC_ACQUIRE; shutdown sets
 * with __atomic_store_n / __ATOMIC_RELEASE. Pairing honors the C11
 * acquire/release model in audio_midi.c's research.md D3. */
static uint32_t   g_run   = 0u;
static int        g_subs  = 0;     /* connected devices; the worker's
                                      once it runs */
/* Last device_index passed in to audio_midi_linux_init. -1 means
 * either "wildcard" or "never initialized". Same value on a
 * subsequent open is a no-op (idempotency); different value
 * triggers close-then-reopen. main.c is expected to call
 * audio_midi_close() between renders but the close-and-rebind
 * defensive path catches tests that don't. */
static int        g_current_device_index = -1;

static void *midi_worker(void *arg) {
    (void)arg;
    int npfd = snd_seq_poll_descriptors_count(g_seq, POLLIN);
    if (npfd <= 0 || npfd > ALSA_MAX_PFDS) return NULL;
    struct pollfd pfd[ALSA_MAX_PFDS];
    snd_seq_poll_descriptors(g_seq, pfd, npfd, POLLIN);

    /* Outer loop is the cooperative-shutdown gate (cleared by
       audio_midi_linux_close via the atomic g_run flag). Inner
       loop drains any events that the single poll wake exposed,
       guarded by snd_seq_event_input_pending() so snd_seq_event_input
       does not block mid-drain (research.md D1: blocking semantics,
       but per-event drain is non-blocking once poll() has fired). */
    while (__atomic_load_n(&g_run, __ATOMIC_ACQUIRE)) {
        if (poll(pfd, (nfds_t)npfd, ALSA_POLL_MS) <= 0) continue;
        while (snd_seq_event_input_pending(g_seq, 1) > 0) {
            snd_seq_event_t *ev = NULL;
            if (snd_seq_event_input(g_seq, &ev) < 0 || ev == NULL) break;

            midi_event_t qev = {
                .type    = MIDI_EVENT_NONE,
                .channel = 0,
                .key     = 0,
                .value   = 0
            };
            switch (ev->type) {
                case SND_SEQ_EVENT_NOTEON:
                    qev.type    = MIDI_EVENT_NOTE_ON;
                    qev.channel = (uint8_t)(ev->data.note.channel + 1);
                    qev.key     = (uint8_t)ev->data.note.note;
                    qev.value   = (uint8_t)ev->data.note.velocity;
                    break;
                case SND_SEQ_EVENT_NOTEOFF:
                    qev.type    = MIDI_EVENT_NOTE_OFF;
                    qev.channel = (uint8_t)(ev->data.note.channel + 1);
                    qev.key     = (uint8_t)ev->data.note.note;
                    qev.value   = (uint8_t)ev->data.note.velocity;
                    break;
                case SND_SEQ_EVENT_CONTROLLER:
                    qev.type    = MIDI_EVENT_CC;
                    qev.channel = (uint8_t)(ev->data.control.channel + 1);
                    qev.key     = (uint8_t)ev->data.control.param;
                    qev.value   = (uint8_t)ev->data.control.value;
                    break;
                case SND_SEQ_EVENT_PITCHBEND: {
                    /* 072/FR-015: ALSA delivers the bend pre-combined
                       and centered (-8192..8191) in control.value;
                       re-split into the wire LSB/MSB packing the
                       4-byte midi_event_t carries. */
                    int raw14 = (int)ev->data.control.value + 8192;
                    if (raw14 < 0)      raw14 = 0;
                    if (raw14 > 16383)  raw14 = 16383;
                    qev.type    = MIDI_EVENT_PITCH_BEND;
                    qev.channel = (uint8_t)(ev->data.control.channel + 1);
                    qev.key     = (uint8_t)(raw14 & 0x7F);
                    qev.value   = (uint8_t)(raw14 >> 7);
                    break;
                }
                case SND_SEQ_EVENT_PORT_UNSUBSCRIBED:
                    /* Not audio_midi_close(): that would join this very
                       thread. It is still called on the way out. */
                    if (--g_subs > 0) continue;
                    __atomic_store_n(&g_run, 0u, __ATOMIC_RELEASE);
                    return NULL;
                default:
                    /* Sysex / clock / active-sensing / program
                       change fall through; do NOT enqueue
                       MIDI_EVENT_NONE (queue slots are precious). */
                    continue;
            }
            audio_midi_enqueue(&qev);
        }
    }
    return NULL;
}

int audio_midi_linux_init(int device_index) {
    /* The same device again is a no-op, another one closes and reopens. */
    if (g_seq != NULL && g_current_device_index == device_index) return 0;
    if (g_seq != NULL) audio_midi_linux_close();

    snd_seq_t *seq = NULL;
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_INPUT, 0) < 0) return -1;
    if (snd_seq_set_client_name(seq, "Stretto") < 0) {
        snd_seq_close(seq);
        return -1;
    }
    int synth_port = snd_seq_create_simple_port(
        seq, "Stretto Input",
        SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_NO_EXPORT,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (synth_port < 0) {
        snd_seq_close(seq);
        return -1;
    }

    /* What to connect to. -1: everything --midi-list-devices shows. 0:
       the first of those (FR-002) - as an address it would be the
       kernel's System Timer, never a MIDI device. Else the address
       (client << 8) | port that the list prints. */
    midi_input_device_t devs[MIDI_LIST_DEVICES_CAP];
    int32_t n = 1;
    devs[0].index = device_index;
    if (device_index <= 0) {
        if (audio_midi_linux_list_devices(devs, &n) != 0) n = 0;
        if (device_index == 0 && n > 1) n = 1;
    }
    g_subs = 0;
    for (int i = 0; i < n; i++) {
        /* With --midi one that cannot be connected (in use, unplugged a
           moment ago) does not keep the others out. */
        if (snd_seq_connect_from(seq, synth_port, (devs[i].index >> 8) & 0xFF,
                                 devs[i].index & 0xFF) == 0) g_subs++;
    }
    if (g_subs == 0) {
        snd_seq_close(seq);
        return device_index < 0 && n > 0 ? -2 : -1;
    }

    g_seq  = seq;
    g_port = synth_port;
    g_current_device_index = device_index;

    __atomic_store_n(&g_run, 1, __ATOMIC_RELEASE);
    if (pthread_create(&g_thread, NULL, midi_worker, NULL) != 0) {
        snd_seq_close(seq);
        g_seq  = NULL;
        g_port = -1;
        g_current_device_index = -1;
        return -1;
    }
    return 0;
}

void audio_midi_linux_close(void) {
    if (g_seq == NULL) return;
    /* Per research.md D3: producer / shutdown flag is paired atomic.
       The worker's outer-loop acquire-load sees 0 within ~100 ms
       (one poll window); pthread_join then waits for the worker to
       actually exit. No race with snd_seq_close since the worker is
       already gone by the time we close the seq handle. */
    __atomic_store_n(&g_run, 0, __ATOMIC_RELEASE);
    pthread_join(g_thread, NULL);
    snd_seq_close(g_seq);
    g_seq  = NULL;
    g_port = -1;
}

int audio_midi_linux_list_devices(midi_input_device_t *out, int32_t *count) {
    /* Every port that can be read (CAP_READ) and is a general MIDI port
       (MIDI_GENERIC: keyboards and controllers, not synthesizers). init
       connects to exactly these for --midi. index is the address
       (client << 8) | port, which --midi N takes; name is "client port",
       cut to the struct's 64 bytes. */
    *count = 0;
    snd_seq_t *seq;
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_INPUT, 0) < 0)
        return -1;   /* no sequencer (no snd-seq module / container) */

    snd_seq_client_info_t *cinfo;
    snd_seq_client_info_alloca(&cinfo);
    snd_seq_client_info_set_client(cinfo, -1);
    int my_client = snd_seq_client_id(seq);
    while (snd_seq_query_next_client(seq, cinfo) >= 0
           && *count < MIDI_LIST_DEVICES_CAP) {
        int client = snd_seq_client_info_get_client(cinfo);
        if (client == my_client) continue;
        const char *cname = snd_seq_client_info_get_name(cinfo);
        snd_seq_port_info_t *pinfo;
        snd_seq_port_info_alloca(&pinfo);
        snd_seq_port_info_set_client(pinfo, client);
        snd_seq_port_info_set_port(pinfo, -1);
        while (snd_seq_query_next_port(seq, pinfo) >= 0
               && *count < MIDI_LIST_DEVICES_CAP) {
            unsigned int caps = snd_seq_port_info_get_capability(pinfo);
            unsigned int type = snd_seq_port_info_get_type(pinfo);
            if (!(caps & SND_SEQ_PORT_CAP_READ)) continue;
            if (!(type & SND_SEQ_PORT_TYPE_MIDI_GENERIC)) continue;
            int port = snd_seq_port_info_get_port(pinfo);
            midi_input_device_t *d = &out[*count];
            d->index = (int32_t)(((client & 0xFF) << 8) | (port & 0xFF));
            snprintf(d->name, sizeof d->name, "%s %s",
                     cname ? cname : "?",
                     snd_seq_port_info_get_name(pinfo));
            (*count)++;
        }
    }
    snd_seq_close(seq);
    return 0;
}
