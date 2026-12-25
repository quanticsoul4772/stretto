/* Unit tests for audio_midi_linux.c against a stand-in ALSA sequencer:
 * no snd-seq kernel module is needed. The backend is compiled into this
 * file under other names, next to the real one in the object list. The
 * real sequencer is covered by tests/test_smoke_midi.sh. */
#include "test.h"
#include <alsa/asoundlib.h>
#include <pthread.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define snd_seq_open                   fake_open
#define snd_seq_close                  fake_close
#define snd_seq_set_client_name        fake_set_name
#define snd_seq_create_simple_port     fake_create_port
#define snd_seq_client_id              fake_client_id
#define snd_seq_connect_from           fake_connect
#define snd_seq_query_next_client      fake_next_client
#define snd_seq_query_next_port        fake_next_port
#define snd_seq_poll_descriptors_count fake_pfd_count
#define snd_seq_poll_descriptors       fake_pfds
#define snd_seq_event_input_pending    fake_pending
#define snd_seq_event_input            fake_input
#define audio_midi_linux_init          test_linux_init
#define audio_midi_linux_close         test_linux_close
#define audio_midi_linux_list_devices  test_linux_list

#define FIRST_CLIENT 20             /* one port each, 20, 21, ... */
static int fake_clients;
static int fake_refused;            /* bit n: connecting to client n fails */
static int fake_connects;
static int wake[2] = { -1, -1 };    /* one byte per event */
static snd_seq_event_t fake_events[64];
static unsigned fake_put, fake_got;

static int fake_open(snd_seq_t **s, const char *n, int d, int m) {
    (void)n; (void)d; (void)m;
    *s = (snd_seq_t *)&fake_clients;
    if (wake[0] < 0 && pipe(wake) != 0) return -1;
    return 0;
}
static int fake_close(snd_seq_t *s) { (void)s; return 0; }
static int fake_set_name(snd_seq_t *s, const char *n) { (void)s; (void)n; return 0; }
static int fake_create_port(snd_seq_t *s, const char *n, unsigned c, unsigned t) {
    (void)s; (void)n; (void)c; (void)t;
    return 0;
}
static int fake_client_id(snd_seq_t *s) { (void)s; return 128; }
static int fake_connect(snd_seq_t *s, int me, int client, int port) {
    (void)s; (void)me; (void)port;
    int n = client - FIRST_CLIENT;
    if (n < 0 || n >= fake_clients || (n < 31 && (fake_refused >> n & 1))) return -1;
    fake_connects++;
    return 0;
}
static int fake_next_client(snd_seq_t *s, snd_seq_client_info_t *i) {
    (void)s;
    int c = snd_seq_client_info_get_client(i) + 1;
    if (c < FIRST_CLIENT) c = FIRST_CLIENT;
    if (c >= FIRST_CLIENT + fake_clients) return -1;
    snd_seq_client_info_set_client(i, c);
    snd_seq_client_info_set_name(i, "Fake Keys");
    return 0;
}
static int fake_next_port(snd_seq_t *s, snd_seq_port_info_t *i) {
    (void)s;
    if (snd_seq_port_info_get_port(i) != 255) return -1;  /* -1 as a byte */
    snd_seq_port_info_set_port(i, 0);
    snd_seq_port_info_set_name(i, "Port");
    snd_seq_port_info_set_capability(i, SND_SEQ_PORT_CAP_READ);
    snd_seq_port_info_set_type(i, SND_SEQ_PORT_TYPE_MIDI_GENERIC);
    return 0;
}
static int fake_pfd_count(snd_seq_t *s, short e) { (void)s; (void)e; return 1; }
static int fake_pfds(snd_seq_t *s, struct pollfd *p, unsigned n, short e) {
    (void)s; (void)n; (void)e;
    p[0].fd = wake[0];
    p[0].events = POLLIN;
    return 1;
}
static int fake_pending(snd_seq_t *s, int fetch) {
    (void)s; (void)fetch;
    return (int)(__atomic_load_n(&fake_put, __ATOMIC_ACQUIRE) - fake_got);
}
static int fake_input(snd_seq_t *s, snd_seq_event_t **e) {
    char c;
    (void)s;
    if (read(wake[0], &c, 1) != 1) return -1;
    *e = &fake_events[fake_got++ % 64u];
    return 1;
}

#include "../../audio_midi_linux.c"

