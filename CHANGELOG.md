# Changelog

## Recent: when the sound goes away (131)

- **No sound asked for** (Linux: the device is suspended or the sound server hangs; Windows: a buffer never finishes): keys work, `q` and Ctrl-C included, and what they change is shown. Before, the synth did not react to any key.
- **The sound server is gone** (Linux): the synth prints `no sound output` with the reason and the resume line, after restoring the terminal, and exits 1. Before, the resume line was missing.
- **The sound device is gone** (Windows): the same, with `the sound device is gone`. Before, it kept one processor busy at high priority and ignored all keys.
- **MIDI without sound**: notes and controllers are taken while the device is suspended or stuck. Before, a long pause lost Note Offs, and notes could hang when the sound came back.
- Delays, queue sizes and rendered audio are unchanged.

## Recent: a key is heard sooner (130)

| From a key or note to its sound | before | now |
|---|---|---|
| Linux, PulseAudio without a sound card | 0.44 s, up to 0.57 s | 0.07 s, up to 0.08 s |
| Linux, a device with a fixed 100 ms buffer | 0.40 s | 0.23 s |
| Linux through WSLg | about 1 s | 0.1 to 0.3 s |
| Windows, a real key | 0.10 s, up to 0.12 s | 0.06 s, up to 0.08 s |

- **Linux**: the queue starts at 64 ms instead of 300 ms, and PulseAudio no longer adds up to 260 ms of its own. When the sound drops out, the queue doubles, up to 512 ms.
- **Windows**: three buffers instead of four. The audio thread has a higher priority, so a busy computer no longer causes gaps.
- **Both**: keys are read right before rendering, not after it. On Linux that also helps MIDI notes.
- **First sound**: about 1 seed in 40 begins with 1 to 4 s of silence. Live playback now skips that; renders are unchanged.
- **Tests**: the live test checks the delay of a key and of a note (150 ms), the first sound (1 s) and that the queue grows. The audio loops of both systems have unit tests.

## Recent: open points of the specs (128)

- **MIDI knobs have one position**: turning a knob up and back now ends where it started, and repeating a value changes nothing. Before, every message added its full amount again. Two knobs on one parameter still add up. Turning a cutoff knob up right after the start no longer closes the filter a little.
- **Voice stealing**: with all 11 voices busy a new key takes the one triggered longest ago. Before, it often took the newest.
- **Unplugging** (Linux): the other keyboards keep playing, and the MIDI thread ends with the last one.
- **`--midi`** exits with an error when there are devices but none can be connected. **`--midi-list-devices`** works on Windows, where it always said there were none.
- **Windows MIDI**: the callback no longer calls `midiIn*` functions, which Microsoft warns can deadlock. The SysEx buffers are gone.
- **Stricter arguments**: `--seed` takes digits only, up to 4294967295 (`-5`, `+5`, an empty or a too large value were accepted). `--midi ""` and `--midi 5x` are errors. A bad length for `--render` also prints the usage text.
- **Tests**: CI plays the synth in a virtual machine, sends it a Note On through the ALSA sequencer and finds the note in the recorded sound. `make test-smoke` is silent now and no longer ends a synth that it did not start. New unit tests cover both MIDI backends, and a check keeps `TODO` and `FIXME` out of the code.
- **Docs**: specs 001 and 003 match the code; the MIDI runbook is rewritten, its `amidi` commands could not have worked.

## Recent: CI actions on Node.js 24 (127)

GitHub is retiring Node.js 20 for actions. checkout moves to v7, upload-artifact to v7, download-artifact to v8, cache to v6 and setup-python to v7. An artifact whose checksum does not match now fails the run. setup-zig stays on v2: it has no version for Node.js 24 yet, and GitHub runs it on 24 anyway. The pinned sound-ci-helpers commit does not use Node.js.

## Recent: phase portrait display (123)

The live oscilloscope is replaced by a phase portrait of the audio.

- **What it draws**: the low-passed mono signal against itself 220 samples earlier, in a square centred in the first 120 columns, in braille, off-white fading through greys. The zoom follows the level and has a floor of 64.
- **Without UTF-8**: one ASCII character per cell. On Windows the console output code page is set to UTF-8 and restored on exit.
- **Unchanged**: status panel and row, help overlay, `NO_COLOR`, `--no-ui`, and rendered audio.
- **Interface**: `ui_draw_oscilloscope` is now `ui_draw_portrait`; it takes a third argument, set when the audio loop is behind: the frame is built but not sent. `ui_build_frame` builds a frame without sending it and `ui_write_frame` sends one.
- **The sound never waits for the display**: on Linux a frame the terminal takes only in part gets at most 8 ms more, then its rest is dropped. On Windows a console thread makes every console call, so a repaint or selected text no longer stops the audio, as it did with the oscilloscope. A slow or paused terminal shows fewer frames.
- **Fixed**: `--no-ui` typed at a Linux terminal stopped the sound, because the key check waited for a whole line; headless mode on Linux no longer reads keys (quit with Ctrl-C). Quitting on a full or paused Linux terminal could lose the `resume with:` line. Ctrl+Break on Windows now restores the console, also when it overlaps a quit or the window closing: the second one waits until the restore is finished.
- **Help overlay on Linux**: on a slow or paused terminal all of it now arrives once there is room, and closing it always clears it. It is also shown again after Ctrl-Z. The sound does not wait for either.
- **Output**: quitting resets the colour, except with `NO_COLOR`. On Windows a frame is written in binary mode. `utf-8` and `UTF8` locales count as UTF-8.

## Recent: the synth engine is Zig (087-111)

