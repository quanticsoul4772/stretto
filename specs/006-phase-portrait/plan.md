# Implementation Plan: Phase portrait display

**Branch**: `123-phase-portrait` | **Date**: 2026-12-24 | **Spec**: [spec.md](spec.md)

## Summary

Replace `build_oscilloscope_grid` in ui.c with a square phase portrait of the low-passed mono signal, drawn in braille (ASCII when the terminal is not UTF-8), integer math only.

## Technical Context

- C99 in ui.c; GNU Make; no new dependencies. CI compiles with gcc 13, local WSL with an older gcc.
- Tests: tests/unit/test_ui.c and test_keys.c; CI coverage gate ui.c >= 92%.
- Linux (PulseAudio) and Windows (waveOut). Frames are built on the audio loop, about 47 per second. On Windows a console thread sends them.
- Limits: draw under 1 ms per frame; three size caps; the sound never waits for the display (FR-014): on Linux one frame = one write(), and if the terminal takes only part the rest gets at most 8 ms in all, then is dropped.

## Constitution Check

| Principle | Status |
|---|---|
| I Tiny binary | Gate: all caps. 324 B page headroom at last record; one extra 4 KB page is accepted (52 600 + 4 096 = 56 696 B of 57 344). |
| III Deterministic | Pass: integer only, audio path and goldens untouched. |
| VI Tests | Pass: tests written first and seen to fail; coverage gate kept. |
| VII No partial features | Pass: fallback, tests, texts and removal of old code in one change. |
| IX Cross-platform | Pass: Linux and Windows both handled. |
| II, IV, V, VIII, X | Pass: C only, rendered audio unchanged, stays in the ui module, comments say why. |

## Design

### Interface (ui.h)
- `void ui_draw_portrait(int16_t *buf, uint32_t frames, int late)` replaces `ui_draw_oscilloscope`. With `late` set the frame is built but not sent.
- `void ui_write_frame(const char *buf, int len)`: sends one frame; public for tests.
- `int ui_build_frame(char *out, const int16_t *signal, uint32_t frames, unsigned tw, unsigned th, int utf8)`: whole frame without sending it, for tests.
- `UI_FRAME_CAP` = 112 KB.

### State (static in ui.c)
Filter accumulator; 220 samples of history plus one buffer of filtered samples; running peak; dot brightness grid 240x240 (57 600 B); last square size.

### Each frame
1. mono = (L + R) >> 1; acc += mono - (acc >> 6); x = acc >> 6.
2. peak = max(largest |x| in this buffer, peak * 251 >> 8, floor).
3. Area rows as today (th >= 20: th - 6; th > 2: th - 2; else 1), at most 256. Columns min(tw, 120). Square side S = min(2 * columns, 4 * rows) dots, so at most 240.
4. If S changed, clear the grid. Every dot: v = v * 205 >> 8; below 64 becomes 0.
5. For each sample set the dot at (x now, x 220 earlier), both clamped to +/- peak, to 255.
6. Emit the status panel or row, then the square, centred both ways in that area. A cell takes its brightest dot: grey 232 + v * 23 / 255, written only when it changes. Empty cell: space. UTF-8: braille U+2800 + mask. Otherwise " .:-=+*#@" indexed by lit dots.

### Terminal
- Linux UTF-8 test: first non-empty of LC_ALL, LC_CTYPE, LANG contains UTF-8, utf-8, UTF8 or utf8.
- Windows: raw mode saves the output code page and sets UTF-8 (ASCII if that fails), and sets stdout to binary; restore mode undoes both.
- NO_COLOR keeps using ui_strip_sgr. Restore mode resets the colour, except with NO_COLOR.

