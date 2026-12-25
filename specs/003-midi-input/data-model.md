# Data Model: 003-midi-input (MIDI Input)

**Date**: 2026-07-06 · **Branch**: `003-midi-input` · **Spec**: [spec.md](./spec.md) · **Plan**: [plan.md](./plan.md)

This document defines the data structures, relationships, and state transitions for the MIDI input feature. It is the Phase 1 output of `/speckit-plan` and the contract that `audio_midi.c`, `audio_midi_linux.c`, `audio_midi_winmm.c`, and the new `tests/unit/test_midi.c` will code against.

---

## Entity 1: `midi_event_t` (the single MIDI event record)

**Location**: `audio_midi.h`

**Definition**:
```c
typedef struct {
    uint8_t  type;     /* midi_event_type_t below; 0 = NONE/unused */
    uint8_t  channel;  /* 1..16 */
    uint8_t  key;      /* note number (Note On/Off), CC number (CC), or bend LSB bits 0-6 (PITCH_BEND) */
    uint8_t  value;    /* velocity (Note On), ignored (Note Off), CC value, or bend MSB bits 7-13 (PITCH_BEND) */
} midi_event_t;
```

**Size**: 4 bytes (uint8_t × 4). Natural alignment, no padding. Designed to be lock-free-safe on x86 (any naturally-aligned 4-byte access is atomic on x86).

