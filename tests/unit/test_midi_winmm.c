/* Unit tests for audio_midi_winmm.c, compiled here on Linux against
 * stand-ins for the midiIn calls (windows.h and mmsystem.h next to this file): no Windows
 * MIDI device is needed, and neither CI nor most desks have one. The
 * callback runs on the test's own thread. */
#include "test.h"
#include "../../audio_midi.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define _WIN32
#include "../../audio_midi_winmm.c"
#undef _WIN32

static UINT fake_devs;
static UINT fake_broken;        /* 1 + the id whose caps cannot be read */
static UINT fake_open_id;
static int  fake_open_fails, fake_is_open, fake_in_callback, fake_calls_inside;
static void (*fake_cb)(HMIDIIN, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);

/* Microsoft: "Applications should not call any multimedia functions
   from inside the callback function, as doing so can cause a deadlock." */
static MMRESULT called(void) {
    fake_calls_inside += fake_in_callback;
    return MMSYSERR_NOERROR;
}

UINT midiInGetNumDevs(void) { called(); return fake_devs; }

MMRESULT midiInGetDevCaps(DWORD_PTR id, MIDIINCAPS *caps, UINT size) {
    called();
    if (id >= fake_devs || id + 1 == fake_broken || size != sizeof *caps) return 2;
    snprintf(caps->szPname, sizeof caps->szPname, id == 1 ? "%081u" : "Keys %u",
             (unsigned)id);
    return MMSYSERR_NOERROR;
}

MMRESULT midiInOpen(HMIDIIN *h, UINT id, DWORD_PTR cb, DWORD_PTR inst, DWORD flags) {
    called();
    (void)inst;
    if (fake_open_fails || id >= fake_devs || flags != CALLBACK_FUNCTION) return 4;
    *h = (HMIDIIN)&fake_devs;
    fake_open_id = id;
    fake_is_open = 1;
    memcpy(&fake_cb, &cb, sizeof fake_cb);
    return MMSYSERR_NOERROR;
}

MMRESULT midiInStart(HMIDIIN h) { (void)h; return called(); }
MMRESULT midiInStop(HMIDIIN h)  { (void)h; return called(); }
MMRESULT midiInReset(HMIDIIN h) { (void)h; return called(); }
MMRESULT midiInClose(HMIDIIN h) { (void)h; fake_is_open = 0; return called(); }

static void message(UINT msg, DWORD_PTR p1) {
    fake_in_callback = 1;
    fake_cb((HMIDIIN)&fake_devs, msg, 0, p1, 0);
    fake_in_callback = 0;
}

static void with_devices(UINT n) {
    fake_devs = n;
    fake_broken = 0;
    fake_open_fails = 0;
}

TEST(winmm_list_two_devices) {
    midi_input_device_t devs[MIDI_LIST_DEVICES_CAP];
    int32_t n = 99;
    with_devices(2);
    ASSERT_EQ(audio_midi_winmm_list_devices(devs, &n), 0);
    ASSERT_EQ(n, 2);
    ASSERT_EQ(devs[0].index, 0);
    ASSERT_EQ(devs[1].index, 1);
    ASSERT_TRUE(strcmp(devs[0].name, "Keys 0") == 0);
    /* 81 characters, cut to 63 plus the NUL */
    ASSERT_EQ(strlen(devs[1].name), 63);
}

TEST(winmm_list_stops_at_the_cap) {
    midi_input_device_t devs[MIDI_LIST_DEVICES_CAP + 1];
    int32_t n = 0;
    memset(devs, 0x5A, sizeof devs);
    with_devices(40);
    ASSERT_EQ(audio_midi_winmm_list_devices(devs, &n), 0);
    ASSERT_EQ(n, MIDI_LIST_DEVICES_CAP);
    ASSERT_EQ(devs[31].index, 31);
    ASSERT_EQ((unsigned char)devs[32].name[0], 0x5A);
}

TEST(winmm_list_without_devices) {
    midi_input_device_t devs[MIDI_LIST_DEVICES_CAP];
    int32_t n = 99;
    with_devices(0);
    ASSERT_EQ(audio_midi_winmm_list_devices(devs, &n), 0);
    ASSERT_EQ(n, 0);
}

/* The index printed must stay the one --midi N opens. */
TEST(winmm_list_skips_an_unreadable_device) {
    midi_input_device_t devs[MIDI_LIST_DEVICES_CAP];
    int32_t n = 0;
    with_devices(3);
    fake_broken = 1;
    ASSERT_EQ(audio_midi_winmm_list_devices(devs, &n), 0);
    ASSERT_EQ(n, 2);
    ASSERT_EQ(devs[0].index, 1);
    ASSERT_EQ(devs[1].index, 2);
}

TEST(winmm_messages_reach_the_synth) {
    test_init_synth();
    voice_pool_init();
    with_devices(3);
    audio_midi_init(0);
    fake_calls_inside = 0;
    ASSERT_EQ(audio_midi_winmm_init(2), 0);
    ASSERT_EQ(fake_open_id, 2);
    message(MIM_DATA, 0x643C90);                /* note 60, velocity 100 */
    audio_midi_drain();
    ASSERT_TRUE(voice_pool_active_mask() != 0u);
    message(MIM_DATA, 0x003C80);
    message(MIM_DATA, 0xF8);                    /* clock: ignored */
    message(MIM_LONGDATA, 0);                   /* SysEx: out of scope */
    message(MIM_CLOSE, 0);
    ASSERT_EQ(fake_calls_inside, 0);
    audio_midi_drain();
    for (int i = 0; i < 40000; i++) voice_pool_mix();
    ASSERT_EQ(voice_pool_active_mask(), 0u);
    audio_midi_winmm_close();
    ASSERT_EQ(fake_is_open, 0);
    audio_midi_init(-1);
}

TEST(winmm_open_results) {
    with_devices(0);
    ASSERT_EQ(audio_midi_winmm_init(-1), -1);   /* nothing there */
    with_devices(2);
    ASSERT_EQ(audio_midi_winmm_init(5), -1);
    fake_open_fails = 1;
    ASSERT_EQ(audio_midi_winmm_init(-1), -2);   /* there, but in use */
    fake_open_fails = 0;
    ASSERT_EQ(audio_midi_winmm_init(-1), 0);    /* first device */
    ASSERT_EQ(fake_open_id, 0);
    ASSERT_EQ(audio_midi_winmm_init(1), 0);     /* closes and opens again */
    ASSERT_EQ(fake_open_id, 1);
    audio_midi_winmm_close();
    ASSERT_EQ(fake_is_open, 0);
}

int main(void) {
    return RUN_ALL();
}