### The sound never waits for the display
- Linux: raw mode makes stdin and stdout non-blocking. One deadline of 8 ms covers the whole frame, however little the terminal takes at a time; then the rest is dropped. The help overlay and the clear that takes it away are not dropped, because nothing repaints them: they stay queued, every pass of the audio loop sends what fits without waiting, and frames wait until all of it is out. After Ctrl-Z they are sent again from the start. Quitting waits until the clear is out; the sound has ended by then.
- Windows: a console thread in ui.c makes every console call in raw mode: frames, help overlay, clearing, keys, window size. The audio loop posts and collects under a critical section that is never held during a console call. A waiting frame is replaced by a newer one. Restore mode ends the thread first, and also runs on Ctrl+Break and when the window closes.
- Headless mode on Linux reads no keys. On Windows it still does: with nothing drawn, that check took at most 1.2 ms, also with text selected for 5 s (no gaps).
- A clean quit on Linux restores the terminal before it prints the resume line.
- audio_winmm.c passes `late` when the oldest queued buffer has already played; audio_pulse.c passes 0.

## Files
ui.c, ui.h, audio_winmm.c (call line only), audio_pulse.c (call line; restore before the resume line), main.c (--help), tests/unit/test_ui.c, tests/test_smoke_live.sh, scripts/windows_smoke.py, README.md, ARCHITECTURE.md, CHANGELOG.md, stretto.1, scripts/windows-smoke.md, scripts/midi-smoke.md, scripts/release-runbook.md, .specify/feature.json; comments only in Makefile and .github/workflows/ci.yml.

## Tests
Silence; full-scale input; braille bytes; ASCII fallback; NO_COLOR; 1 and 2 row terminals; 120 columns x very tall with guard bytes past UI_FRAME_CAP; trail fade; zoom floor and decay; UTF-8 environment test; wait capped on a full and on a slow output; late frame. Help overlay after a colour, and whole after a full output and in small pieces; clear after closing it on a full output; no key reading in headless mode; closed output; version in the panel. In tests/test_smoke_live.sh: colour reset on exit, with and without NO_COLOR (no audio needed), non-blocking stdout, quitting while paused with help open, help on a full terminal that is then read slowly, and help after Ctrl-Z. In scripts/windows_smoke.py: help overlay.

## Measuring the exit criteria
A program in the scratchpad includes ui.c and feeds it 60 s renders of seeds 1, 7, 42, 1234.
- Rows share: portrait rows with a lit cell / portrait rows, per frame at 80x24; median and 10th percentile.
- Zoom change: |peak - previous| / previous; 95th percentile.
- Draw time: worst frame at 120 columns, very tall. Terminal write time measured separately in a console window.
Builds run in a copy of the tree outside the checkout, so nothing there is overwritten.

## Order of work
1. Baseline: build and size origin/main.
2. Tests, then code.
3. Measure levels; ask for the silence floor; measure the criteria.
4. Try the Windows build in the classic console; ask about braille.
5. Texts.

## Risks
- The 95th-percentile 6% zoom target may fail because the peak rises at once. If any target fails, work stops and the numbers are shown.
- A worst-case frame is about 102 KB; a slow console could stall audio. Write time is reported. (It did; see The sound never waits for the display.)
- Local sizes can differ from CI's gcc 13 by 50-100 B.

## Decisions (Parallax scores; all chosen by the user)

