# MIDI smoke runbook

Checks of `--midi` by hand, on a real keyboard. `make test-smoke` checks the
same path without one, on Linux: it sends a note through the kernel's MIDI
loopback and finds it in the recorded sound (`tests/midi_live.py`). CI runs
that on every PR.

Capability: [specs/003-midi-input/spec.md](../specs/003-midi-input/spec.md).
Flags: [contracts/cli.md](../specs/003-midi-input/contracts/cli.md).

## 1. Before you start

| Step | Command | Expected |
|---|---|---|
| Build | `make` (Linux), `make win` (Windows, cross-compiled) | `synth` / `stretto.exe` |
| List devices | `./synth --midi-list-devices` | one `<index> <name>` line per device, yours among them |
| Automated tests | `make test test-unit test-smoke` | no `FAIL` |

Linux needs `libasound2-dev` to build and `alsa-utils` for the tools below.

macOS is not supported: Stretto has no CoreMIDI or CoreAudio backend, and
Homebrew's `alsa-lib` is for Linux only.

## 2. Linux, with a USB keyboard

```bash
./synth --midi-list-devices       # e.g. "5120 MPK mini 3 MPK mini 3 MIDI 1"
./synth --midi --no-ui            # or --midi 5120 for that one only
```

The index is `client * 256 + port` of the ALSA sequencer: 5120 is `20:0` in
`aconnect -l`. While Stretto runs, `aconnect -l` shows the connection to its
port "Stretto Input".

1. **Press keys.** Each one sounds at once, in the current scale. It does not
   sound as the key's own pitch (section 5): middle C plays A7, 3520 Hz.
2. **Hold and release.** A held key rings; it fades after release.
3. **Turn the mod wheel** (CC 1) all the way down and back to the middle. The
   filter closes and opens again. It starts at 200, above
   the range of 30..180 a knob can set, so turning up from there does nothing. (The music
   itself moves the filter too, after the first half minute or so.)
4. **Hold the sustain pedal** (CC 64) and release keys: they ring until the
   pedal goes up.
5. **Stop** with Ctrl-C. The exit code is 130, or 143 after `kill`.

If nothing sounds, look at what arrives: `aseqdump -p 20:0` prints the events
of that port. `amidi` is no substitute: it works on hardware ports (`hw:1,0`),
not on sequencer addresses, and `amidi -S` sends *to* the keyboard, not to
Stretto.

### Channel filter

`./synth --midi --midi-channel 1 --no-ui`: keys sound while the keyboard sends
on channel 1 and are silent on any other channel.

## 3. Linux, without a keyboard

```bash
sudo modprobe snd-seq-dummy       # Ubuntu: package linux-modules-extra-$(uname -r)
./synth --midi-list-devices       # "3584 Midi Through Midi Through Port-0"
./synth --midi --no-ui &
# A MIDI file with one note: middle C for a second.
printf 'MThd\0\0\0\6\0\0\0\1\0\140MTrk\0\0\0\15\0\220\74\177\201\100\200\74\0\0\377\57\0' > note.mid
aplaymidi -p 14:0 note.mid
kill %1
```

What is sent to `14:0` (Midi Through) comes out of it again, and Stretto
listens to it.

## 4. Windows

Install [loopMIDI](https://www.tobias-erichsen.de/software/loopmidi.html) and
add a port, or connect a keyboard. A sender such as
[MIDI-OX](http://www.midiox.com/) can play into the loopMIDI port.

```cmd
stretto.exe --midi-list-devices
stretto.exe --midi 0 --no-ui
```

The list shows inputs only. "Microsoft GS Wavetable Synth" is an output and
does not appear. `--midi` without a number opens the first device, not all.

Then the same checks as in section 2. Stop with Ctrl-C.

## 5. What a key plays

Seven neighbouring keys play the seven notes of the current scale, and every
seven keys go up an octave: note = scale degree `K % 7` + 12 x (`K / 7 - 5`,
kept within -2..+4). Middle C (key 60) is degree 4, three octaves up: A7
(3520 Hz), or G#7 in Locrian.

## 6. Controllers

A knob adds `(position - 64) x scale` to its parameter, so its middle changes
nothing. Two knobs on one parameter add up.

| CC | Name | Changes |
|---|---|---|
| 1 | Mod wheel | filter cutoff, up to 64 down / 63 up |
| 74 | Brightness | filter cutoff, the same, on top of CC 1 |
| 71 | Resonance | filter resonance, the same |
| 91 | Reverb send | reverb level, the same |
| 93 | Chorus / delay send | delay level, the same |
| 7 | Volume | compressor threshold, up to 3840 down / 3780 up |
| 64 | Sustain pedal | 64 and up holds released keys, below 64 lets go |
| 123 | All notes off | releases every key of the channel; held ones wait for the pedal |
| others | | ignored |

## 7. Unplugging (FR-034)

1. Start with `--midi`, play a note, turn the mod wheel down.
2. Pull the cable.
3. The music goes on, and the filter stays where the wheel left it.
4. Plug it in again: keys stay silent. Stretto does not reconnect; restart it.
5. Linux, with two keyboards: after pulling one, the other still plays.

`make test-smoke` checks 3 and 5 on Linux with virtual keyboards. Windows and
real cables are only checked by hand.

## 8. Exit codes

| Code | Meaning |
|---|---|
| 0 | `q`, or a list / help / render that worked |
| 1 | wrong arguments, or no MIDI device could be opened |
| 130 / 143 | ended by Ctrl-C / `kill` (Linux) |
| 139 | crashed: please report |