All nine synth-side modules are ported: density, chord_progression, motif, section, lsystem, effects, voice, gen and arena. Each `.h` is unchanged, every unit test passes without modification, and the golden hash is byte-identical throughout. gcc still compiles the remaining C and links every target, so GNU Make stays the build system - this is Zig objects linked by gcc, not a toolchain migration. (The release, Windows and debug links take one merged Zig object as of PR #215; the coverage and sanitizer trees still build the nine separately so the per-file coverage gate keeps working.) mixer, wav, ui, keys, main, the audio backends and the five table generators stay C by design.

- **arena was excluded, then ported, because the exclusion outlived its reason.** It was held back to preserve the ASan redzone gcc puts around the 128 KB pool, on the grounds that the writes it catches come from effects.c and voice.c "which remain C and remain instrumented". Both became Zig at PRs #197 and #199, so the redzone stopped protecting anything, and the exclusion was not noticed as expired until the finished port was audited against its own spec. Porting it surfaced the only per-target translation in the whole arc: `stderr` is a linkable object on glibc and a macro over `__acrt_iob_func(2)` on mingw-w64, so `make win` failed at link until the stream went through a per-target accessor.

- **Three wrong conclusions preceded the right one, and all three are still on record.** A GO/NO-GO gate closed the port outright on a measurement of the wrong strategy (all seventeen `.c` through `zig cc`: 12% over cap, zero lines of Zig in it). Its replacement attributed the cost to Zig codegen when the mechanism is a module leaving gcc's LTO unit. Its replacement made "the measured packed size" the answer to how far the port goes, which recommended abandoning three modules mid-port. `specs/005-zig-port/research.md` and the plan's Non-Goals carry all of it with reasoning, because the failure mode is the reusable part.
- **Cost model, settled by the last module.** Cost is not per-module and not proportional to size: it is the cross-module inlining a module loses *at the moment it crosses*, which depends on what is still C on the other side. gen was the highest-predicted module (+536) and cost zero, because it went last and its callees had already left the LTO unit. Probe vs actual: density +40/+40, chord_progression +0/+0, section +96/+192, lsystem -40/+376 (sign flip), effects +448/+2576 (5.75x), voice +192/+0, gen +536/+0. The `-fno-lto` probe orders modules usefully and sizes a budget uselessly.
- **Infrastructure**: five object-file classes gained a Zig rule each, all carrying `-I.`. `build_cov` needs `-fllvm` because Zig's self-hosted backend emits `DW_LNCT_LLVM_source` (0x2001), which elfutils' libdw rejects outright - kcov reports nothing under the default backend, on any libdw version tested including 0.193. `build_san` builds at `-OReleaseSafe` so a module gcc cannot instrument still carries Zig's own overflow and bounds checks.
- **Coverage** moved to kcov for Zig modules, gcov unchanged for C, one CI gate reading both. Line counts are not comparable across backends, so every ported threshold was measured before it was flipped.
- **`@cImport` at voice and gen**, hand-declaration everywhere else. Voice is 1088 bytes with a six-arm union whose layout is pinned from three directions; deriving it from `voice.h` makes drift impossible rather than tested-for. Verified `@sizeOf(c.Voice) == 1088 == sizeof(Voice)`. `zig translate-c` was tried and rejected: it emits invalid Zig on this input, 5455 lines, and imports std.
- **Constitution v1.3.0 / v1.4.0 / v1.4.1 / v1.4.2 / v1.4.3**: Principle II retitled "C99 and Zig"; Principle V's cross-module `extern` clause gained a bounded exception for `export fn`/`extern fn` against the module's own `.h`, with the loss of compile-time signature checking named; Principle VI records that ported modules lose gcc sanitizer instrumentation and the `-Werror` gate. The Linux caps were raised 30->34 KB packed and 50->56 KB stripped - the first raise of caps that were enforced and met - then v1.4.1 settled them there, because the customary 14%/21% headroom would have made them *looser* than the deliberately-loose guess already in place. v1.4.2 refreshed the measurement after arena took the port from eight modules to nine, v1.4.1 having already declared it complete at eight. v1.4.3 is the one that should not have been needed: the document's opening sentence still called stretto "a synthesizer in C99" while Principle II, seven footer entries above, read "C99 and Zig" - the governing file contradicted itself on line 3 for the whole port, because every propagation sweep enumerated *downstream* documents and never the amended file itself.
- **Post-port optimization (PR #215): one Zig translation unit, -144 B of `.text`.** Nine `zig build-obj` invocations meant nine optimization units, and Zig cannot inline across those. `zig/synth_zig.zig` `@import`s all nine so the release, Windows and debug links take one object; coverage and sanitizers keep the nine so the per-file gate still works. Four other attempts measured worse or flat: porting `mixer.c` into the unit +0, rewiring `voice`->`effects.sat16` as a native call instead of through `@cImport` +0 (an `@cImport` declaration is an opaque extern even inside one TU), gating test-only exports behind a build option **+80**, unified clang LTO across both languages +4 345, ReleaseFast +12 624. The remaining +3 072 B of `.text` against the pre-port build is structural: gcc used to inline the pipeline into `render_chunk` (6 921 B fused) and then *delete* the `static` bodies, and `export fn` linkage forbids that. **Measure `.text`, not file size** - the stripped file read exactly 52 600 B across five structurally different binaries, because the code segment pads to page boundaries and absorbs anything under ~4 KB; this change was first reported as a null result for that reason.
- **Size**: 52 600 B stripped / 31 728 B packed / 45 056 B Windows packed (CI run 30784977189), leaving 8.3% / 9.7% / 9.1%. The binding constraint is no longer any cap but the **page cliff**: 324 B of headroom against a 256 B advisory, down from 3 428 B across the arc and now within 68 B of the threshold. The next feature that crosses a 4 KB boundary costs 4 096 B stripped whatever the caps report.

## Recent: v1.5.0 release readiness - tagging is now a 5-minute decision (083)

66 commits since v1.4.0 (which contains work only through arc 060) are unreleased, including audible/user-visible work: sustain gate semantics, CC#123, --swing, pitch bend, the rich TUI, Ctrl-Z resume, the arrow-key fix, and the completions/demo-WAV distribution. The pipeline and installer have been release-ready since 068; this arc ships the missing human layer - NOTHING is tagged or published:

- **scripts/release-runbook.md**: the full tag-day procedure (rehearse via workflow_dispatch -> verify the 8-asset rehearsal artifact -> annotated tag -> watch the gated publish -> post-publish smoke -> formula bump), with the failure shapes documented (idempotent re-runs, the invisible-draft case, the wrong-commit abort path) and the affirmative note that NO version file exists to bump (version.h is generated; the tag is the source of truth). Appendix A: the drafted v1.5.0 tag message. Appendix B: the ready formula block that lands the 068 completions IOU - deferred to the bump on purpose, since the v1.4.0 tarball predates completions/ and live lines would break installs today.
- Formula gains a pointer comment to Appendix B; README's panel example pre-bumped to 1.5.0 (the repo already binds the next release to that number in two places).
- Audit findings recorded: packaging/aur/PKGBUILD still pins v1.3.0 (unpublished; optional version+sha chore - make install already ships completions); install.sh needs zero edits (self-deriving from sha256sums, conditional completions pinned both ways by offline tests).
- Rehearsal executed against main: full pipeline green incl. the installer drift gate; 8-file sha256sums verified locally.

## Recent: quality deep-pass over the 074-081 surface (082)

Three fresh-eyes adversarial reviewers (render surface / test harnesses / build+CI plumbing) swept everything shipped since 074, self-refuting candidates before reporting. Ten findings survived and are fixed; the rest of the surface verified sound (clamp_line edges, buffer math, the 077 packs, resume round-trip, gcov merge mechanics, golden recipes, the Windows workflow):

- **Arrow keys mutated the synth**: in raw mode an arrow arrives as ESC [ <final>; '[' dropped mod-depth 200, 'C' bumped cutoff - and 077's resume marking made the pollution permanent. keys.c now swallows CSI sequences (regression-tested incl. multi-byte forms); the Windows scancode-prefix twin is filtered in ui_term_read_key.
- **Render edges**: a 1-2-row terminal drew a 22-row scope (per-frame scroll flood) - now 1 row; the grid's byte-cap bail on very tall terminals left stale rows - an erase-to-end-of-screen (functional, NO_COLOR-safe) now follows every frame.
- **Harness integrity**: fork failure vacuously PASSED in both fork wrappers - and test_ui's failure branch could reach kill(-1, SIGKILL), which kills every user-owned process; both now fail explicitly with no kill path. test_main gains the 30 s deadline reap; test_ui's positive-color assert uses has_sgr (a bare ESC search was satisfied by functional escapes).
- **Build/CI**: main_testable.o rules track project headers via -MMD (stale-ABI links on dirty-tree header edits); coverage links gain the Makefile's own documented-required -pthread -latomic; the coverage loop fails closed on compile errors; ci.yml's gate fails closed on non-numeric percentages.
- Size 49,064 -> 49,160 (+96 B, slack ~2.0 KB); goldens unchanged; 241 tests; gates hold (ui.c 92.90, keys.c 100 incl. the new filter lines).

## Recent: coverage completion - ui.c and keys.c graduate into the gated set (081)

The last two coverage-exempt modules with test-reachable surface, closing the sweep the 080 arc started. Sources untouched; release binary byte-identical:

- **keys.c: 100%** - already fully driven by test_keys/test_resume; pure graduation, gated at 100.
- **ui.c: 67.67% -> 92.88%** via nine fork-based tests (new tests/unit/test_ui.c): rich-panel + NO_COLOR draw (forked stdout-on-a-file makes the ioctl fail, so 80x24 defaults hit the panel path deterministically everywhere), help/clear write paths, read_key pipe/EOF, headless degrade, and the POSIX signal handlers. Two review catches shaped the signal tests: a child killed by the re-raised SIGTERM never flushes gcov counters (the carrier retrieves the installed handler and re-raises it as SIGWINCH - default ignore - so the child survives and flushes), and stop signals to orphaned process groups are discarded (the child takes its own pgrp via setpgid). One CI flake fixed pre-merge: a cold runner outran the 5 s reap deadline and SIGKILLed a child that was about to stop - deadline now 30 s (it guards hangs, not the scheduler).
- Remaining ~26 uncovered ui.c lines are the TTY-only termios bodies + die_sys, documented at the gate (posix_openpt could add ~5% but couples the gate to /dev/ptmx - deliberate non-goal; test_smoke_live stays the real-PTY semantics authority).
- 240 unit tests across 16 binaries; ASan green incl. the signal forks; gates pinned at the CI-proven integers (identical to local).

## Recent: main.c coverage lift - 99% gated via a fork harness (080)

main.c was the largest uncovered file and fully coverage-exempt ("needs direct argv invocation"). Now measured at 99.33% and CI-gated at 99, with main.c and the release build byte-untouched:

- **main_testable.o**: main.c compiled with -Dmain=stretto_main in all three build trees, linked only into the new tests/unit/test_main. The reviewed alternatives both dead-ended: the #include trick can't reach the gate's gcov plumbing, and putting the object in OBJS_NO_MAIN breaks every other unit link on the undefined audio_play.
- **audio_play() stubbed to a sentinel exit-42 in the test TU**: the live dispatch becomes testable, libpulse stays out of unit links, and a forked child can never enter PulseAudio or hang on an unexpectedly-successful MIDI open.
- **26 fork-based cases** quoting main.c's exact contract strings (help/version precedence, render paths + errors, param-flag errors, the --midi family with device-count-probed branches, both live-dispatch hits). Children exit() so gcov counters flush - the test_wav precedent.
- **Latent gcov quirk fixed en route**: the per-file report attributed gcov's whole-run TOTAL line to the last file processed (the "reports a file twice" case ci.yml's dedup comments on) - post-080 that would have gated main.c on the wrong percentage.
- 231 unit tests (205 + 26) across 15 binaries; ASan green; coverage identical on CI and local (99.33% of 150 - the single uncovered line is env-symmetric).

## Recent: Windows smoke under CI + first in-CI cross-platform bit-exactness (079)

The native Windows live path (waveOut, ConPTY panel + NO_COLOR strip-through, live keys, winmm MIDI error contracts) was validated only by running scripts/windows_smoke.py on the maintainer's desk. New scheduled/manual workflow (windows-smoke.yml, never a required check):

- **All 7 smoke sections on windows-2025** with a VB-CABLE virtual audio endpoint (LABSN/sound-ci-helpers, SHA-pinned; research verdict: Scream's signing cert expired 2023-07 and its devcon path is dead on Win11-era kernels). An endpoint preflight attributes driver failures separately from synth failures.
- **Cross-platform bit-exactness under CI for the first time**: the ubuntu job builds synth + stretto.exe from one tree (shared generated tables - the test_crossplatform.sh scope note) and ships the 4 s seed-42 Linux render hash; smoke section 2 compares the native Windows render against it.
- Smoke script: section 5 now captures stderr so a CI failure shows the actual waveOutOpen error line; docstring loosened (any shell, not just Git Bash).
- Weekly cron (off-the-hour per GH docs) + workflow_dispatch + paths-filtered pushes to main; contents:read only; runbook gains the CI-variant section incl. the 60-day schedule auto-disable caveat. Ctrl-C-as-keystroke and speaker listening stay manual.

## Recent: spec/docs sync to the as-built 069-077 surface (078)

Pure docs, zero code. A very-thorough drift sweep + fact-checking review found ~19 stale spots left behind by the last nine arcs:

- **CC_MAP sizing** corrected in its three homes (003 data-model Entity 4 struct/size/summary-table, 003 plan.md Constitution row + amendment bullet, ARCHITECTURE x2): 2 B/entry / 256 B since the 077 pack (the doc'd 4 B/512 B was never what shipped - the int-enum layout was 8 B/1024 B). data-model's cc_target_t listing gains the SUSTAIN/ALL_NOTES_OFF values (065/067) it already referenced, and Entity 3's arena-vs-BSS self-contradiction is resolved (the queue is BSS; the arena is untouched by MIDI).
- **003 tasks.md**: T034/T035 (real device enumerators, 059), T040/T042 (README/CHANGELOG artifacts), T043 (feature.json exists) flipped [X] with evidence; T039 stays open (the smoke sub-check lacks the amidi/RMS loopback the task specifies) and T044-T049 stay open per the continuous-CI-gates convention (95d2918).
- **003 quickstart.md CC table**: adds the missing CC#64 sustain row; delta magnitudes corrected to the shipped scales (+/-63 for the x1 CCs, ~+/-3800 for CC#7's x60).
- **001/002 spec FR-040**: inline amendment tags for the 074 rich panel (row = small-terminal fallback), original text retained; 001's FR-052 deliberately untouched - its own amendment-history footer already records the append-only convention.
- **ARCHITECTURE/README numbers**: 196 -> 205 unit tests (three spots incl. an internal inconsistency), test_midi 30 -> 36, module list gains `resume`, binary row -> 49,064 B (077).

## Recent: size-headroom reclaim - 1,888 B back, zero behavior change (077)

After 074 the stripped binary sat ~300 B under the 51,200 B Constitution gate - every future C arc was one bad estimate from a bust. Parallax-selected; a symbol-level audit (same-flags + -g out-of-tree build, identity-checked against the shipping binary) ranked the levers, largest first:

- **CC_MAP pack (-768 B)**: cc_target_t is int-sized, making cc_map_entry_t 8 B and CC_MAP 1,024 B - double data-model.md's 512 B budget, a drift the code itself documented. target stored as uint8_t (all 11 enum values fit): 2 B/entry, 256 B, inside spec.
- **Resume-line table-drive (-864 B)**: keys_build_resume_line's 13 hand-written APPEND blocks (~1 KB of snprintf call sites) became one loop over the shared PARAM_FLAGS table + the exported ui_param_current getter. Output byte-identical (test_resume pins exact strings incl. the 232-char max-width case); flag names can no longer drift from the parser.
- **Data-layout packs (-256 B)**: ParamFlag rows 32 B -> 24 B (int16 ranges); PARAM_KEYS + five name tables become 2D char arrays (pointer rows + relocs cost more than padded strings).

50,952 -> 49,064 B stripped (slack 300 B -> 2,136 B; page-cliff headroom 1,552 -> 3,440 B). Audit-evaluated and rejected: fused-literal unfusing (net-negative, the 074 lesson), gold+ICF (refights the 063 page cliff for tens of bytes), die2 error-path helper (~50 B, below the line once the target was met). Goldens byte-identical at every commit; 205 unit tests + ASan suite green; no visual or contract-string changes.

## Recent: property tests for the 074 TUI surface + help-overlay pinning (076)

074's one escaped defect (the append_num stack smash on 10-digit clock seeds) was caught by the smoke suite, not unit tests - example-based tests can't cover a fuzzed state space. Parallax-selected hardening at zero binary cost (both binaries byte-identical):

- **Five properties over the status builders**, driven by a fixed-seed xorshift32 fuzz through the REAL key dispatcher (250 iterations at random widths 1-200, plus a ~1M-sample gen_step burst that crosses a section boundary): P1 every line clamps to tw-1 visible columns; P2 no escape byte survives past the erase-line prefix (catches split escapes); P3 the clamped line is a byte-prefix of the unclamped one; P4 truncation lands on a space or the line was space-free; P5 consecutive builds are byte-identical. Reseeding inside the fuzz keeps standing regression pressure on the 074 t[10] fix. Both verified to FAIL on deliberately broken clamps (off-by-N budget -> P1; no-space-cut -> P4).
- **Help overlay exported and pinned** (`ui_build_help_overlay`, the ui_strip_sgr testability precedent - previously written straight to fd 1 and untestable): length bounds vs its 4 KB buffer, the colorless contract (strip is a no-op), all 13 flag names from the shared PARAM_FLAGS table, "(flag only)" exactly once, and row-anchored LIVE value checks (set gate=77 -> the gate row shows 77; rebuild after gate=213 -> 213).
- Ordering contract documented in test_keys.c: the fuzz mutates real state and the set-only param dirty mask for the rest of the binary - new tests go last, resume-line tests never below the fuzz. 205 unit tests; ASan/UBSan suite green over the property loops; goldens byte-identical.

## Recent: sanitizers promoted to a required check + golden-target mktemp hygiene (075)

The `sanitizers` CI job (ASan + UBSan fatal + -Werror, added in 066) had been green on every PR since #159 but was not in the main-protection ruleset - an ASan-red PR could technically merge. Parallax-selected; plan-reviewed first (the review caught that a naive mktemp swap would make the golden-multiseed failure mode WORSE - see below):

- **Required check**: the ruleset now requires BOTH `build-test-coverage` and `sanitizers`, matched by rendered job name (renaming either job orphans the context and blocks all merges - documented in ci.yml and ARCHITECTURE). Applied via the rulesets API with the pre-change snapshot preserved in the PR for rollback. Zero merge-latency cost: sanitizers runs in parallel and finishes first.
- **Golden-target hygiene**: `golden` and `golden-multiseed` no longer render to fixed, predictable `/tmp` names (concurrent-checkout collisions, leftover WAVs) - mktemp + EXIT-trap cleanup, matching tests/test_bitexact.sh. The real fix underneath: golden-multiseed's `>/dev/null 2>&1` swallowed render failures and hashed whatever sat at the fixed path; renders are now unsilenced and checked, and the tracked golden is only `mv`'d over on full success (a mid-loop failure can never truncate it). Regenerated outputs verified byte-identical to the checked-in goldens before restore.

## Recent: rich TUI - full-word status panel + live-value help overlay (074)

The TUI was one cryptic 131-char row plus a static help card; terminals have rows to spare and every displayed value has a getter (swing displayed NOWHERE). Planned first, two reviewer rounds; the round-2 review caught the PARAM_FLAGS link-direction blocker and the SGR-vs-visible-column truncation defect before implementation:

- **Status panel**: terminals with >= 20 rows get five full-word lines (version/seed/bar/section/ms-per-bar/swing; scale/chord/tension/motif; filter words + cutoff/resonance/lfo; effects; voices by role band) over a (th-6)-row scope; shorter terminals keep the compact row, which now shows `Sw:`. Both layouts total th-1 rows.
- **Width clamp**: every status line passes through one SGR-aware post-pass counting only VISIBLE columns, cutting at the last space boundary at tw-1. Also fixes the pre-existing sub-72-column row wrap that scrolled the scope every frame. (The first cut threaded per-field-group save/rollback through ~40 call sites and busted the size budget at 52,520 B; the one-pass clamp recovered ~1.9 KB.)
- **Help overlay v2**: static HELP_TEXT deleted; `?` builds the overlay into a 4 KB BSS buffer with one row per PARAM_FLAGS entry - live key, flag name, CURRENT value, range - names/ranges single-sourced with the CLI parser (the table moved to ui.c so unit-test binaries linking ui.o without main.o resolve it). Colorless: ui_strip_sgr stays the single NO_COLOR strip site.
- **Stack-smash fix caught by the smoke suite**: append_num's t[6] digit buffer segfaulted live mode on the panel's seed field (clock-derived seeds are ~10 digits); now t[10], with a 4294967295-seed regression test. test_smoke_live sub-check C found it pre-merge.
- 201 unit tests (5 new: tw=40 clamp for panel + row, tw=80 full-word presence, fallback Sw:, 10-digit seed); ASan/UBSan green; goldens byte-identical (UI-only). Binary 50,952 B stripped (248 B slack), cliff headroom 1,552 B. ConPTY smoke greps updated for the panel.

## Recent: pitch bend - the last expressive-MIDI gap (072)

Bend events previously vanished silently in both backends. Planned first; the design review flagged both implementation traps in advance and both are now pinned by tests:

- +/-2 semitones, per channel, 14-bit (FR-015): rebends every sounding FM MIDI voice on the channel (pedal-held included - the walk strips the 065 held tag), applies to notes triggered while bent, and persists across notes and MIDI re-open (wheel position is device state; asymmetric with the pedal by design). Implementation interpolates between adjacent note_phase_inc entries - zero new tables, ~3-cent max deviation, inside the FM voices' own ~+/-5-cent chorus excursion. Phase accumulators untouched: rebends are click-free by construction.
- The two review-flagged traps: the drain's unconditional mapped_key must never feed the bend arm (raw LSB/MSB bytes only), and the uint32 neighbor subtraction wraps on down-bends - with the subtle twist, discovered during the negative check, that the wrap SELF-CORRECTS mod 2^32 at exactly full scale; the direction test therefore uses HALF bends, where a wrapped build measurably raises the zero-crossing rate instead of lowering it. Verified to fail on the broken build.
- Six new unit tests via A/B voice_pool_mix stream capture (pure pre-effects sum; MIDI triggers never advance the module PRNG): center-bend byte-inert, max-bend divergence, bend-before-trigger, channel isolation, held-voice rebend, and zero-crossing direction. 196 unit tests total. Goldens byte-identical (MIDI never renders); binary 48 648 B, ~3.8 KB cliff headroom.

## Recent: resume-line property tests - closing the preset-capture loop (071)

The flag-bearing resume line ("paste it, get the same run" - the preset-capture feature's whole promise) had no CI-reachable verification: render mode prints seed-only and the full line is live-mode-only, PA-gated. Pure test work, zero binary changes:

- New tests/unit/test_resume.c (dedicated binary - ui.c's param mask is set-only, so only a fresh binary has the clean mask the absence assertions need): empty-line + seed-only contracts; a staged random-order marking property (fragments must render in enum order for every subset - the strongest property a set-only mask permits); a 200-iteration all-set random-value property; and the exact max-width case (232 chars incl. newline - the ui.c "~233 B" comment is exact). Expected lines are built from the DRAWN values, never the getters, so setter/getter bugs cannot self-agree. Verified to FAIL on a deliberately broken keys.c format string.
- test_cli.sh: a 13-flag all-non-default combination pair (previous maximum: two flags), spellings byte-identical to the unit test's fragments - together they close the keys.c-vs-main.c flag-name drift loop.
- PTY smoke: the live resume grep now asserts TWO touched params in enum order ('s' + 'r'; reverb is the safe second key - mutate() drifts a separate bias, unlike cutoff/resonance which drift live and by design print current-not-set values).

## Recent: Windows live-path validation runbook + smoke script (070)

The native Windows LIVE path (waveOut, real-console UI, keystrokes, winmm MIDI) had never been systematically exercised - cross-platform testing covered only --render. First full run (2026-07-11, native Windows 11): real-console ConPTY UI with ANSI oscilloscope + status row, live keys, clean q-quit with the resume line, 6 s of live waveOut, NO_COLOR, native-FS render determinism, binary-safe stdout piping, and all four winmm MIDI failure paths (the first in-the-wild exercise of the 059 WAVE_MAPPER removal - contract-exact) - ALL PASS, zero code changes needed.

- `scripts/windows-smoke.md` runbook + `scripts/windows_smoke.py` (Python; pywinpty enables the ConPTY checks, SKIPs without it). Every synth spawn carries a hard deadline and a finally-block taskkill - the spawn rule, learned from two stray-audio incidents, is documented in the runbook.
- Documented, not bugs: MS CRT fully buffers REDIRECTED stderr (unlike glibc), so a hard-killed process discards the headless-degrade notice; ConPTY input pipes cannot emulate keyboard Ctrl-C (a written 0x03 is swallowed - neither KEY_EVENT nor CTRL_C_EVENT), so Ctrl-C-as-keystroke is a manual runbook check.

## Recent: --swing <0-100> - MPC-style shuffle (069)

Parallax-selected; audible via --render without MIDI hardware. Planned first; the design review corrected the mechanism twice before a line was written:

- Delays every second 16th-note. Grid geometry does the musical work for free: odd 16th-substeps are hit only by melody, counter-melody, the 16ths hihat and the snare ghosts; bass, chord, kick, the bar boundary and the CA advance sit on even 16ths and stay straight - zero per-role code.
- The tick guard is now the wraparound-safe signed compare `(int32_t)(sample_clock - next_fire) >= 0` with the swing offset computed ONCE at schedule time: the review proved both the naive per-sample recompute AND the plain stored-target-with-== scheme can permanently stall the scheduler when a live tempo shrink lands during a swung gap, and that a plain >= bursts thousands of ticks at the ~24.8 h uint32 wrap. A tempo-mash freeze-regression unit test encodes the hazard.
- Mapping: `off = min(spss*swing/100, spss-1)` - swing 100 is one sample short of true triplet (MPC 66.7%; MPC% = 50 + swing/6). The review caught the draft /150 mapping undershooting at MPC ~61%.
- Timing-only and composition-invariant BY CONSTRUCTION: the substep sequence, and with it every PRNG draw, is identical at any swing value (FR-105); byte-inert at 0 (flagless vs --swing 0 renders verified byte-identical; goldens untouched). First flag-only parameter (no live key). specs/004 FR-101 amended to 13 flags.

## Recent: demo WAV on releases + bash/zsh completions (068)

Both remaining zero-binary-cost distribution items, planned first with a design-review round:

- **`stretto-demo.wav` release asset**: every release ships a fresh 10 s `--seed 42` render - exactly what the canonical "hear it now" command produces - so people can hear the synth before installing. Unversioned name for a stable `releases/latest/download/` URL; rendered per release rather than golden-pinned (the libm-generated tables make WAV bytes runner-image-dependent). README links it; the release notes explain it.
- **Shell completions** (`completions/stretto.bash`, `completions/_stretto`): hand-written, drift-gated BIDIRECTIONALLY against `--help` in test_cli.sh (forward: every help flag completable; reverse: no removed flag lingers), installed by `make install` (bash under the BARE name `stretto` - the suffixed lookup needs bash-completion >= 2.12), shipped as release assets, and installed by install.sh CONDITIONALLY on presence in sha256sums.txt - releases before v1.5.0 lack the assets and the installer's works-against-every-published-release promise holds (pinned by a new offline test; presence-then-404 still dies loudly, also pinned). Flat/test mode keeps asset names (the canonical bash name would clobber the binary). User-mode zsh installs print the fpath activation hint (no default fpath covers ~/.local/share/zsh/site-functions).
- Follow-up recorded: `Formula/stretto.rb` installs manually and pins the v1.4.0 tarball - `bash_completion.install` / `zsh_completion.install` lines belong to the next formula version bump. Non-goal: fish completions.

## Recent: robustness pass - channel guard, CC#123, MIDI fuzz, warning flags (067)

Planned first, one design-review round - which changed the design materially and found a pre-existing bug:

- **Channel-range guard in the drain** (pre-existing UB, found by the review while designing the fuzz test that would have tripped it): ev.channel is a raw uint8_t at the trust boundary, and channel 0 made the CC#64 dispatch shift by -1 (undefined behavior, fatal under the new sanitizers CI job); channels >16 parked voices forever under the 065 gate semantics; 129..144 aliased the held-voice tag. One `continue` next to the existing channel filter; behavior-neutral for real producers, goldens untouched.
- **CC#123 All Notes Off** (FR-023 amendment), strict MIDI 1.0 damper semantics per the review's correction: a Note Off for every sounding voice on the channel - with the pedal down they convert to HELD (the naive release-walk would have dropped still-keyed notes), surviving until pedal-up. Value byte ignored per liberal acceptance. A full panic = CC#64 value 0 then CC#123. The last documented CC gap is closed.
- **Deterministic 50k-event MIDI fuzz test**: fixed-seed xorshift32 stream of hostile events (invalid types, out-of-contract channels, raw 8-bit bytes) through the real enqueue/drain path; per-batch clamp + no-drop invariants; end-state "pedal-up + All Notes Off on all 16 channels leaves total silence". Runs under the CI sanitizers job on every PR by construction.
- **-Wall -Wextra on every build line** (the tree was verified already clean - pure prevention); **-Werror in SAN_FLAGS only**, making the sanitizers CI job the warning gate while release/source builds stay permissive (the -Werror packaging hazard). Zero warnings across the Linux, sanitized, and mingw builds.

## Recent: sanitizer CI job + page-cliff visibility (066)

Two safety nets, planned and twice-reviewed before implementation (the round-1 reviewer caught a merge-blocking fresh-checkout defect a passing local run had masked):

- **`make test-asan` + a parallel `sanitizers` CI job**: ASan + UBSan (UB made FATAL via `-fno-sanitize-recover` - the default report-and-continue exits 0 and would green-light CI) over the full unit suite + a 30 s render, in its own `build_san/` tree. LSan off by rationale (the synth has no malloc; alsa-lib's config cache is a known false positive). First run: 13/13 suites clean. Never touches the release binary. The `$(HEADERS)` prerequisite the fresh-checkout job needs also fixed the same latent gap in the coverage build.
- **Page-cliff visibility**: `make size` now emits the code segment's size and its distance to the next 4 KB page boundary - the number that actually predicts a file-size jump (the 063 arc lost a CI round-trip to a cliff no local measurement showed). The budget gate prints a non-fatal ADVISORY (surfaced as a PR annotation on Actions) when headroom drops below 256 B.
- **`tests/test_size_budget_gate.sh`**: the gate script was the only tools/ script without a regression suite; 12 fixture checks now pin every path (PASS / per-key FAIL / skipped / missing-key / missing-file / ADVISORY incl. the exactly-page-aligned wording / annotation suppression outside Actions). Wired into `make test` + a standalone CI step per repo precedent.

## Recent: CC#64 sustain pedal + MIDI gate semantics (065)

Implementing the pedal surfaced a deeper gap: the amplitude envelope had NO sustain phase - every note auto-decayed A->D->R and died ~0.8 s after trigger even with the key still held, which made "pedal defers the release" nearly meaningless (the voice released itself 200 ms in). Amended as FR-023 in specs/003:

- **Gate semantics for MIDI voices**: a MIDI-tagged voice now PARKS at the sustain level after decay until its Note Off - a held key rings, the standard keyboard model. Generative voices keep the fire-and-forget auto-release, and MIDI is never active in --render, so goldens are byte-identical.
- **CC#64**: raw value semantics per MIDI 1.0 (>= 64 down, < 64 up), per channel. Pedal down converts Note Offs (including Note On velocity 0 per FR-011) into holds; pedal-up releases everything held on that channel. Held voices are tagged in the high bit of trigger_channel (channels are 1..16) - zero Voice struct growth, same trick as the D4 discriminator. The pedal moves no synth parameters (pinned by test).
- Voice-stealing ignores the held tag under pool pressure (standard pedal compromise); pedal-up flushes unconditionally so a re-init between opens cannot strand held voices.
- Also banked binary headroom first: `-z noseparate-code` merges the read-only LOAD segments (4 -> 2), moving the next 4 KB text page cliff ~780 B away instead of the ~150 B that made the 063 arc a CI gamble. The pedal's ~220 B fit inside existing padding - binary size unchanged.

## Recent: Ctrl-Z suspend/resume (063)

The last "Known issue" line is gone: SIGTSTP used to suspend live mode with the terminal still raw (and stdin still nonblocking) until `fg`. A dedicated handler now restores the terminal, stops the process *inside the handler* (default disposition + explicit unblock + `raise`), and - because SIGCONT resumes execution right after the `raise` - re-arms itself and replays the saved raw termios + `O_NONBLOCK` on `fg`. All handler work is async-signal-safe; the two `sigaction` structs are prepared at install time. `bg`-resume re-stops on the re-entry `tcsetattr`'s SIGTTOU, the standard TUI behavior (use `fg`).

Regression-tested end to end under a REAL interactive bash on a Python-forked PTY - `script(1)` cannot host this test: its child shell sits in an orphaned process group, where POSIX discards stop signals, so the process never actually suspends there. The sub-check types a literal Ctrl-Z byte and probes, from outside the session, the synth's process state (`T`), the shared file description's `O_NONBLOCK` via `/proc/<pid>/fdinfo/0` (slave termios is masked by readline whenever bash holds the prompt), raw-mode re-entry after `fg`, and a clean `q` quit after the whole cycle. Verified to fail against the pre-fix binary.

## Recent: quality deep-pass over the 041-058 arcs (059)

Adversarial review of the ~25 PRs of accumulated work; every finding verified against the code before fixing. Four commits:

- **MIDI**: `--midi-list-devices` printed "no MIDI input devices found" on every system - both platform list functions were still link stubs returning -1; both are now implemented (ALSA sequencer walk with the wildcard path's exact CAP_READ+MIDI_GENERIC filter; `midiInGetDevCaps` ordinals on Windows). The WinMM wildcard opened `WAVE_MAPPER`, which does not exist for MIDI *input* (fails `MMSYSERR_BADDEVICEID` even with hardware) - it now opens the first device, documented in help/man. Linux `--midi 0` / `--midi-default` decoded to ALSA client 0 port 0 = the System Timer port; index 0 now remaps to the first enumerated device. CC dispatch indexed the 128-entry `CC_MAP` with an unmasked uint8 (OOB `.rodata` read for key >127) - guarded in the drain, and WinMM data bytes are masked to the MIDI spec's 7 bits. `--midi 4294967295` wrapped through an int cast into the -1 wildcard sentinel - now a usage error.
- **UI signal safety**: the resume-line double-buffer flip was a plain volatile store (only same-thread-signal safe; fatal signals can land on the pulse mainloop thread) - now release/acquire pairs. `ui_term_raw_mode` flipped `termios_saved` before recording the fcntl flags, letting a signal in that window restore stdin's flags from BSS zero. Signal handlers now install *before* raw mode engages (a Ctrl-C inside setup died with the terminal left raw).
- **Build/test/installer**: `make size`'s `&& build || echo skipping` routed real build failures into the skip message; the tee'd CI steps lacked pipefail (step status was tee's 0); multiple `set -e` holes in test scripts silently skipped later checks; fixed /tmp names replaced with mktemp everywhere; the help<->man drift gate got a right-boundary match + vacuity floor; `install.sh` rejects unsafe characters in `STRETTO_VERSION` (a bare `v[0-9]*` glob accepted path separators) and strips trailing slashes before the PATH check.
- **Docs**: ~25-item drift sweep - README's fabricated `--midi-list-devices` example replaced with the real `(client<<8)|port` output, unit-test counts unified at the actual 173 (was variously "130" and "153"), `make test` descriptions corrected in both step tables, Files/coverage tables gained the audio_midi rows, ARCHITECTURE's MIDI velocity path / drain semantics / CC key attribution / generated-headers list / terminal-helper locations / release-pipeline paragraph corrected, 003 contract updated to the as-built enumeration format.

## Recent: curl|sh installer + legible no-server error (058)

Deep-research on install friction (2026-07-10, 22 adversarially verified claims) settled three directions, all recorded here so they are not relitigated: keep libpulse linked dynamically (pipewire-pulse is the shipped default on Debian 13/Fedora/Ubuntu/Arch and the unmodified libpulse library is its officially documented client path); do NOT chase static musl binaries (the major precedent, Godot, hit loader-level failures from upfront libpulse linking and fixed it with dlopen + fallback, not static linking); and ship a self-written, self-tested curl|sh installer (claims about generic third-party release installers were refuted 0-3 in verification).

- **`install.sh`** (repo root, POSIX sh, served from main raw per the rustup model): resolves the latest release by fetching `releases/latest/download/sha256sums.txt` (stable redirect, no API), derives the asset name shape-agnostically from the sums file itself, then pins all downloads to the derived tag (re-resolving "latest" per asset would race a mid-install release). Verifies the binary AND man page with field-exact sums matching (`stretto-...-linux-x86_64` is a substring of the `-upx` asset name - a bare grep matches two lines), installs to `~/.local` or `/usr/local` (root), prints PATH/re-login guidance and a hear-it-now epilogue. `set -eu`, `main "$@"` truncation armor, no pipelined fetches (POSIX sh has no pipefail), never executes what it installs.
- **Tested three ways**: offline happy/tampered/missing-entry checks in `test_cli.sh` against a fake dist over `file://` (the research's own "test your checksum handling" requirement); a release.yml drift-gate step running the script against every assembled dist on both rehearsal and tag builds, ending in a `--version` execution check on the real binary; and a live end-to-end install of v1.3.0 (verified, installed, reported `stretto 1.3.0`).
- **Legible no-server error**: the previously bare `pa: context <err>` on headless/minimal systems (the one first-sound failure mode the research identified - pipewire-pulse absent) now names the pipewire-pulse service and points at `--render`, which needs no audio server. Regression-tested deterministically via `PULSE_SERVER=unix:/nonexistent/socket` (explicit PULSE_SERVER disables libpulse autospawn).
- README Install is restructured around the one-liner (transport-hardened per rustup), with an inspect-first variant and the verified ubi one-liner (ubi selects the unpacked binary - confirmed).

## Recent: brew + AUR package definitions, prepared (053)

RESEARCH_CLI.md P3, delivered as far as it can go: **the repository is private**, so package managers cannot fetch sources (the public archive URL 404s) and the tarball sha256 cannot even be pinned yet (an authenticated API tarball has a different directory prefix than the public archive URL, so its bytes differ). Publishing is one visibility flip plus each file's checklist away.

- `Formula/stretto.rb` at the repo root - the repo doubles as its own Homebrew tap (`brew tap quanticsoul4772/stretto <repo-url>`). **Linux(brew)-only by declaration**: no macOS audio backend exists (live audio is PulseAudio/waveOut, and `__APPLE__` currently routes MIDI to the ALSA backend, which cannot build on macOS - a CoreAudio backend is the prerequisite for lifting this).
- `packaging/aur/PKGBUILD` + hand-written `.SRCINFO`: builds with the unit suite as `check()`, installs via the upstream `make install DESTDIR PREFIX`, ships the LICENSE.
- Both recipes pass `STRETTO_VERSION=<ver>` to make - verified against the real v1.3.0 tarball that a no-`.git` build otherwise reports `stretto dev`, that the command-line override beats the Makefile's `:=`, and that build → check → install produces a binary reporting `stretto 1.3.0` (13/13 unit binaries green in the tarball tree). PKGBUILD is `bash -n` clean; the formula's Ruby is locally unverifiable (no brew on the dev boxes) - `brew audit` is on the publication checklist.

## Recent: NO_COLOR support (052)

Per the no-color.org convention (RESEARCH_CLI.md P1): a present, non-empty `NO_COLOR` environment variable disables the ANSI color (SGR) sequences in the status row and oscilloscope; the glyph heat-map ramp and functional escapes (cursor home/hide, erase, clear) are kept, so the monochrome scope stays fully readable. Implementation: the status row builds its colors from compile-time fused string literals across ~25 call sites, so instead of restructuring them, SGR sequences are stripped in one pass at the single write site (`ui_strip_sgr`, exposed for unit testing; 4 new tests cover color removal, functional-escape preservation, plain text, and truncated-escape safety). One-line mentions in `--help` and the man page's new ENVIRONMENT section. UI-only; goldens untouched.

## Recent: last two RESEARCH_CLI leftovers - help overlay + positional overflow (051)

- **D2**: the live help overlay (`?`) was missing the `l`/`L` compressor-threshold keys, which keys.c has dispatched and the README has documented since the compressor landed. One line in ui.c's HELP_TEXT.
- **D9**: the argv pre-scan STOPPED at the 8th positional, silently dropping everything after it - including a trailing recognized flag like `--seed`, which would quietly produce a differently-seeded run than requested. Overflow is now an explicit usage error (`too many arguments at "<arg>"` + usage, exit 1), regression-tested in test_cli.sh with a trailing `--seed` after eight junk positionals.

With this, every item RESEARCH_CLI.md rated above polish is shipped; remaining: P1 NO_COLOR, P2 exit-code taxonomy, P3 brew/AUR, N1 key record/replay.

## Recent: non-TTY stdin/stdout degrades to headless (050)

`./synth < /dev/null` (or any redirected invocation without `--no-ui`) died on the ENOTTY `tcgetattr` before playing a sample - confirmed empirically during the 042 investigation, catalogued as RESEARCH_CLI.md M2. `ui_term_raw_mode` now checks `isatty(0) || isatty(1)` first and degrades to headless `--no-ui` mode with a one-line stderr notice - exact parity with the Windows path, where `GetConsoleMode` failure has always flipped the same flag (which now prints the same notice). `--no-ui` remains as the explicit form. Regression-tested in `tests/test_cli.sh` (asserts the notice appears and the ENOTTY death does not, tolerant of PA-less machines). Live-path only; goldens untouched.

## Recent: packaging minimum - man page, make install, release workflow (048)

RESEARCH_CLI.md F5: the floor for "installable and trusted" is a man page, an install target, and tagged releases with checksummed binaries. `--version` (044) and the complete flag surface (047) unblocked it.

- **`stretto.1`**: hand-written roff at the repo root (no doc toolchain enters `make all`); no version in `.TH` (`--version` is authoritative). Kept true by two new gates in `tests/test_cli.sh`: an ENFORCING groff lint (`-ww` + stderr-must-be-empty - groff exits 0 on warnings, so exit-code checks are a no-op) and a help↔man drift gate asserting every `--help` flag appears in the page (a checker, not a generator - Constitution II intact).
- **`make install` / `make uninstall`**: installs as the canonical name `stretto` (+ man page), honors PREFIX/DESTDIR. Deliberately takes NO build prerequisite: the `version.h` FORCE recipe runs on every make, and under `sudo` git fails the safe.directory ownership check, so a sudo-driven rebuild would silently install a binary reporting `stretto dev`. Guarded with a "run make first" error instead.
- **`release.yml`**: annotated `v*` tags build on the SAME pinned runner as CI (ci.yml moved `ubuntu-latest` → `ubuntu-24.04` in lockstep: the build-time table generators use host libm, so a glibc bump can flip a table entry and change every render hash - releasing on an image CI never tests would gate goldens on an untested toolchain). Full test gates + a version assertion (`./synth --version` == `stretto <tag>`) + post-build tree-cleanliness and exe-embedded-version checks; artifacts (`linux-x86_64`, `-upx`, `windows-x86_64.exe`, `-upx.exe`, `stretto.1`, `sha256sums.txt`) published via an idempotent draft→upload→publish `gh release` sequence; `workflow_dispatch` rehearses everything without publishing. Release notes steer Windows users to the unpacked exe (UPX AV false positives) and disclaim GitHub's auto source tarballs.
- **`tools/size-budget-gate.sh`**: the 3-key budget gate extracted from ci.yml's inline awk so releases enforce the identical gate - previously tag builds were the one set of binaries never size-gated (`make pack` only warns).
- First packaged release will be **v1.3.0** (clean tag → clean `--version`; the `-final` tag suffix experiment ends, `v1.2.0-final` left as-is). Also fixed in passing: ARCHITECTURE's stale "coverage gate at 80% on 3 files" claim (actual: 12 files at 90-95%).

## Recent: preset capture - initial-state flags + resume line (047)

The engine was deterministic per seed, but live tweaks died with the session and renders always started from defaults. Now every tunable is a launch flag and every session prints a pasteable recall line (`specs/004-preset-capture`):

```
resume with: --seed 3735928559 --scale lydian --bar-ms 1500 --reverb 120
```

- **12 initial-state flags** (`--scale --bar-ms --gate --mod-depth --cutoff --resonance --lfo-depth --filter-mode --reverb --delay --feedback --comp-threshold`), table-driven in main.c, ranges mirroring the live-key clamps exactly; out-of-range = usage error, never a silent clamp. Eleven new absolute setters in gen/voice/effects (mod-depth already had one); none consume PRNG, so output stays a pure function of (seed, flags) — asserted by a byte-compare of an explicit-defaults render against a flagless one.
- **Dirty-bit capture, not value-vs-default** (the design's core, from plan review): only parameters the user explicitly set (flag or key) are printed. `mutate()` deterministically drifts gate/cutoff/resonance, and `--seed` alone already reproduces that drift from bar 0 — echoing drifted values back would seed the recall with them as *initial* values and diverge at the first mutation. Dirty bits are marked at the user-action call sites, never inside the shared `adjust_*` functions (which `voice_mutate_filter` also calls). The line is a snapshot at the last user action.
- **Async-signal-safe emission**: the line lives in a double buffer in ui.c (writers fill the inactive half, flip a `sig_atomic_t` index last), so the 042 signal handler can `write()` a consistent snapshot on Ctrl-C/SIGTERM — including `--no-ui` headless runs (the write sits outside the `termios_saved` guard). Clean `q` prints via the normal path; render mode prints a seed-only line at render start (covers unseeded renders on any exit path). The raw pre-hash seed is now stashed in gen.c for both explicit and clock-derived seeding.
- **Declared gaps**: MIDI CC tweaks are not captured (a `--midi` session is already non-reproducible — external notes perturb the voice pool); Windows hard console-kill in `--no-ui` prints nothing (interactive Ctrl-C prints via the `q` path). The untouched cutoff default (200) sits above the `--cutoff` dial range [30,180] and is deliberately never printed.
- Tests: 12 new unit tests (setter clamps + seed roundtrip), 6 new test_cli.sh assertions (default-inertness byte-compare, divergence, reproducibility, range errors, render seed line), smoke-test clean-q sub-check now presses `s` before `q` and asserts `resume with: --seed N --scale lydian`. Goldens untouched.

## Recent: --render N - streams WAV to stdout (046)

`-` was treated as a filename; renders could only target files, so the composability the deterministic engine earns for free (`./synth --render 60 - --seed 7 | ffmpeg -i - out.flac`) was unreachable. The RIFF header has always been written up front from the known duration with no seek-back, so streaming needed no format work — only the sox/ffmpeg `-` filename convention in `render_wav`.

- Byte-identical to the file output (asserted by a new `cmp` check in `tests/test_cli.sh`); goldens and the bit-exact regression are untouched.
- Windows: `_setmode(_fileno(stdout), _O_BINARY)` on the `-` path — text-mode stdout would CRLF-translate the RIFF stream. README notes PowerShell older than 7.4 re-encodes binary pipes regardless (byte-stream passthrough landed in 7.4); use cmd.exe redirection there.
- SIGPIPE keeps its default disposition: a downstream that closes early kills the render (exit 141), standard pipeline behavior. For parents that inherit SIGPIPE ignored, a new fwrite short-write check turns EPIPE into a clean error exit instead of rendering the full duration into a broken pipe.
- Write-error discipline while in the file: the loop `fwrite`, the final `fflush(stdout)`, and the file-path `fclose` are all checked — previously a disk-full render could exit 0 with a silently truncated WAV (the tail of the render lives in the stdio buffer until close).
- Coverage recipe gains a 1-second stdout render so `wav.c`'s new branch stays over its ≥90% gate. `tests/test_cli.sh` adds the equivalence check plus a broken-pipe smoke (accepts 141 or 1 — pinning the signal exit exactly would be a latent flake under SIGPIPE-ignoring parents).
- Considered and rejected: an `isatty()` guard against dumping WAV bytes to a terminal — `-` is explicit opt-in, `cat` doesn't guard either, and the bytes are budgeted.
- Spec surface: 001 FR-031 amended (`<out.wav|->`); 003 contract grammar `positional_render := "--render" UINT ( PATH | "-" )`; RESEARCH_CLI.md F2 flipped to Shipped.

## Recent: --help / -h / --version (044)

`--help` and `--version` were unknown arguments: usage on stderr, exit 1, empty stdout — scripts and packagers probing `--version` (Homebrew audits, AUR helpers) read that as a broken binary, and no version identity existed anywhere in the tree.

- **GNU Coding Standards §4.8 semantics**: both flags print to **stdout**, **exit 0**, and take precedence over every other option and argument (`--seed abc --help` prints help; `--help --render 60 x.wav` renders nothing). `--version`'s first line is machine-parseable (`stretto <ver>`, version after the last space, constant program name per §4.8.1 — deliberately "stretto", not `argv[0]`, even though the Linux binary is `./synth`), followed by the copyright / MIT / NO-WARRANTY block. `--help` ends with the Report-bugs line, help2man-compatible for a future man page. The usage synopsis is a single `USAGE[]` constant shared by the stderr error paths and `--help`, so the two cannot drift. This CLI-surface addition is recorded in `specs/003-midi-input/contracts/cli.md`'s exit-code table (new exit-0 row) as a standards-mandated exception to the "unknown flag = usage error" rule.
- **Version identity**: `version.h` is generated from `git describe --tags --always --dirty` (leading `v` stripped; `dev` fallback for no-git tarball builds) by a compare-and-swap Makefile rule — the recipe runs every `make`, but the file only changes when the version does, so incremental builds stay no-ops and a version change rebuilds exactly `main.o` (explicit deps on the four `main.o` variants; deliberately not in `$(HEADERS)`).
- **The #129/#130 "chmod trap" is retired at the root**: `make test` and `tools/verify-bridge.sh` ran `chmod +x` on two test scripts committed mode `100644`, flipping tracked mode bits on Linux — which would have made `git describe --dirty` mark every post-`make test` build dirty (poisoning the CI Windows artifact and churning `main.o`). The executable bits are now committed (`100755`, matching the other test scripts) and the chmod lines are gone.
- **ci.yml checks out with `fetch-depth: 0`** so `git describe` on CI yields a resolvable `1.2.0-final-N-g<hash>` instead of the bare hash of the ephemeral PR merge ref.
- **`tests/test_cli.sh`** (new, wired into `make test`): help/version stdout + exit-0 + clean-stderr assertions, the precedence-suppresses-side-effects check (no WAV created by `--help --render`), and the unchanged usage-error contract (stderr, exit 1). Needs no TTY / PA / audio device — runs unconditionally everywhere.
- Determinism untouched (audio path unmodified; goldens unchanged). Size: ~1–2 KB of `.rodata` help/version text against 7,320 B stripped headroom.

## Recent: Linux signal-safe terminal restore (042)

Ctrl-C, SIGTERM, or SIGQUIT during live mode on Linux left the terminal corrupted — echo off, canonical mode off, cursor hidden — requiring a manual `reset`. Root cause: no signal handlers existed; the only cleanup was `atexit(restore_terminal)`, and atexit handlers do not run on signal death (raw mode leaves `ISIG` set, so Ctrl-C delivered SIGINT with default terminate disposition). Confirmed empirically in WSL2 PTY experiments against both a minimal replica and the real binary before fixing.

- **In-handler restore + re-raise** (design chosen over flag-and-poll after plan review): `ui_install_signal_handlers()` installs SIGINT/SIGTERM/SIGHUP/SIGQUIT handlers that restore termios + fcntl + cursor from signal context (`tcsetattr`, `fcntl`, `write`, `raise` are all POSIX async-signal-safe) and then re-raise, preserving the killed-by-signal wait status (130/143) the smoke test already expects. `SA_RESETHAND` makes the re-raise work and keeps a second Ctrl-C as a hard-kill escape hatch. The rejected flag-and-poll variant fails exactly when needed most — main thread wedged in `pa_threaded_mainloop_wait` with a dead PA server.
- **`O_NONBLOCK` leak fixed (affected even clean quits)**: raw-mode setup put `O_NONBLOCK` on stdin but `ui_term_restore_mode` never removed it; the flag lives on the open file description shared with the parent shell, so every live session handed the shell back a nonblocking stdin (measured on the real binary). Flags are now saved and restored inside the idempotence guard.
- **atexit registered before raw mode** in `audio_play()`, closing the window where a failed `fcntl` inside raw-mode setup would `exit(1)` with the terminal already raw and no restore registered. The now-redundant explicit restore on the `q` path is gone (atexit covers it). Handlers install from `audio_play()` only, so `--render` keeps default signal behavior. Windows unchanged (Ctrl-C is keystroke `0x03` → `q` path); its only edit is the shared fix for the cursor-show `write` emitting 8 bytes of a 7-char string (stray NUL).
- **Two PTY regression sub-checks** in `tests/test_smoke_live.sh`, placed before the root-gated MIDI `modprobe` section so they actually run in CI: (A) SIGTERM during live mode → ECHO/ICANON restored, exit 143; (B) clean `q` → `O_NONBLOCK` clear on the *inherited* stdin description (a `</dev/tty` redirect would make that assertion vacuous — it probes a fresh description). Sub-check A uses SIGTERM because non-interactive shells start background jobs with SIGINT ignored. Both verified to FAIL against the pre-fix binary and PASS post-fix.
- Determinism untouched: live path only; bit-exact + multiseed goldens pass unchanged.

## Recent: post-arc review fixes (041) — Constitution v1.2.1, gate single-sourcing, MIDI CLI contract reconciliation

A review of the #107–#133 arc surfaced factual and design defects; this change fixes them. The WHY per item:

- **Constitution v1.2.1 (rationale correction, budgets unchanged).** The v1.1.0/v1.2.0 amendment paragraphs attributed the full gap between the old aspirational targets and the post-#117 measurements to the 003 MIDI chain ("~19 KB stripped growth"). The pre-MIDI binary already measured ~39 KB stripped / ~16 KB packed (pre-#109 README/ARCHITECTURE tables), so MIDI's actual cost was ~5 KB stripped / ~9.5 KB packed; the remainder was the never-met PLAN.md-era targets being realigned to reality. The governance record now says so. Principle V's module map also gains the `audio_midi*` modules it was missing.
- **Binary size budget gate single-sourcing.** The ci.yml gate hardcoded the three budgets inline — a third copy that `tools/spec-budget-amend.sh` did not manage, so the first "correct" v1.3.0 amendment would have left the gate enforcing stale values while the bridge passed. `make size` now echoes `STRIP_TARGET` / `PACK_TARGET` / `WIN_PACK_BUDGET` into `binary-sizes.txt` as `budget_*` rows and the gate reads measurements AND budgets from that one artifact. Constitution + Makefile are now the only two copies, which is exactly the pair the bridge + amend helper already manage.
- **MIDI CLI contract reconciled + FR-002 enforced.** `contracts/cli.md` declared exact strings/exit codes the code never implemented, and drifted further when `--midi` became a wildcard. The contract is amended to the as-built surface (space-separated `<index> <name>` list, wildcard semantics, precedence rules instead of mutual-exclusion errors, channel range 1..16) — and the code is fixed where the spec was explicit: a failed startup open now **exits 1 per FR-002** (continue-without-MIDI is FR-034's mid-session-disconnect semantics, not a startup fallback), `--midi-channel` without an open flag is a usage error (it previously enabled the queue with no producer, against FR-005's no-MIDI-CPU intent), a zero-device list prints an stderr notice, and usage strings finally list the `--midi*` flags.
- **`--render` never opens MIDI (Constitution III).** `render_chunk` drains the MIDI queue, so `--render ... --midi` with a connected controller could have injected live notes into a *seeded* render. Render mode now skips the MIDI open entirely (stderr notice, byte-identical to a no-MIDI render). Contract gains G6/G7 + CT-12 for this.
- **Docs de-drifted.** README size table (~39 KB → 43 944 B stripped, ~14 KB → 25 460 B packed, ~215 KB → ~238 KB Windows), ARCHITECTURE's false "Windows strip does not run" claim (the `stretto.exe` rule runs `$(WIN_STRIP)` and `-s` is in `WIN_LDFLAGS`), stale "~37 KB pre-#109" Windows-packed hedges (38 KB post-#117), quickstart's `--midi-channel 0` example (now a usage error), the stale "backend lands in US3" comment in `main.c`, and the CI step tables in README/ARCHITECTURE (both omitted the `Upload binary sizes artifact` row — the gate is UI step #15, not #14 as the #131 docs and the CHANGELOG entry below state).
- **Working-tree hygiene.** `.gitignore` now covers the `.specify/PR-*-body.md` / `commit_msg*.txt` scratch files and one-off measurement binaries; the 34 accumulated scratch files were deleted (canonical copies live on the GitHub PRs/commits).

## Recent: spec↔build cascade closure (PRs #121–#131) + tagged v1.2.0-final

The 11-PR arc that closed the post-#117 spec↔build drift cascade and added the Constitution↔Makefile bridge, the amend helper, the scoped dirty-tree guard, and the documentation arc. Tagged as `v1.2.0-final` to mark the closure.

**The 4 cascade artifacts** (Constitution Principle I size budgets must stay in lockstep between `.specify/memory/constitution.md` and the `Makefile`):

| Artifact | Role |
|---|---|
| `tools/spec-budget-check.sh` | Read-only bridge: asserts `Makefile byte value = Constitution KB value × 1024` for all 3 budgets (Windows UPX, Linux UPX, Linux stripped). Runs as ci.yml step `Bridge regression test` + `make test` target. |
| `tools/spec-budget-amend.sh` | Write helper: bumps 1-3 budgets in BOTH files in lockstep via targeted `sed -E` regex, prints a `git diff` for review, **refuses to commit** (developer commits manually with a v1.X.0 rationale). Supports `--win` / `--lin-upx` / `--lin-str` flags + `--dry-run`. Rejects shrink attempts (budgets can only grow per post-#117 policy). |
| `tests/test_spec_budget_check.sh` | 5-scenario regression: happy-path, tamper Constitution, tamper Makefile, malformed constant, recovery via `git checkout`. 9 sub-checks. |
| `tests/test_spec_budget_amend.sh` | 6-scenario regression: happy-path amend 1, atomic amend all 3, input validation (4 sub-cases), dry-run, refuse-to-commit, recovery via `git checkout`. 21 sub-checks. Has a **scoped dirty-tree guard** (only checks Constitution + Makefile, not whole tree) to avoid the `chmod +x` mode-change trap from `make test`. |

**The 11 PRs in the arc:**

| PR | Title | Key change |
|---|---|---|
| #121 | Constitution v1.1.0 catchup | Propagated 24 KB → 50 KB Linux stripped amendment to Makefile `STRIP_TARGET` |
| #122 | `tools/spec-budget-check.sh` bridge | Added the read-only Constitution↔Makefile bridge + pre-flight ci.yml step |
| #123 | 5-case regression test | `tests/test_spec_budget_check.sh` — 5 scenarios / 9 sub-checks |
| #124 | Bridge test wiring | Wired bridge test into `make test` + dedicated ci.yml step |
| #125 | Cascade close | Removed the now-redundant `Assert Spec↔Build size budgets` ci.yml step (the bridge step + gate are the only 2 spec↔build enforcement points now) |
| #126 | Step-numbering doc | Added header comment to `ci.yml` noting the 1-indexed-from-`Set up job` numbering convention |
| #127 | `tools/spec-budget-amend.sh` helper | Added the write helper for future v1.3.0+ amendments — 1-invocation Constitution↔Makefile updates that can't drift |
| #128 | Amend test wiring | Wired amend test into `make test` + dedicated ci.yml step (`Amend helper regression test`, step #7 in 1-indexed UI) |
| #129 | Whole-tree dirty-tree guard | First version of the dirty-tree guard (whole tree). Caused the post-merge CI failure in run `28977516712` (chmod +x mode change triggered spurious bail). |
| #130 | Scoped dirty-tree guard | Scoped the guard to only Constitution + Makefile — the files the test actually tampers with. Fixes the chmod +x trap. |
| #131 | Documentation arc | Added `Size budget amendment workflow` + `CI step layout` sections to README.md and ARCHITECTURE.md so the next contributor can find the amend helper + step numbering convention without reading commit history. |

**CI step layout (post-#128, 18 explicit steps):** Build → Bit-exact regression → Bridge regression test (step #6, pre-flight for the gate) → Amend helper regression test (step #7) → Unit tests → Multi-seed integration → Live-mode smoke → Cross-compile Windows → UPX-pack Windows → Binary sizes report → **Binary size budget gate (step #14, 3-key gate against the binary-sizes.txt artifact)** → Coverage report → Coverage gates → Upload Windows binary → Upload coverage log. UI step numbers are 1-indexed from the auto-prepended `Set up job` (header comment in `ci.yml` documents this).

**Verification:** the post-#131 main CI run shows all 18 explicit steps passing, with the 2 spec↔build enforcement points (Bridge regression test at step #6 as pre-flight, Binary size budget gate at step #14 as measurement) both green. The amend helper (`tools/spec-budget-amend.sh`) was end-to-end exercised in the 035 amend drill: dry-run preview, actual amend, then test rollback verified end-to-end (the test's `git checkout --` recovery path correctly restored the working tree from HEAD).

**Tag:** `v1.2.0-final` annotated tag points at the post-#131 main commit (`150f331`). Marks the closure of the 11-PR arc; future archeology can find the stable reference point without reading commit history.

## Recent: 003 MIDI input surface (ALSA + WinMM)

Live MIDI keyboard input ships. Connect a controller to the synth's live mode — the synth plays your notes mixed over the generative output rather than replacing it.

- **Two backends, identical interface.** Linux uses libasound sequencer (`snd_seq_open INPUT` + `snd_seq_connect_from` + polling worker pthread). Windows uses WinMM (`midiInOpen` + `midiInProc` callback, 4-buffer sysex `MIDIHDR` pool). Both deliver events to the same atomic SPSC ring (256 entries, drop counter) consumed by the existing `audio_midi_drain` slot in `mixer.c::render_chunk`.
- **Device routing** (`--midi <N>`, `--midi-default`, `--midi` wildcard, `--midi-list-devices`). Wildcard iterates `snd_seq_query_next_client` + `snd_seq_query_next_port` with a dual CAP filter (`CAP_READ + MIDI_GENERIC|MIDI_KEYBOARD`) per the spec's PR-108 enumerate contract; per-port connect failures are tolerated. Explicit mode decodes `(client << 8) | port` (Linux) / raw device id (WinMM) so `--midi-list-devices` output is directly bindable.
- **Channel filter** (`--midi-channel <1..16>`). Drops events with `channel != N` at drain time, BEFORE the CC dispatch switch — so channel mismatch costs nothing.
- **Scale-degree + velocity mapping (FR-010 / FR-011)**. Notes map through the active scale (`SCALES[cur_scale][K%7]`) the same way the L-system marker does, with octave offset clamped to `[-2, +4]`. Velocity 0 = Note Off. 11-voice pool with Q1 voice-stealing (idle → in-release → oldest).
- **CC dispatch (US2 / FR-020 / FR-022)**. Table-driven `CC_MAP[128]` routes CC#1/7/71/74/91/93 to the corresponding synth parameter; all other CCs (including CC#64, CC#123, General Purpose 1–4) are silently dropped per Principle VII. Delta = `(V - 64) * scale`, summing additively across multiple CCs to the same param. Compressor threshold runtime-tunable.
- **Disconnect (FR-034)**. ALSA `PORT_EXIT` / `CLIENT_EXIT` and winmm `MIM_CLOSE` set the atomic `g_run` shutdown flag from the producer side; `audio_midi_close` completes teardown on the audio thread. No auto-reconnect — synth continues from internal generative state, CC parameters retain last value.
- **--no-midi byte-identity (FR-050 / FR-053 / Constitution III v1.0.1)**. `audio_midi_init(-1)` keeps `g_enabled = 0` in BSS, so `audio_midi_enqueue` and `audio_midi_drain` short-circuit without touching the queue or any sine-table / voice-pool state. The 16-s `golden/regression_16s.sha256` is unaffected by `--no-midi`, the `--midi` / `--midi <N>` paths, or the absence of any MIDI flag at all.
- **Tests.** 23 unit tests across `tests/unit/test_midi.c` (`midi_scale_degree_mapping`, `midi_velocity_scaling`, `midi_octave_clamp`, `midi_voice_stealing`, `midi_no_midi_byte_identical`, The CC dispatch family T025a-k, `midi_cc_multi_sums_additive`, `midi_channel_filter_drops_non_matching`, `midi_list_devices_*`, `midi_note_on_off_live_dispatch`, `midi_open_close_round_trip`, `midi_open_wildcard_sentinel`). T019 directly hashes `golden/regression_16s.sha256` as a smoke check on the FR-053 contract.
- **Smoke test.** `tests/test_smoke_live.sh` now runs two sub-checks: audio (PulseAudio) + MIDI (`modprobe snd-seq-dummy` + `./synth --midi --no-ui` for 2s). The MIDI sub-check skips cleanly if snd-seq-dummy isn't available, so CI without the kernel module still passes the audio check.
- **Docs.** `ARCHITECTURE.md` (T041), `README.md` (T040 new `## MIDI` subsection: flag table + mapping contract + CC table + disconnect behavior + discoverability example), `CHANGELOG.md` (this entry, T042), `.specify/feature.json` (T043 new status registry, modeled on the existing `.specify/integrations/*.manifest.json` convention).
- **`audio_midi.c`** is the single source-of-truth for the gate. `g_enabled = 0` flips when `audio_midi_init(-1)` runs (= `--no-midi` opt-out) OR when `audio_midi_open(N)` fails (so `--midi <N>` against an unplugged controller can't leave the synth in a phantom-device state). `audio_midi_close` resets `g_enabled = 0` unconditionally. The atomic SPSC ring uses `__atomic_*_n` per the Constitution III cross-thread memory model.

Five PRs land 003 end-to-end: #102-#106 baseline (MIDI scaffolding + bind stubs + T041 ARCH refresh) → #107 (checklist sync, 36 [X] flips + 12 honest gaps) → #108 (T034/T035 platform enumerate + `MIDI_LIST_DEVICES_CAP`) → #109 (`--midi <N>` bind routing + `g_enabled` reset-on-failure fix).

## Recent: spec-kit bootstrap + Constitution III amendment to v1.0.1

The `001-stretto-baseline` capability surface now has the full spec-kit artifact set under `specs/001-stretto-baseline/`. Five new / refreshed documents:
- `plan.md` — C99 synth wired up, ≤48 KB UPX + 128 KB arena fits, all 10 principles PASS, project structure (single fixed-binary layout per plan-template Option 1), complexity tracking table empty (no principle violations).
- `research.md` — Phase 0 synthesis: twelve architectural decisions with rationale + alternatives considered. Documents why the synth picks Karplus-Strong + FM + wavetable + additive + super-saw + drum, the 6-layer generative state, 48 kHz × 2-ch × int16, the 128 KB arena, etc.
- `tasks.md` — seventy tasks organized by user story across Setup / Foundational / US1 / US2 / US3 / Polish (5 + 10 + 25 + 5 + 10 + 15). Each task uses the spec-kit checklist format (`- [ ] TID [P?] [Story?] Description with file path`).
- `quickstart.md` — CLI surface, key map, build commands, platform notes, out-of-scope list. Mirrors the operational info already present in this README + ARCHITECTURE.md.
- `CLAUDE.md` updated so the speckit agent-context marker now points at `specs/001-stretto-baseline/plan.md` (was a free-floating "read the current plan" stub).

Resolved analyze HIGH finding **D1**: Constitution Principle III vs spec SC-002 platform-scope wording mismatch (Principle III said "across runs and platforms"; SC-002 said "on the same platform"). Evidence-based decision (Path A): preserve the cross-platform invariant, document its actual scope. Amendment:
- `.specify/memory/constitution.md` — Principle III rewritten with the precise supported-build-target scope (Linux glibc + Windows winmm, both little-endian x86) and an explicit caveat that the cross-platform invariant holds by code construction (a Windows-side bit-exact regression runner is not currently in CI).
- Constitution bumped **1.0.0 → 1.0.1**, Last Amended 2026-07-06.
- `specs/001-stretto-baseline/spec.md` — SC-002 dropped `… on the same platform` qualifier; FR-020 amended to match (Principle III is non-negotiable so the requirement must align with the principle, not the other way around).
- `specs/001-stretto-baseline/quickstart.md` — same wording fix.
- `specs/001-stretto-baseline/plan.md` — Constitution Check row for Principle III reflects v1.0.1.

Net: no `… on the same platform` qualifier remains anywhere in the spec-kit artifact set.

Docs-only change (no `.c` / `.h` / `Makefile` touched). The bit-exact 16-s SHA-256 regression, unit suite, 4-seed multi-seed integration, live-mode smoke test, per-file coverage gates, and Windows cross-compile + UPX pack cannot regress from this change. The push-time "verify locally before pushing" gate from Constitution Principle VI is the contributor's responsibility before opening the PR. Per Principle VIII this entry documents the WHY (spec-kit pipeline bootstrap + cross-platform invariant scope honest-on-paper), not the WHAT of each file (the WHAT lives in the files themselves).

## Recent: per-section voice-family masking

- Sections now differ by which voice families play, not just by parameter bias. `section.c` adds a 7-bit voice-family mask (`section_voice_mask`): BODY/TENSION full ensemble, RESOLVE drumless, INTRO a randomized 1–3-voice subset from `INTRO_COMBOS[8]` chosen once per 96-bar cycle (seed-deterministic via a `prng()` draw in `schedule_bar_boundary` + the opening one in `gen_init`).
- `gen.c` schedulers consult the mask before triggering — but only the trigger calls are gated, never the PRNG / L-system / Markov / motif updates, so masking silences a voice without altering the rest of the piece.
- INTRO now opens sparse and oriented instead of full-density. Measured INTRO-vs-BODY RMS ratio 0.41–0.87 across seeds.

## Recent: portamento (glide) on super-saw bass

- Legato SUB bass re-triggers (previous note still above half sustain) slide ~50 ms to the new pitch instead of jumping. New top-level Voice fields `inc_target` / `glide_remain`; `voice_step` walks the oscillator increment linearly, rebuilding the ±detune each step. No extra PRNG draws.

## Recent: chord arpeggio (TENSION)

- TENSION chords arpeggiate — 8 events/bar cycling up the 3 voicing notes — instead of block triads. `section_chord_arpeggio` gates it; other sections stay block. Coverage-render bumped 16 s → 110 s so the TENSION branch is exercised.

## Recent: super-saw subtractive bass

- Bass switches from 1:1 FM to VOICE_SUB: 3 detuned band-limited saws (≈±0.78 %, reusing `WAVETABLE[4]`) summed and run through the SVF. Thicker, wider bass. No new `.rodata`.

## Recent: additive chord voice (BODY)

- VOICE_ADD: 8 sinusoidal partials at integer harmonics weighted by one of 4 drawbar profiles (`ADD_PROFILES[4][8]`). Used by the BODY section for an organ-like pad.

## Recent: wavetable chord voice (INTRO/RESOLVE)

- VOICE_WT: reads `WAVETABLE[8][256]` (built by `gen_wavetable.c`), linearly interpolating between adjacent single-cycle waveforms at a position swept by the per-voice pan LFO — an animated morphing pad. Section state machine selects chord synthesis per section (INTRO/RESOLVE wavetable, BODY additive, TENSION FM).

## Recent: master compressor + brickwall limiter

- New `compressor_process()` in `effects.c`. Feed-forward, stereo-linked envelope (drives both channels from `max(|L|, |R|)`). 4:1 ratio above threshold, ~5 ms attack / ~200 ms release at 48 kHz, +1 dB makeup gain, brickwall ceiling at 32 000.
- Master chain becomes: voice mix → reverb → delay → soft sat → compressor → `sat16`.
- Threshold runtime-tunable in `[8000, 30000]` via `l` / `L` keys; default 20 000.
- Status row gains `Lm:<n>` field.
- 5 new tests in new `tests/unit/test_effects.c`.
- Multi-seed clip count drops from "≤100 per render" to **0** on every seed.

## Recent: spec-kit + baseline spec

- Installed GitHub Spec Kit (`.specify/`, `.claude/skills/speckit-*`, `CLAUDE.md`).
- Wrote `.specify/memory/constitution.md` v1.0.0 encoding the 10 principles the project already enforces (3 NON-NEGOTIABLE: size budget, determinism, test discipline).
- Wrote `specs/001-stretto-baseline/spec.md` documenting what stretto does today across 3 prioritized user stories + functional requirements + measurable success criteria.

## Recent: long-term motifs

- New `motif.c` / `.h`. Ring buffer of the last 8 four-bar main-melody phrases (512 B + ~13 B state). Every ~30 bars with ~25% per-bar probability, replay one (verbatim or ±2 diatonic transpose) instead of L-system output for 4 bars.
- `gen.c` integrates: `gen_init` calls `motif_init`; `schedule_bar_boundary` calls `motif_bar_step`; `schedule_melody` swaps L-system for `motif_replay_at` (snapped to active mask) when `motif_in_replay()`.
- Counter-melody continues its 2nd-order Markov walk during replay — familiar main over a fresh counter is the contrast that makes the replay feel like a return.
- Status row gains `Mo:c` / `Mo:r` field (capture / replay).
- 8 new tests; `motif.c` at 97%.

## Recent: inter-voice listening

- Counter-melody now reads `cur_degree` (main melody's most recent degree) and biases the 2nd-order Markov walk away from unison and toward 3rd/6th consonances. Per-degree weight multiplied by an interval-consonance factor before sampling: unison × 0, 2nd × 64, 3rd × 192, 4th × 128.
- Bass plays a one-step diatonic approach note at the very first bass event of every new chord. Direction follows the previous chord root. Listener hears approach → root resolution instead of bass jumping between chord roots.
- `chord_progression.h` exposes `chord_progression_get_prev_root()`.
- Voices stop sounding like 5 parallel streams.

## Recent: 2nd-order Markov for counter-melody

- 1st-order `markov[7][7]` replaced with 2nd-order `markov2[7][7][7]` (343 B vs 49 B). Indexed by `[prev_prev][prev][next]`.
- Seeded at `gen_init` by replicating the existing 1st-order tuning across the prev_prev axis so day 1 character matches the old chain.
- `mutate()` drifts cells of `markov2` so distinct `(prev_prev, prev)` contexts evolve different transition tendencies over the piece.
- Pre-first-mutation behavior is byte-identical to the old code (multi-seed 4-second hashes unchanged); 16-second hash regenerated.

## Recent: Tier-3 cleanup wave (4 PRs)

Finished the post-audit Tier-3 cleanup:

- **config.h + named constants** — `SAMPLE_RATE` / `BUFFER_FRAMES` centralized; `gen_note_table.c` now reads them too (was duplicated). Three magic numbers in `voice.c` named (`KS_AVG_COEF`, `CUTOFF_LFO_SHIFT`, `CUTOFF_FENV_GAIN` / `CUTOFF_FENV_SHIFT`).
- **Test/build/bias cleanup** — `test_init_synth()` in `test.h` replaces five per-file setup helpers (legacy names kept as macro aliases so existing TEST bodies don't change). New `make debug` target builds `synth_debug` with `-O0 -g -DDEBUG` and separate `.dbg.o` filenames so it co-exists with the release build. `effective_mutate_interval()` centralizes the mutation-bias math that was inline at the gen_step call site.
- **`gen_step` decomposition** — was ~210 LOC, now ~25 LOC dispatcher delegating to five static-inline schedulers (`schedule_bar_boundary`, `schedule_drums`, `schedule_bass`, `schedule_chord`, `schedule_melody`) plus `compute_active_mask`. LTO folds the inlines; Windows binary size unchanged.
- **Status row decomposition** — `ui_draw_oscilloscope` was 138 LOC doing two jobs; split into `build_status_row` and `build_oscilloscope_grid` with shared `append_num` / `append_str` helpers and file-scope `COL_*` ANSI macros.

All four refactors are mechanical — bit-exact regression passes with the existing golden across every PR.

## Recent: adaptive density

- New `density.c` / `.h` module. `tension = popcount(active_mask) * 18 + gate_prob >> 2`. Counter-cyclical biases: high tension yields negative gate/reverb deltas (pull back when busy), low tension yields positive (fill in when sparse).
- Composes with `section.c` additively. Both modules' reverb biases sum before being pushed to `effects.c::reverb_set_wet_bias`. Gate bias adds to the section + user value at the melody trigger clamp step.
- Pure function of current bar state — no PRNG, no persistent state beyond the cached tension byte. `--seed N` reproducibility preserved.
- Status row gains `Td:<n>` field (yellow).
- 7 new unit tests, `density.c` at 100%. Total unit tests 88 → 95.

## Recent: unit tests for mixer / wav / keys

- 20 new tests across `tests/unit/test_mixer.c` (3), `tests/unit/test_wav.c` (2), `tests/unit/test_keys.c` (15). Covers `render_chunk` contract, WAV header bytes against RIFF/WAVE/fmt/data spec, and every key dispatcher branch.
- `effects.c` coverage jumped 82% → **100%** (test_keys exercises every effects setter).
- `main.c` coverage rose to 96%.
- CI gates raised: `effects.c` 80% → 95%, `main.c` 60% → 90%.
- `ui.c` gains a small ergonomic fix: `ui_show_help` and `ui_clear_screen` early-return when `no_ui` is set, matching the existing `--no-ui` "no terminal I/O" contract and keeping test output quiet.

## Recent: CI per-file gates + size budget + arena to 100%

- CI workflow gates per file with a threshold map: pure-synth modules (arena, voice, gen, section, mixer) at ≥95%; lsystem / chord_progression / wav at ≥90%; effects at ≥80%; main at ≥60%. Tightens over time as coverage grows.
- Interactive modules (ui.c, keys.c, audio_pulse.c) excluded from measurement; comment in the workflow documents why.
- New CI step: Windows packed binary size budget of 48 KB (current is 32 KB; "<64 KB" stated goal). PRs that exceed the budget fail.
- arena.c driven from 80% to 100% by a new fork-based test that verifies the OOM exit path. Total unit tests: 68.

## Recent: coverage build isolated under build_cov/

- `make coverage` now writes every artifact (instrumented `.o`, `.gcno`, `.gcda`, `synth_cov`, `.cov` test binaries) into `build_cov/`. The repo root sees only the normal build's outputs.
- `make coverage` and `make test-unit` can be alternated without `make clean`. The known issue documented in earlier commit messages is fixed.
- Silent bug fix: unit-test coverage was previously linking the non-instrumented `.o` files (so coverage was never aggregated correctly). Now correctly uses the instrumented subset.
- `.gitignore` extended to cover `*.d` (gcc -MMD output), `build_cov/`, `synth_cov`, `*.gcda/gcno/gcov`, and unit-test binaries.

## Recent: main.c split into ui / audio / mixer / wav / keys

- `main.c` 783 → **78 LOC** (90% reduction). Six new modules carve out tightly-scoped concerns:
  - `mixer.c` (19 LOC) — `render_chunk()`, single source of the master-bus chain.
  - `wav.c` (52 LOC) — `render_wav()` + WAV header.
  - `ui.c` (308 LOC) — terminal raw mode, oscilloscope, status row, help overlay.
  - `keys.c` (47 LOC) — key dispatcher. Removed ~50 LOC of duplication between the Linux and Windows audio backends.
  - `audio_pulse.c` (147 LOC) — Linux PulseAudio playback.
  - `audio_winmm.c` (102 LOC) — Windows waveOut playback.
- `audio.h` provides a one-function interface (`audio_play()`); platform backend selected at link time.
- Bit-exact regression PASSES with the existing golden — the refactor is purely mechanical.

## Recent: Makefile pattern rules + auto-deps

- Replaced 16 hand-written per-file recipes with 2 pattern rules (`%.o: %.c`, `%.win.o: %.c`).
- Added `-MMD -MP` so gcc auto-generates `.d` files capturing real `#include` dependencies; the trailing `-include` picks them up.
- Adding a new module is now 2 lines (OBJS and WIN_OBJS). Header-dependency bugs become impossible.
- `OBJS_NO_MAIN = $(filter-out main.o,$(OBJS))` so the unit-test link line auto-extends with new modules.

## Recent: effects extraction

- New `effects.c` / `effects.h` module pulls master-bus delay, Schroeder reverb, soft saturation, and the shared `sat16` helper out of `main.c`.
- Removed the three-file weak-stub workaround that the section-bias work had introduced. `reverb_set_wet_bias()` is now a normal exported function.
- `voice.c`'s two inline int16-saturation expressions replaced with `sat16()` calls (no behavior change; less duplication).

## Recent: song-section state machine

- New `section.c` / `section.h` module — 4-section state machine (INTRO → BODY → TENSION → RESOLVE), 96-bar full cycle (24 bars per section).
- Per-section biases on gate, filter cutoff, reverb wet, mutation interval (continuous, crossfade across 8 bars centered on each boundary); kick pattern + L-system character (discrete, switch at boundary).
- Determinism preserved (section is a pure function of `bar_count`, no PRNG).
- Status row gains `Sec:<name>` field. 10-minute renders now have audible long-form shape.

## Recent: probabilistic chord progressions

- New `chord_progression.c` / `.h` module. Chord function root advances every 2 bars via a Markov chain. All chord triggers within those 2 bars share the same root, so harmonic motion happens at a slow ambient pace rather than per-bar churn.
- Two 7x7 weight tables (~98 B `.rodata`):
  - `CHORD_MARKOV_MAJOR` for Lydian / Mixolydian - biased toward V to I, IV to I, vii to I, ii to V.
  - `CHORD_MARKOV_MINOR` for Dorian / Phrygian / Locrian / Harmonic Minor - modal-friendly VII-i, iv-i, no strict dominant pull.
- Chord trigger rebases each voicing degree: `(pattern[i].degree + current_root) % 7`. Voice-leading octave-shift unchanged.
- Bass tracks the current chord root - its root/fifth alternation now follows the chord function rather than always playing scale degree 0/4.
- One-way coupling: gen.c passes `prng()` output and `cur_scale` to `chord_progression_step()`. The module never reads gen.c state.
- Status row gains `Cr:<n>` field (current chord root 0..6).
- 5 new unit tests in `tests/unit/test_chord_progression.c`. Coverage on the new module: 91.3%.

## Recent: L-system melodic phrase generator

- New `lsystem.c` / `.h` module replacing the Markov walker on the main melody. Counter-melody keeps Markov so the two lines contrast (phrased vs walked).
- 6-symbol alphabet (u, U, d, D, r, .) over scale-degree relative moves + rests.
- 3 hand-tuned characters (stepwise, leaping, sparse) selected by mutation. Each character has a 6-rule production table.
- 3-generation rewrite into a 256-byte output buffer per `lsystem_reset()`. Walker reads sequentially, snaps each pointer position to the nearest in-mask degree, returns `LSYSTEM_REST` for the rest symbol so the caller skips the trigger (breathing).
- `mutate()` calls `lsystem_mutate()` with ~33% probability per event. Mutation re-rolls one rule's RHS (50%), cycles character (25%), or swaps an axiom symbol (25%) - drift the melodic style across the piece.
- Memory cost: ~410 B static state.
- 6 new unit tests in `tests/unit/test_lsystem.c`. Coverage on the new module: 93.1%.

## Recent: testing + CI

- Hand-rolled unit-test framework at `tests/unit/test.h` (~130 LOC, `TEST(name) {...}` registration via constructor attributes plus assertion macros).
- 49 unit tests across `tests/unit/test_arena.c`, `test_voice.c`, `test_gen.c`. Coverage: `arena.c` ~80%, `voice.c` ~98%, `gen.c` ~97%.
- `tests/test_multi_seed.sh` renders 4 seeds, asserts determinism, distinct sha256s, audio characteristics within bounds, plus golden-hash regression in `golden/regression_multiseed.sha256.txt`.
- `tests/test_smoke_live.sh` spawns `./synth --no-ui` under a 2 s timeout, accepts clean exit / SIGTERM, fails on segfault, auto-skips without PulseAudio.
- New Makefile targets: `test-unit`, `test-multiseed`, `test-smoke`, `coverage`, `golden-multiseed`.
- GitHub Actions CI (`.github/workflows/ci.yml`) runs the full suite on push and pull-request to `main`, plus Windows cross-compile. Uploads `stretto.packed.exe` and coverage log as build artifacts. Per-file coverage gate at 80%.

Two bug fixes uncovered by the new tests:

- `gen_seed(0)` and `gen_seed(1)` produced identical state. The old ternary `hash32(seed ? seed : 1u)` collapsed both to `hash32(1)`. Fix: XOR the seed with `0xDEADBEEFu` before hashing so all seeds map to distinct chains.
- `tcgetattr` exited synth with code 1 when stdin had no TTY (script invocation, smoke test). `--no-ui` now skips `term_raw_mode` entirely; live mode without TTY runs cleanly until SIGTERM.

## Recent: cleanup pass

- Removed dead `drum_attack` / `drum_release` placeholder arrays in `voice_pool_trigger_drum` that were marked `(void)` for-future. The actual per-drum-type release table is in `env_step`; per-drum attack is just `role_attack[ROLE_DRUM]`.
- Pruned Makefile `clean` target of legacy experiment artifacts (synth.upx, synth.test, synth.orig, synth.unpacked, synth.xz, synth.lto.o, synth_xz.h, start.c, stub.c) that haven't existed for many PRs.
- Reorganized `.gitignore` into labeled groups; added Windows artifacts (stretto.exe, stretto.packed.exe, *.win.o) that were previously showing as untracked.

## Recent: filter controls

- Runtime cutoff and resonance, live-tunable via `c`/`C` and `n`/`N`.
- Per-role cutoff/Q offset tables (bass darker, melody open, drums heavily damped).
- Per-voice cutoff LFO modulation, reusing the existing per-voice pan LFO at zero new state. Depth adjustable live via `m`/`M`.
- Multi-mode filter: LP / HP / BP / notch, cycled via `t`. SVF natively computes all four outputs; `voice_step` selects.
- Chord-voice filter envelope: separate ADSR feeds cutoff modulation only for chord voices. Each chord trigger sweeps the filter open then closed.
- `mutate()` drifts cutoff and resonance ~50% of the time it fires, so the timbre evolves over long timescales.
- Status row gains `F:<cutoff> N:<resonance> L:<lfo_depth> T:<mode>` fields.
- User base ranges deliberately tighter than effective-value clamps so LFO + filter-envelope modulation always lands without losing swing at the top of the dial:
  - `svf_f_base`: user [30, 180], effective clamp [20, 230].
  - `svf_q_base`: user [0, 180], effective clamp [0, 220].

## Recent main-branch work (since stereo)

### Windows port
- Native Windows binary `stretto.exe` via MinGW cross-compile (`make win`). No WSL involved at runtime.
- Win32 `waveOut` audio backend on Windows (4 cycling buffers of 1024 frames, CALLBACK_EVENT, links `winmm.lib`). Bypasses WSLg's broken RDP audio pipe entirely.
- Platform-abstracted terminal layer (`term_get_size` / `term_read_key` / `term_raw_mode` / `term_restore_mode`) so the oscilloscope + status row + key handler work the same on Linux and Windows. Windows uses `SetConsoleMode` with `ENABLE_VIRTUAL_TERMINAL_PROCESSING` for ANSI escapes and `_kbhit`/`_getch` for non-blocking key input.
- Size-optimized Windows build: 529 KB → 30 KB packed via `-Os -flto + section gc-sections + strip + UPX`. `make winpack` packs in one step.

### Audio quality
- 48 kHz native sample rate (was 44.1 kHz). WSL/PulseAudio's 44.1 → 48 resampler was broken on the user's machine; switching native eliminates that path. All sample-count constants (envelope timings, reverb delays, samples per substep, LFO increments) rescaled to preserve identical musical timing at the new rate.
- Stereo output with per-voice panning. Voices have role-based base pan positions plus a slow per-voice LFO for continuous motion in the stereo field. Linear pan law, applied at mix time.
- Per-voice peak normalization. 50 ms measurement window after each trigger; gain scales the voice output toward a common peak target (16000) with a 4× cap. Equalizes perceived loudness between bass (FM 1:1, soft) and chord (FM 2:1, bright).
- LFO pitch detune on FM voices (~5 cents peak chorus). Reuses the existing pan LFO at zero state cost.
- Master-bus stereo delay (250 ms, two independent buffers per channel) with feedback (default ~0.55).
- Master-bus Schroeder reverb. 4 parallel comb filters → 2 series all-pass per channel, with prime delays slightly different L/R so the tail keeps stereo separation. RT60 ~1.5 s.
- Soft cubic saturation `y = x - x^3 / 2^31` on the master bus. Transparent at typical levels; smoothly compresses peaks.

### Generative
- Time-seeded PRNG by default — every launch sounds different. `--seed N` overrides for reproducible runs (used by the regression test).
- Dynamic mutation rate. Triangle LFO sweeps the interval between 1 bar (busy) and 16 bars (calm) over a ~4.3-min cycle so the piece alternates between dense and sparse sections.
- True 3-against-4 polyrhythm via 48-substep bar (was 16-step). Bass 3 events vs chord 4 events fit cleanly. LCM(3, 4, 16) = 48.
- Bouncing bass — 4 events per bar at substeps 0, 18, 24, 42 (long-short alternating). Beats 1 and 3 anchor tempo; offbeats anticipate. Alternates root/fifth with bar parity swap.
- Voice leading on chord triggers. Each new chord pitch octave-shifts toward the running chord centroid for stepwise motion instead of leaps.
- Counter-melody: second melodic line on its own Euclidean rhythm + Markov walk, transposed +12 semitones to occupy a different register.
- Chord voicing variety: triad / seventh / sus4 / sus2 / inv1 / inv2 rotating per bar.
- Probability gates on Euclidean hits. `gate_prob` (default 200/256) drops some hits for melodic breath; drifts via mutation; live-tunable with `g`/`G`.

### Scales
- Six modes: D Dorian, D Lydian, D Phrygian, D Locrian, D Harmonic Minor, D Mixolydian. The `s` key cycles between them in live mode. Scale never changes automatically. Status row shows current scale.

### Drums
- 11-voice pool (was 8): added kick (slot 8), snare (9), hihat (10) as new `VOICE_DRUM` type with `ROLE_DRUM`.
- Synthesis: kick is a sine pitch-sweep + 5 ms noise attack click; snare is noise-dominant (90/10) with a 200 Hz body; hihat is pure white noise. Per-drum-type linear envelope releases (kick 150 ms / snare 100 ms / hihat 30 ms).
- Rotating pattern banks: kick 4 patterns, snare 3, hihat 5. Coprime sizes → LCM(4, 3, 5) = 60 bars before exact repeat.
- Per-drum-type post-normalization gain (kick 3×, snare 2.5×, hihat 1.5×) so drums sit on top of the harmonic mix.

### UI
- Color heat-map oscilloscope (silence dim gray → blue → cyan → green → yellow → magenta → red peak), single `write()` syscall per frame.
- Expanded status row: M (mod_depth), S (scale), V (11 activity dots colored by role), G (gate), R (reverb wet), D (delay wet/feedback), deg (Markov walk position), act (active scale-degree mask), chord (current voicing name).
- Help screen toggled by `?` listing all live keys.

### Polish
- ALSA → libpulse-simple → pa_stream + threaded mainloop on Linux. Final libpulse architecture matches paplay's exactly.
- ALSA latency bumped to 300 ms while the WSLg crackling investigation was ongoing; retained as the PulseAudio buffer target.

## Pre-stereo work (recent main-branch)

### Code quality / cleanup
- Removed dead `voice_pool_trigger` (non-role variant); only the role-aware API is used.
- Inline rationale comments at four points that previously required reading commit history: SVF int32 widening, `MUTATE_BARS` deviation from PLAN.md, Markov weights, Rule 110 + Rule 30 pairing.
- ALSA underrun recovery via `snd_pcm_recover` (later replaced when moving to libpulse, then to waveOut on Windows).
- `--render <seconds>` input validation via `strtol`.
- Makefile housekeeping: `STRIP_TARGET` / `PACK_TARGET`, `UPX_BIN` / `UPX_FLAGS`, `make clean` removes abandoned experiment artifacts.

### Earlier synth features
- True Bjorklund Euclidean rhythm masks replace the floor-distributed approximation.
- Per-voice roles: bass / chord / melody with role-scoped envelope and synth parameters.

### Earlier audio fixes
- SVF state widened `int16_t` → `int32_t` with int16 saturation at output. Eliminated resonance-wrap clicks (395 → 0 per 16 s render).
- Default FM `mod_depth` reduced 6000 → 1500 to cut aliasing (HF energy >8 kHz dropped 45% → 12%).

## Phase 5 (PR #4)

- Terminal UI: ASCII oscilloscope, raw stdin via termios, atexit restore.
- Live keyboard controls: SPACE (force mutate), `+`/`-` (tempo ±10%), `q` (quit).

## Phase 4 (PR #3 series)

- UPX `--ultra-brute` packing; binary fits demoscene-tier sizes.
- Direct ioctl path on `/dev/snd/pcmC0D0p` explored, then reverted to libasound for WSL compatibility (PR #6).

## Phase 3 (PR #2)

- Generative MVP per PLAN.md section I:
  - Rule 110 CA evolves active-degree mask per bar.
  - First-order Markov chain over 7 D-Dorian degrees.
  - Two parallel Euclidean rhythm masks combined for melody triggers.
  - Mutation every 4 bars (deviation from PLAN.md's 16; documented).
- Build adds `gen_euclid_table.c` as a fourth build-time generator.

## Phase 2 (PR #1)

- Static `pool[65536]` arena with 8-byte-aligned bump allocator.
- Voice struct unioning Karplus-Strong and 2-op FM variants. ADSR per voice.
- 4-voice polyphony, hard-coded C-major arpeggio for testing.
- Build-time generators for envelope curve and per-MIDI-note tables.

## Phase 1 (PR #1)

- Hard-coded 440 Hz sine via 1024-entry int16 LUT.
- ALSA `snd_pcm_writei` live playback at 44.1 kHz S16_LE mono.
- `--render <seconds> <out.wav>` mode.
- Bit-exact regression test (`tests/test_bitexact.sh`, `golden/regression_16s.sha256`).

## Initial commit

- `PLAN.md` design document and project skeleton.