| Decision | Chosen | Others |
|---|---|---|
| Shape | square 70 | fill width 35 |
| Fade codes | 256 greys 80 | truecolor 58, 16 colours 38 |
| Other texts | update all 66 | named three only 50, all but --help 27 |
| Draw function name | rename 66 | keep name 36 |
| Braille font | test first 72 | WT_SESSION check 60, document limit 42 |
| Linux UTF-8 test | env vars 68 | nl_langinfo 42 |
| Silence floor | measure first 72 | floor 1024 47, floor 256 42 |
| Cell grey | brightest 72 | average 38 |
| ASCII ramp | " .:-=+*#@" 86 | " .:-=+*%#" 68, " .+#@" 42 |
| Output buffer | worst case 90 | truncate 22 |
| Measuring program | scratchpad 68 | tests folder 34 |
| Zoom floor | 64 78 | 128 72, 192 40 |
| Windows unpacked exe size | leave it 60 | try a fix 40 |
| Partial frame write | wait for room 86 | drop the flag 24 |
| Linux linker padding | leave it 80 | trim code 20 |
| Maximized console stutter | record it 68 | find cause 42, fix in this change 24 |
| Faults from the second check | all but stall 86 | all and stall 52, commit as is 9 |
| Maximized stutter, after corrected timings | find cause 78 | listen again 33, keep for later 27 |
| Slow Windows writes | fix binary write 72 | fix both 58, time Windows Terminal 35, no colour on Windows 30 |
| How to write binary | binary mode 68 | WriteFile 40 |
| Remaining gaps | finish now 60 | hear Windows Terminal 50, add 3 greys 22 |
| Endless wait on Linux | capped wait in this change 84 | separate change 58, keep the unsent rest 38, leave it recorded 18 |
| Tests for the wait and the colour reset | pipe in test_ui, colour in the smoke script 78 | both in test_ui 35, both in the smoke script 30 |
| Skip a Windows frame when audio is behind | in this change (not scored) | leave it out, time it first |

The console thread was not one of the user's choices. It was added while meeting the user's rule that the display must never interrupt the sound, because skipping late frames alone left gaps (table below).

## Found during implementation

- At floor 256, seed 7 lit a median 55.6% of portrait rows; at 64 it lights 61.1%.
- The unpacked Windows exe grew from 127 488 to 402 944 bytes, in `.data` (apparently the new zero-filled arrays, among them two frame buffers). Packed it is 46 080 of 49 152 bytes.
- A classic console showed the braille dots, and had code page 437 and its input mode again after quitting.
- The partial-write fix moved the Linux data segment to a new page (3 120 B of headroom now).
- On Windows the key check waits for the console as long as a write does: up to 121 ms. A write and a key check together outlast the audio queue.
- `--no-ui` typed at a Linux terminal stopped the sound: the key check waited for a whole line. Present before this change, fixed here.
- In tests/test_smoke_live.sh, checks A and B sent stdout to /dev/null, so the synth ran headless and they tested nothing. They now use /dev/tty.
- In tests/test_smoke_live.sh the Ctrl-Z check read the terminal's name before the new shell had one; it now reads it a second later.

## Known problems

- Linux: on a terminal too slow for whole frames the lower rows update late or not at all.
- Linux: Ctrl-Z that lands between two writes of one frame can leave one garbled frame on return. During the wait itself the frame is dropped. Found by reading the code; not tested.
- Linux: quitting while the terminal is paused waits until it goes on, as with the old display. The sound has ended by then.
- Windows: a busy classic console shows fewer frames than are built (table below). scripts/windows_smoke.py does not check speed.

## Measured exit criteria (2026-12-24 and 25, local builds)

SC-003 was measured before the display was separated from the sound, which did not change the drawing code.

- SC-001: golden and multi-seed tests pass; no golden changed.
- SC-002: Windows packed 46 080 of 49 152 B; Linux packed 32 188 of 34 816 B; Linux stripped 56 704 of 57 344 B.
- SC-003 (80x24, 60 s), seeds 1, 7, 42, 1234: median rows lit 66.7, 61.1, 61.1, 66.7%; 10th percentile 44.4, 44.4, 33.3, 44.4%; zoom change p95 5.41, 2.63, 5.60, 2.97%.
- SC-004: not met at the maximum elapsed time when the computer is busy. Back to back, every frame can be drawn in at most 0.23 ms, and the longer draws are other work interrupting it. At the real pace on Windows two draws of 4.5 and 4.7 ms are not explained (see Draw time).
- SC-005: test passes at 120 columns and 10 000 rows.
- SC-006: test_ui 33/33, 265 unit tests in all; ui.c coverage 92.93% of 467 lines (gate 92). Zig coverage not run (no kcov); no Zig file changed. Skipped here: live MIDI smoke (no snd-seq-dummy), zsh completion check (no zsh).
- SC-007: Linux and Windows builds pass; their audio output matches byte for byte.
- SC-008: README, ARCHITECTURE and CHANGELOG describe the new display.
- SC-009: met; see the next section.