**Validation rules**:
- `type ∈ {0..4}` (NONE + the four event types we support)
- `channel ∈ [1, 16]` (enforced at the drain's channel-range guard)
- `key ∈ [0, 127]`, `value ∈ [0, 127]` (the drain masks bend bytes to 7 bits)

**Lifecycle**: A `midi_event_t` is created by the platform callback (audio_midi_linux.c / audio_midi_winmm.c), written to the ring buffer, read by the audio thread, dispatched (translated into a `voice_pool_trigger_midi` / `voice_pool_release_midi` / `voice_adjust_cutoff` / etc. call), then dropped. The struct is **not retained** past the dispatch step.

**Enum**:
```c
enum {
    MIDI_EVENT_NONE       = 0,   /* unused slot marker */
    MIDI_EVENT_NOTE_ON    = 1,
    MIDI_EVENT_NOTE_OFF   = 2,
    MIDI_EVENT_CC         = 3,
    MIDI_EVENT_PITCH_BEND = 4    /* 072/FR-015; key=LSB, value=MSB */
};
/* (Amended 2026-07-11: this doc previously carried a stale 0/1/2
   numbering; audio_midi.h has always been the authoritative enum.) */
```

---

## Entity 2: `midi_input_device_t` (enumeration record)

**Location**: `audio_midi.h`

**Definition**:
```c
typedef struct {
    int32_t  index;       /* what --midi <N> takes: 0, 1, ... on Windows,
                             (client << 8) | port on Linux */
    char     name[64];    /* Human-readable device name; truncated if longer */
} midi_input_device_t;
```

**Size**: 68 bytes (4 + 64). Fits in a stack-allocated array for `--midi-list-devices` output (max ~32 devices practical).

**Relationships**: Each `midi_input_device_t.index` corresponds to one `midi_event_t` stream — the device at index N is the one whose events are enqueued to the ring buffer when `synth --midi N` is set.

**Lifecycle**: Created on demand by `audio_midi_list_devices(midi_input_device_t *out, int32_t *count)` which:
1. Calls the platform-specific enumerate function (`audio_midi_linux_list_devices` / `audio_midi_winmm_list_devices`)
2. Populates the output array
3. Sets `*count` to the populated length
4. Returns

The struct is **not retained** past the print step of `--midi-list-devices`.

**Platform-specific note**:
- Linux: ALSA sequencer enumerates all ports that can be read (`CAP_READ`) and are of type `MIDI_GENERIC`. The synth's own port can only be written to, so it is not among them.
- Windows: `midiInGetDevCaps` returns up to `midiInGetNumDevs()` devices; index is the 0-based positional index.

---

## Entity 3: `midi_queue_t` (the SPSC ring buffer)

**Location**: `audio_midi.h` (public type) + `audio_midi.c` (implementation)

**Definition**:
```c
#define MIDI_QUEUE_CAPACITY 256  /* power of two for fast & mask; per FR-040 */
#define MIDI_QUEUE_MASK     (MIDI_QUEUE_CAPACITY - 1)

typedef struct {
    midi_event_t events[MIDI_QUEUE_CAPACITY];  /* 256 × 4 = 1024 bytes; static (BSS) - see size note below */
    uint32_t     head;  /* producer-only write; consumer reads with __atomic_load_n(__ATOMIC_ACQUIRE) */
    uint32_t     tail;  /* consumer-only write; producer does not touch */
} midi_queue_t;
```

**Size**: 1024 + 4 + 4 = 1032 bytes. (Amended 2026-07-12: as-built the queue is a static in audio_midi.c - BSS-allocated, zero file bytes, the 128 KB arena untouched by MIDI; satisfies FR-040's "no `malloc`" without an arena draw. audio_midi.h's own "Updated 2026-07-06" note records the same.)

**SPSC invariants** (D3 decision):
- Single producer: the platform callback (Linux: ALSA-managed thread; Windows: midiInProc)
- Single consumer: the audio thread, inside `audio_midi_drain()` called at the start of every `render_chunk`
- Producer writes: `events[head & MASK] = ev; __atomic_store_n(&head, head + 1, __ATOMIC_RELEASE);`
- Consumer reads: `local_head = __atomic_load_n(&head, __ATOMIC_ACQUIRE); while (tail != local_head) { ev = events[tail & MASK]; dispatch(ev); tail++; } store tail back to struct (single-threaded, plain write)`
- No locks; no CAS; the acquire/release fence pair is sufficient for the x86 target (Constitution III v1.0.1).

**Overflow behavior**: If the consumer falls behind and `head - tail >= MIDI_QUEUE_CAPACITY`, the producer drops the new event (silently — no malloc, no fprintf from a callback). The dropped-event count is exposed via `audio_midi_drop_count()` for diagnostics; not surfaced in the UI in v1.

**Relationships**: One `midi_queue_t` per process. Reset by `audio_midi_init()`. Lives in the audio_midi.c module's static state (BSS-residing; no arena draw - see the size note above).

**State diagram**:
```
[UNINIT] --audio_midi_init()--> [READY] --audio_midi_open(N)--> [OPEN]
[OPEN]  --callback enqueue-->    [OPEN] (events in queue)
[OPEN]  --audio_midi_drain()-->  [OPEN] (events consumed)
[OPEN]  --audio_midi_close()-->  [READY]  (when --midi was runtime-only)
[OPEN]  --last device disconnects--> [OPEN_DEGRADED] (per Q3: thread exits; synth continues)
[OPEN_DEGRADED]  --audio_midi_close()--> [READY]
[READY] --audio_midi_open(N)-->  [OPEN] (re-arm)
[READY/OPEN] --process exit-->   [UNINIT] (no explicit shutdown needed; arena reset on process exit)
```

---

## Entity 4: `cc_map_entry_t` (the static CC → parameter mapping table)

**Location**: `audio_midi.h` (public type) + `audio_midi.c` (static table)

**Definition**:
```c
typedef enum {
    CC_TARGET_NONE = 0,         /* unassigned; CC is ignored */
    CC_TARGET_CUTOFF,            /* per-voice filter cutoff; call voice_adjust_cutoff(delta) */
    CC_TARGET_RESONANCE,         /* per-voice filter resonance; call voice_adjust_resonance(delta) */
    CC_TARGET_REVERB_WET,        /* reverb wet mix; call reverb_adjust_wet(delta) */
    CC_TARGET_DELAY_WET,         /* delay wet mix; call delay_adjust_wet(delta) */
    CC_TARGET_COMPRESSOR_THRESH, /* master compressor threshold; call compressor_adjust_threshold(delta) */
    CC_TARGET_SUSTAIN,           /* (Amended 2026-07-11, 065) CC#64 pedal: raw VALUE semantics, not (V-64)*scale */
    CC_TARGET_ALL_NOTES_OFF      /* (Amended 2026-07-11, 067) CC#123: Note Off per sounding note */
} cc_target_t;

typedef struct {
    uint8_t target;  /* a cc_target_t value: 0=unassigned, else target id.
                        (Amended 2026-07-12, 077: stored as uint8_t - the
                        enum type is int-sized, which made the struct 8 B
                        and CC_MAP 1024 B, double this spec's budget; all
                        enum values fit uint8_t and comparisons promote
                        back to int. The explicit _pad byte is gone.) */
    int8_t  scale;   /* 0 if target=NONE; else signed scale applied to (CC value - 64) */
} cc_map_entry_t;
```

**Size**: 2 bytes. The table is 128 entries × 2 bytes = 256 bytes in `.rodata` (Amended 2026-07-12, 077: was documented as 4 B/entry = 512 B; the shipped int-enum layout was actually 8 B/entry = 1024 B until the 077 pack brought it to 2 B/entry, inside the original 512 B budget).

**Static table** (`audio_midi.c`):
```c
static const cc_map_entry_t CC_MAP[128] = {
    /* 0..15: standard controllers */
    [0]  = { .target = CC_TARGET_NONE },                   /* Bank Select (MSB) */
    [1]  = { .target = CC_TARGET_CUTOFF,           .scale = +1  },  /* Mod Wheel */
    [7]  = { .target = CC_TARGET_COMPRESSOR_THRESH,.scale = +60 },  /* Channel Volume */
    [10] = { .target = CC_TARGET_NONE },                   /* Pan */
    ...
    [16] = { .target = CC_TARGET_NONE },                   /* General Purpose 1 - "all notes off" alias */
    [17] = { .target = CC_TARGET_NONE },                   /* General Purpose 2 */
    [19] = { .target = CC_TARGET_NONE },                   /* General Purpose 4 */
    [64] = { .target = CC_TARGET_SUSTAIN },                /* Sustain Pedal (065 amendment: raw VALUE semantics - >= 64 holds Note Offs per channel, < 64 flushes; not the (V-64)*scale delta) */
    [71] = { .target = CC_TARGET_RESONANCE,        .scale = +1  },  /* Resonance / Timbre */
    [74] = { .target = CC_TARGET_CUTOFF,           .scale = +1  },  /* Brightness / Cutoff */
    [91] = { .target = CC_TARGET_REVERB_WET,       .scale = +1  },  /* Reverb Send */
    [93] = { .target = CC_TARGET_DELAY_WET,        .scale = +1  },  /* Chorus / Delay Send (often used for delay) */
    [123]= { .target = CC_TARGET_ALL_NOTES_OFF },          /* All Notes Off (067): Note Off per sounding note; pedal-held survive. */
    /* ... all other indices: { .target = CC_TARGET_NONE } ... */
};
```

**Validation rules**:
- `target ∈ {CC_TARGET_NONE, ...}` (enum). Amended 2026-12-25: three targets no CC used (delay feedback, filter LFO depth, mutation rate; the last a stub) are gone, per Constitution VII
- `scale ∈ [-128, +127]` (int8_t)
- CCs with `target = CC_TARGET_NONE` are silently dropped

**Lifecycle**: Static compile-time constant. No runtime mutation in v1. (A future spec may add user-configurable mappings.)

**CC dispatch** (per FR-020, FR-021, FR-022):
- For a CC message with controller C, value V (consumed in the audio thread inside `audio_midi_drain()`):
  - **Channel filter** (per FR-004, M1 fix): if `--midi-channel N` is set (1..16) and the event's `channel` field != N, the event is silently dropped here, BEFORE the CC_MAP lookup. Default (`N=0`) means accept all channels.
  - `entry = CC_MAP[C]`
  - If `entry.target == CC_TARGET_NONE`: drop
  - Else: `delta = (V - 64) * entry.scale - applied[C]`, where `applied[C]` is what this controller has changed the parameter by so far (0 after `audio_midi_init()`). Nothing happens when delta is 0
  - Dispatch: call the appropriate `voice_adjust_cutoff(delta)` / `reverb_adjust_wet(delta)` / etc., then add to `applied[C]` what the parameter really changed by, which is less at the end of its range. (Amended 2026-12-25: until then every message added its whole delta again)
- Multiple CCs targeting the same parameter sum additively (per FR-022), because each controller remembers and moves only its own share.

**Channel filter placement rationale** (M1 fix): the filter runs in the **audio-thread consumer** (inside `audio_midi_drain()`), NOT in the producer-side platform callback. This honors FR-033 (the audio thread is the only consumer; the callback must not call into the audio thread directly) and keeps the producer side channel-agnostic — the ALSA / winmm callbacks enqueue every event they've parsed, regardless of `--midi-channel N`. The same channel filter applies uniformly to Note On (before `voice_pool_trigger_midi`), Note Off (before `voice_pool_release_midi`), and CC (before `CC_MAP[C]` lookup); the drain function is the single point where the filter is consulted so the three event-type paths commit to identical behavior.

---

## Entity 5: `voice_pool_trigger_midi` / `voice_pool_release_midi` (voice pool extension)

**Location**: `voice.h` (declarations) + `voice.c` (implementations)

**New fields on `Voice`** (per D4 decision):
```c
typedef struct {
    /* ... all existing fields ... */
    uint8_t trigger_key;       /* MIDI key 0..127 that started this voice; 0xFF = not a MIDI voice */
    uint8_t trigger_channel;   /* MIDI channel 1..16; 0 = not a MIDI voice */
} Voice;
```

**New declarations** (in `voice.h`):
```c
/* MIDI-triggered voice (non-role-scoped, polyphonic 11 with voice stealing, matches `N_VOICES` in `voice.h:8`).
   velocity 1..127; on velocity=0 the spec requires Note-Off behavior, so
   callers should dispatch to voice_pool_release_midi instead. */
void voice_pool_trigger_midi(uint8_t note, uint8_t velocity, uint8_t channel);

/* MIDI Note-Off: find the voice triggered with (key, channel) and request
   release. No-op if not found or already in release. */
void voice_pool_release_midi(uint8_t key, uint8_t channel);
```

**Implementation** (`voice.c`):

`voice_pool_trigger_midi`:
1. Walk all N_VOICES (= 11) voices. Pick the first one where `env_phase == ENV_OFF` (idle).
2. If none idle, pick the one with `env_phase == ENV_R` (release) and **maximum `env_time`** (longest in release, per Q1: `env_time` starts again at 0 in every envelope phase). This is the Q1 voice-stealing rule.
3. If none in release either, pick the voice that was triggered longest ago, whoever triggered it (Q1 fallback). `env_time` cannot tell, so `voice.zig` stamps every trigger - role, drum and MIDI - with a running number. (Steps 2 and 3 corrected 2026-12-25)
4. Call `voice_trigger()` on the chosen voice with `note` mapped to the active scale:
   - `scaled_note = SCALES[cur_scale][note % 7] + (note / 7 - 5) * 12` (per FR-010; octave offset clamped to [-2*12, +4*12] to keep the playable range reasonable; will be tuned empirically)
5. Set `voice->type = VOICE_FM` (per FR-010 — MIDI fixed at FM since external triggers are not on the 16-step Euclidean grid).
6. **Velocity scale via peak_normalize bypass** (refinement 2026-07-06 — the original spec text said "scale `env_amp` peak by `velocity / 127`" but `env_step` unconditionally overwrites `v->env_amp` from `ENV_PEAK = 32767` on every sample, so multiplying on `env_amp` directly is undone before it reaches the mix point). The correct mechanism: set `v->peak_window = 0` (disables the auto-normalizer for this voice's lifetime) and set `v->gain = clamp(velocity * 256 / 127, [64, PEAK_GAIN_MAX=1024])`. 8.8 fixed point: 256 = 1.0x, 1024 = 4.0x. At V=127 → `gain = 256` (1.0x of normalized peak); at V=64 → `gain ≈ 128` (0.5x); at V=1 → `gain = 64` (clamped; minimum audible). The 1.0x-normalized peak then sits at `ENV_PEAK * gain / 256 = 32767` (V=127) before the `>>3` mix divide in `voice_pool_mix()`. This produces per-voice peak amplitude proportional to MIDI velocity, satisfying FR-010's intent (V/127 amplitude scale clamped to a dynamic range) and the engine's pre-existing peak-normalize + `>>3` mix pipeline.
7. Set `voice->trigger_key = note` and `voice->trigger_channel = channel`.

`voice_pool_release_midi`:
1. Walk all N_VOICES voices. Find the first one where `trigger_key == key && trigger_channel == channel && env_phase != ENV_OFF`.
2. If found, set `env_phase = ENV_R; env_time = 0;` (matches the existing release path in `voice_trigger`'s `glide_advance` precedent and in `env_step`'s ENV_R case).
3. If `env_phase` is already `ENV_R`, no-op (per FR-013).
4. If no matching voice, no-op (per the spec's "Note Off for an unmatched key" edge case).

**State transitions** for a MIDI voice (amended 2026-07-11, 065 — gate semantics + CC#64):
```
[OFF (idle)]  --voice_pool_trigger_midi()--> [ENV_A (attack)]
[ENV_A]        --env_time >= attack_n-->      [ENV_D (decay)]  (non-drum)
[ENV_D]        --env_time >= decay_n-->       [ENV_D PARKED at sustain level]
                                              (MIDI-tagged voices HOLD here -
                                               a held key rings until Note Off;
                                               generative voices, trigger tags 0,
                                               keep the original auto-release
                                               into ENV_R)
[parked/any]   --voice_pool_release_midi()--> [ENV_R] (Note Off; pedal up)
[parked]       --voice_pool_hold_midi()-->    [parked, trigger_channel |= 0x80]
                                              (Note Off with CC#64 down: held)
[held]         --voice_pool_flush_sustained--> [ENV_R] (pedal up)
[ENV_R]        --env_time >= release_n-->     [OFF] (voice free)
```

CC#64 pedal state lives in `audio_midi.c` (`g_sustain_mask`, one bit per channel, audio-thread-only). Held voices are tagged with the high bit of `trigger_channel` (channels are 1..16, bit 7 free — zero struct growth, same trick as the D4 discriminator). Voice-stealing ignores the held tag (standard pedal behavior under pool pressure); a re-trigger by the generative scheduler resets the tags.

---

## Relationships summary

```
synth --midi [N]
  └─> audio_midi_open(N)
        └─> [platform] audio_midi_linux.c: snd_seq_open + pthread_create worker looping on snd_seq_event_input + per-event parse → audio_midi_enqueue (preflight correction 2026-07-06)
        └─> [platform] audio_midi_winmm.c: midiInOpen + midiInStart
              └─> callback: enqueue midi_event_t to midi_queue_t
                                          │
                                          ▼
                          render_chunk(buf, n)
                            └─> audio_midi_drain()
                                  ├─> CHANNEL FILTER (per FR-004, M1 fix): drop events whose channel != --midi-channel N (1..16; N=0 = accept all)
                                  ├─> NOTE_ON     → voice_pool_trigger_midi(note, vel, ch)
                                  ├─> NOTE_OFF    → voice_pool_release_midi(key, ch)
                                  └─> CC          → CC_MAP[C] → voice/reverb/delay/compressor adjust_*
```

---

## Field sizing summary (for memory budget verification)

| Structure | Size | Lifetime | Where |
|---|---|---|---|
| `midi_event_t` | 4 B | per event | stack/queue |
| `midi_input_device_t` | 68 B | per `--midi-list-devices` call | stack |
| `midi_queue_t` | 1032 B | process lifetime (static) | BSS (amended 2026-07-12; was "arena") |
| `CC_MAP[128]` | 256 B | process lifetime | `.rodata` (amended 2026-07-12, 077 pack; was 512 B) |
| `Voice.trigger_key` | +1 B per voice | per voice | BSS (voice pool) |
| `Voice.trigger_channel` | +1 B per voice | per voice | BSS (voice pool) |
| **Total MIDI-specific data** | **~1.4 KB** | — | — |

Well within the 128 KB arena budget (currently ~50-60 KB used by voice pool + reverb + delay). No impact on the existing memory budget.