static void send_event(snd_seq_event_t e) {
    fake_events[fake_put % 64u] = e;
    /* The byte first: the worker reads one per event it sees counted. */
    (void)!write(wake[1], "e", 1);
    __atomic_store_n(&fake_put, fake_put + 1u, __ATOMIC_RELEASE);
}
static void send_note(int client) {
    snd_seq_event_t e = { .type = SND_SEQ_EVENT_NOTEON };
    e.source.client = (unsigned char)client;
    e.data.note.note = 60;
    e.data.note.velocity = 100;
    send_event(e);
}
static void send_cc(int cc, int value) {
    snd_seq_event_t e = { .type = SND_SEQ_EVENT_CONTROLLER };
    e.data.control.param = (unsigned)cc;
    e.data.control.value = value;
    send_event(e);
}
/* What the kernel tells us when a connected port goes away. */
static void send_unplug(int client) {
    snd_seq_event_t e = { .type = SND_SEQ_EVENT_PORT_UNSUBSCRIBED };
    e.data.connect.sender.client = (unsigned char)client;
    e.data.connect.dest.client = 128;
    send_event(e);
}
static void nap_ms(int ms) {
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}
/* Drain like the audio loop until a voice sounds, for up to 2 s. */
static int note_arrives(void) {
    for (int i = 0; i < 200; i++) {
        audio_midi_drain();
        if (voice_pool_active_mask() != 0u) return 1;
        nap_ms(10);
    }
    return 0;
}
static int worker_ends(void) {
    for (int i = 0; i < 200; i++) {
        if (!__atomic_load_n(&g_run, __ATOMIC_ACQUIRE)) return 1;
        nap_ms(10);
    }
    return 0;
}
static void start(int clients, int refused) {
    test_init_synth();
    voice_pool_init();
    fake_clients = clients;
    fake_refused = refused;
    fake_connects = 0;
    audio_midi_init(0);
}

TEST(linux_list_two_devices) {
    midi_input_device_t devs[MIDI_LIST_DEVICES_CAP];
    int32_t n = 99;
    fake_clients = 2;
    ASSERT_EQ(test_linux_list(devs, &n), 0);
    ASSERT_EQ(n, 2);
    ASSERT_EQ(devs[0].index, 20 << 8);
    ASSERT_EQ(devs[1].index, 21 << 8);
    ASSERT_TRUE(strcmp(devs[1].name, "Fake Keys Port") == 0);
}

TEST(linux_list_stops_at_the_cap) {
    midi_input_device_t devs[MIDI_LIST_DEVICES_CAP + 1];
    int32_t n = 0;
    memset(devs, 0x5A, sizeof devs);
    fake_clients = 40;
    ASSERT_EQ(test_linux_list(devs, &n), 0);
    ASSERT_EQ(n, MIDI_LIST_DEVICES_CAP);
    ASSERT_EQ((unsigned char)devs[32].name[0], 0x5A);
}

/* FR-002: a keyboard that is there but cannot be connected is not a
   success. */
TEST(linux_open_counts_only_real_connections) {
    start(0, 0);
    ASSERT_EQ(test_linux_init(-1), -1);     /* nothing there */
    start(2, 3);
    ASSERT_EQ(test_linux_init(-1), -2);     /* there, none connected */
    start(2, 1);
    ASSERT_EQ(test_linux_init(-1), 0);
    ASSERT_EQ(fake_connects, 1);
    test_linux_close();
    start(2, 0);
    ASSERT_EQ(test_linux_init(21 << 8), 0);
    ASSERT_EQ(fake_connects, 1);
    test_linux_close();
    ASSERT_EQ(test_linux_init(99 << 8), -1);
    audio_midi_init(-1);
}

/* FR-034: losing one of two keyboards leaves the other one working; the
   thread ends with the last one, and knob values stay. */
TEST(linux_unplugging_one_keyboard_keeps_the_other) {
    start(2, 0);
    voice_set_cutoff(80);
    ASSERT_EQ(test_linux_init(-1), 0);
    send_cc(1, 100);
    send_unplug(20);
    send_note(21);
    ASSERT_TRUE(note_arrives());
    ASSERT_TRUE(__atomic_load_n(&g_run, __ATOMIC_ACQUIRE));
    ASSERT_EQ(voice_get_cutoff(), 80 + 36);
    send_unplug(21);
    ASSERT_TRUE(worker_ends());
    audio_midi_drain();
    ASSERT_EQ(voice_get_cutoff(), 80 + 36);
    test_linux_close();
    audio_midi_init(-1);
}

int main(void) {
    return RUN_ALL();
}