## Gaps in the sound (2026-12-24)

Seed 7, 60 s of music, real playback, classic Windows console. The first two runs of each kind were made while other programs kept the computer busy; the third, of the shipped code only, after the review fixes and with less load. Counters were added to a copy of the audio loop. A gap is counted when all four Windows buffers had played before the next one was ready; on Linux it is a PulseAudio underflow.

| Windows | gaps | longest gap | frames shown of 2 812 |
|---|---|---|---|
| 189x51, before (binary write, no skip) | 2 753 | 196 ms | all, but 60 s took 227 s; the second run was stopped after 260 s |
| 189x51, late frames skipped | 450, 484 | 175, 220 ms | 859, 820 |
| 189x51, console thread (shipped) | 0, 0, 0 | none | 696, 712, 1 857 |
| 120x40, before (binary write, no skip) | 2 459, 1 873 | 133, 85 ms | all, but 60 s took 169 and 128 s |
| 120x40, late frames skipped | 152, 29 | 71, 55 ms | 1 319, 1 740 |
| 120x40, console thread (shipped) | 0, 0, 0 | none | 1 017, 1 726, 1 747 |
| 120x40, text selected for 5 s, late frames skipped | 42 | 5 016 ms | |
| 120x40, text selected for 5 s, console thread (shipped) | 0, 0 | none | |

| Linux build through WSL | underflows | frames cut at 8 ms |
|---|---|---|
| 189x51 | 0, 0, 0 | 1 534, 1 381, 278 of 2 812 |
| 120x40 | 0, 0, 0 | 795, 283, 39 of 2 812 |
| 120x40, Ctrl-S for 5 s | 0, 0 | 245 of 800, 186 of 1 200 |

- A longer cap does not help: at 189x51, 1 400 frames each, 8, 12 and 16 ms cut 365, 435 and 436 frames. So 8 ms stays. In the last runs 99% of the frames held the loop for at most 7.2 ms, the longest for 8.1 ms, scheduling included.
- With the console thread the audio loop spent at most 4.2 ms on a frame, while single console writes took up to 185 ms (4 964 ms with text selected).
- These counts are not a hearing test, and native Linux terminals were not timed.

Linux build through WSL again, with the queued help overlay (2026-12-25): 60 s each on a pseudo-terminal.

| Linux | underflows | frames cut of those sent |
|---|---|---|
| 120x40, read at once, two runs | 0, 0 | 0, 0 of 2 812 |
| 189x51, read at once, two runs | 0, 0 | 0, 0 of 2 812 |
| 189x51, read at 150 KB/s | 0 | 2 157 of 2 812 |
| 120x40, Ctrl-S for 5 s | 0 | 234 of 2 812 |
| 189x51, read at 150 KB/s, help opened and closed five times | 0 | 778 of 1 671; the overlay arrived whole all five times |

Windows Terminal 1.25, shipped code, seed 7, 60 s, two runs each (2026-12-25). Maximized was 148x43 with the font in use.

| Windows Terminal | gaps | frames written of 2 812 | longest write |
|---|---|---|---|
| 120x40 | 0, 0 | 2 812, 2 812 | 1.2, 1.0 ms |
| 148x43 (maximized) | 0, 0 | 2 812, 2 812 | 1.1, 2.7 ms |

- Frames written are those handed to Windows Terminal; how many it painted was not measured.
- With text selected for 5 s (selection confirmed at the start and the end) there were no gaps, and all 650 frames were written.
- `?` opened and closed the help overlay. `q` ended the program in 0.4 s with exit code 0 and printed the resume line. Ctrl+Break ended it too. Code page 437 was back after both.

## Draw time (2026-12-25)

Every draw timed twice, elapsed and CPU time of its thread, without the write: 120 columns, 10 000 rows, trails built up, release flags. The same 2 812 frames were drawn in ten passes, so a frame that is slow because of the code would be slow in every pass. As a control, a fixed piece of arithmetic of 0.2 to 0.3 ms was timed after each draw. Run once on a busy computer and once on a quieter one.

