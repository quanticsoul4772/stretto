/* audio_midi.h - cross-platform MIDI input interface (003-midi-input).
 *
 * Compilation unit selection: Linux picks audio_midi_linux.c (libasound
 * ALSA sequencer backend); Windows picks audio_midi_winmm.c (Win32
 * midiInProc backend). Both backends compile against this header with
 * no platform-specific #ifdef guards - the Makefile selects which
 * .o to include in OBJS / WIN_OBJS so the wrong backend is never
 * linked into the wrong binary. The static dispatch in audio_midi.c
 * picks the right runtime path via audio_midi_open() below.
 *
 * Architecture (per spec.md + data-model.md + research.md D1-D7):
 *   - SPSC ring buffer of midi_event_t (256 entries, BSS-allocated
 *     zero-init; no malloc, per FR-040 + Constitution Memory model.
 *     BSS zero-init preserves the --no-midi byte-identical path
 *     since audio_midi_drain early-returns on (g_enabled == 0).
 *     (Updated 2026-07-06: previously documented as arena-allocated
 *     but the arena mirror call was dropped by code-review Q1.)
 *   - Single producer: a pthread in audio_midi_linux.c, or the
 *     midiInProc callback in audio_midi_winmm.c.
 *   - Single consumer: audio thread, called from render_chunk via
 *     mixer.c. Reads head once per ~21 ms via __atomic_load_n.
 *   - Channel filter (per FR-004 + M1 fix) applied inside drain,
 *     BEFORE dispatch.
 *   - g_enabled opt-out path keeps --no-midi byte-identical to
 *     baseline (per FR-050 / FR-053 / Constitution III v1.0.1).
 */
#ifndef AUDIO_MIDI_H
#define AUDIO_MIDI_H

#include <stdint.h>

/* --- SPSC ring buffer sizes (FR-040 + data-model.md Entity 3) --- */
#define MIDI_QUEUE_CAPACITY      256   /* power-of-two for & MASK */
#define MIDI_QUEUE_MASK          (MIDI_QUEUE_CAPACITY - 1)

/* Most devices --midi-list-devices prints and wildcard --midi opens.
 * Callers of audio_midi_list_devices pass an array of this size. */
#define MIDI_LIST_DEVICES_CAP    32

/* --- Event type discriminator (data-model.md Entity 1) --- */
typedef enum {
    MIDI_EVENT_NONE   = 0,
    MIDI_EVENT_NOTE_ON    = 1,
    MIDI_EVENT_NOTE_OFF   = 2,
    MIDI_EVENT_CC         = 3,
    MIDI_EVENT_PITCH_BEND = 4   /* 072/FR-015: 14-bit bend packed as
                                   key = LSB (bits 0-6),
                                   value = MSB (bits 7-13);
                                   0..16383, center 8192 */
} midi_event_type_t;

/* --- Single MIDI event record (data-model.md Entity 1) --- */
typedef struct {
    uint8_t type;     /* midi_event_type_t; 0 = MIDI_EVENT_NONE / unused */
    uint8_t channel;  /* 1..16 per MIDI 1.0 spec */
    uint8_t key;      /* 0..127 (note number for Note On/Off, controller number for CC) */
    uint8_t value;    /* 0..127 (velocity for Note On, ignored for Note Off, value for CC) */
} midi_event_t;

/* --- --midi-list-devices row (data-model.md Entity 2) --- */
typedef struct {
    int32_t index;
    char    name[64];  /* truncated if longer */
} midi_input_device_t;

/* --- CC dispatch types (data-model.md Entity 4 + FR-020 / tasks.md T029) ---
 *
 * cc_target_t enumerates the synth parameters a CC can modulate.
 * The static CC_MAP[128] in audio_midi.c maps each CC number to a
 * target + scale. A knob at value V contributes (V - 64) * scale to
 * its parameter. CC_TARGET_NONE entries are silently dropped. The
 * parameters come first: audio_midi.c's CC_PARAMS is indexed by them.
 * Order as in data-model.md Entity 4. */
typedef enum {
    CC_TARGET_NONE = 0,                /* unassigned; CC is ignored */
    CC_TARGET_CUTOFF,                   /* voice_adjust_cutoff(delta) */
    CC_TARGET_RESONANCE,                /* voice_adjust_resonance(delta) */
    CC_TARGET_REVERB_WET,               /* reverb_adjust_wet(delta) */
    CC_TARGET_DELAY_WET,                /* delay_adjust_wet(delta) */
    CC_TARGET_COMPRESSOR_THRESH,        /* compressor_adjust_threshold(delta) */
    CC_TARGET_SUSTAIN,                  /* CC#64 pedal (065): raw VALUE
                                           semantics (>= 64 down, < 64 up),
                                           not the (V-64)*scale delta */
    CC_TARGET_ALL_NOTES_OFF             /* CC#123 (067): Note Off for every
                                           sounding voice on the channel;
                                           value byte deliberately ignored
                                           (MIDI defines it as 0 - liberal
                                           acceptance). */
} cc_target_t;

/* One entry of the static CC_MAP[128]. target=CC_TARGET_NONE means
 * silently dropped. scale is signed (int8) so the `(V-64)*scale`
 * delta can swing negative; for target=NONE, scale is 0 and ignored.
 * target holds a cc_target_t VALUE but is stored as uint8_t: the
 * enum type is int-sized, which made the struct 8 B and CC_MAP
 * 1024 B - double data-model.md's 512 B budget (the drift the old
 * comment documented). Packed to 2 B/entry, CC_MAP is 256 B, inside
 * the spec budget (077 size reclaim). All cc_target_t values fit
 * uint8_t; comparisons and switches promote back to int. */
typedef struct {
    uint8_t target;   /* a cc_target_t value */
    int8_t  scale;
} cc_map_entry_t;

/* --- Audio-thread-side API (audio_midi.c) --- */
void     audio_midi_init(int channel_filter);
int      audio_midi_open(int device_index);  /* 0; -1 no such device;
                                                -2 devices there, but none
                                                could be opened (index -1) */
void     audio_midi_close(void);
void     audio_midi_drain(void);          /* called from mixer.c render_chunk */
void     audio_midi_enqueue(const midi_event_t *ev);  /* producer-side */
int      audio_midi_list_devices(midi_input_device_t *out, int32_t *count);
uint32_t audio_midi_drop_count(void);

/* --- Platform backends (audio_midi_linux.c / audio_midi_winmm.c) --- */
int  audio_midi_linux_init(int device_index);
void audio_midi_linux_close(void);
int  audio_midi_linux_list_devices(midi_input_device_t *out, int32_t *count);

int  audio_midi_winmm_init(int device_index);
void audio_midi_winmm_close(void);
int  audio_midi_winmm_list_devices(midi_input_device_t *out, int32_t *count);

#endif /* AUDIO_MIDI_H */