| | slowest frame, best of ten passes | draws over 1 ms, of 28 120 | the same for the control |
|---|---|---|---|
| Linux (WSL), noise, busy | 0.17 ms | 793, up to 27 ms | 970, up to 12 ms |
| Linux (WSL), music, busy | 0.21 ms | 785, up to 12 ms | 1 368, up to 12 ms |
| Windows, noise, busy | 0.23 ms | 162, up to 31 ms | 243, up to 28 ms |
| Windows, music, busy | 0.22 ms | 64, up to 32 ms | 161, up to 33 ms |
| Linux (WSL), noise, quieter | 0.14 ms | 0, longest 0.81 ms | 4, up to 2.9 ms |
| Linux (WSL), music, quieter | 0.13 ms | 2, up to 1.2 ms | 8, up to 2.1 ms |
| Windows, noise, quieter | 0.15 ms | 0, longest 0.55 ms | 2, up to 1.5 ms |
| Windows, music, quieter | 0.13 ms | 0, longest 0.46 ms | 0, longest 0.71 ms |

- In these runs the long draws are interruptions, not the drawing code: they come and go with the load, arithmetic that draws nothing is hit at least as often, and no frame was over 1 ms in more than 3 of ten passes.
- Windows counts CPU time only while the thread runs: the 31 ms draw used 0.26 ms. In the busy runs 2 of 56 240 draws used more than 1 ms of CPU, up to 3.4 ms; in the quieter ones none did.
- WSL is a virtual machine. When Windows interrupts it, Linux still counts the time as CPU time, so there the control is what tells the two apart.
- At the real pace, one noise frame every 21 ms: Linux, 4 runs, none of 11 248 draws over 1 ms, longest 0.76 ms. Windows, 8 runs, 96 of 22 496 over 1 ms, 90 of them in one busy run, longest 56 ms.
- Not explained: two of those 96 Windows draws also counted as CPU time, 4.5 and 4.7 ms. It did not happen again in ten later runs, four of them at the real pace, and back to back every frame was drawn in at most 0.23 ms.
- The drawing code was not changed.

## Terminal write time

Noise input, classic Windows console, trails building up, before the console thread. The old display's figures include building the frame.

| Case | p99 | max | largest frame |
|---|---|---|---|
| new, 120x40, Windows build | 264 ms | 621 ms | 16 KB |
| new, 120x40, Linux build through WSL | 296 ms | 449 ms | 16 KB |
| new, 189x51, text mode, 6 runs | 182-707 ms | 253-1099 ms | 26 KB |
| new, 189x51, binary mode, 2 runs | 83-359 ms | 122-1117 ms | 26 KB |
| 3 greys, text mode, 2 runs | 159-189 ms | 214-421 ms | 20 KB |
| 3 greys, binary mode, 2 runs | 77-86 ms | 113-158 ms | 20 KB |
| 40-row square, text mode, 1 run | 140 ms | 237 ms | 16 KB |
| ASCII with colour, text mode, 1 run | 157 ms | 260 ms | 22 KB |
| braille without colour, text mode, 1 run | 39 ms | 63 ms | 10 KB |
| ASCII without colour, text mode, 1 run | 32 ms | 45 ms | 5 KB |
| old, 189x51, Windows build, 7 runs | 50-218 ms | 72-626 ms | not recorded |

- Listening with music (seed 7, 90 s each), before the console thread and on a less busy computer: at 120x40 neither display had audible gaps; at 189x51 both did. About 85 ms of audio is queued when a frame is drawn, and as little as 21 ms just after a gap (read from audio_winmm.c).
- The old display was not timed at 120x40. Native Linux terminals were not measured, and Windows Terminal only later, with music (see Gaps in the sound). Colour made the largest difference, and text mode about doubled the p99. Whether the colour cost is the bytes or the colour changes was not separated.
