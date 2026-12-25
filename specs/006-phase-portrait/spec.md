# Feature Specification: Phase portrait display

**Feature Branch**: `123-phase-portrait`

**Created**: 2026-12-23

**Status**: Implemented, except SC-004: draws over 1 ms occur (numbers and causes in plan.md)

**Input**: Replace the live oscilloscope with a phase portrait of Stretto's own audio. The design below is decided.

## Clarifications
- Q: Shape? A: square, centred (FR-003)
- Q: Fade? A: 256 greys (FR-006)
- Q: Other texts? A: update stretto.1, --help, ui.h, windows-smoke.md (FR-013)
- Q: Rename draw function? A: yes, with backend calls (FR-012)
- Q: Classic console braille? A: test, then decide (FR-007)

## User Scenarios & Testing *(mandatory)*

### User Story 1 - Watch the portrait while listening (Priority: P1)

A listener runs Stretto live in a UTF-8 terminal and sees a phase portrait of the audio where the oscilloscope was, with the status panel or row unchanged above it.

**Why this priority**: It is the feature.

**Independent Test**: Run live in a UTF-8 terminal; also build frames from a known signal and inspect the bytes.

**Acceptance Scenarios**:

1. **Given** audio is playing, **When** a frame is drawn, **Then** the portrait is drawn in braille cells in off-white and greys only.
2. **Given** a dot was lit, **When** no new sample hits it, **Then** it fades each frame and disappears below about 25% brightness.
3. **Given** the audio level changes, **When** frames are drawn, **Then** the zoom follows it: at once when louder, gradually when quieter.
4. **Given** silence, **When** frames are drawn, **Then** drawing continues with no division by zero.

### User Story 2 - Terminals without UTF-8 (Priority: P2)

A listener whose terminal is not UTF-8 sees the same portrait, one ASCII character per cell.

**Why this priority**: Without it such terminals would show unreadable bytes.

**Independent Test**: Build frames with UTF-8 off and check that the portrait is ASCII.

**Acceptance Scenarios**:

1. **Given** a terminal that is not UTF-8, **When** a frame is drawn, **Then** each cell's character is chosen by how many of its 8 dots are lit.

### User Story 3 - The terminal is left as it was found (Priority: P2)

A Windows listener quits and the console has its original output code page and mode.

**Why this priority**: A changed code page would outlive the program.

**Independent Test**: Note the code page, run and quit, compare.

**Acceptance Scenarios**:

1. **Given** a Windows console, **When** Stretto leaves through any path that restores the console mode, **Then** the original output code page is restored too.

### Edge Cases

- Silence, and full-scale input.
- Terminals with 1 or 2 rows.
- Terminals 120 or more columns wide, and very tall ones.
- Resize between frames.
- NO_COLOR set: no colour escapes in the frame.
- --no-ui or redirected output: nothing is drawn.
- Help overlay open: drawing pauses, as now.
- Terminal slow or paused (Ctrl-S on Linux, text selected in a Windows console): frames are dropped, the sound goes on.

## Requirements *(mandatory)*

### Functional Requirements

- **FR-001**: The oscilloscope MUST be replaced by a phase portrait computed with integer arithmetic only.
- **FR-002**: The signal MUST be mono = (L + R) >> 1, then acc += mono - (acc >> 6); x = acc >> 6.
- **FR-003**: Each sample MUST plot x now (horizontal) against x from 220 samples earlier (vertical), centred, with one scale for both axes, so the plot is square. Filter state and history MUST carry across frames.
- **FR-004**: The zoom MUST come from a running peak that rises at once, decays by 251/256 per frame (about 0.98), and has a floor above zero.
- **FR-005**: Every dot MUST fade by 205/256 per frame (about 0.80) and disappear below about 25%.
- **FR-006**: On a UTF-8 terminal the portrait MUST use braille cells (2x4 dots), off-white fading through greys in 256-colour codes, with no other colour. Red, green, blue and yellow stay reserved for bass, chord, melody and drums in the voices line.
- **FR-007**: On a terminal that is not UTF-8 the same portrait MUST use one ASCII character per cell, chosen by the count of lit dots.
- **FR-008**: On Windows the console output code page MUST be set to UTF-8 and the original restored on every exit path that restores the console mode.
- **FR-009**: The old oscilloscope code MUST be deleted.
- **FR-010**: The status panel, small-terminal row, help overlay, NO_COLOR and --no-ui MUST work as they do now, except that --no-ui on Linux no longer reads keys (FR-014).
- **FR-011**: The portrait MUST be the largest square that fits the area the oscilloscope used (the first 120 columns at most), and a frame MUST never overrun the output buffer.
- **FR-012**: There MUST be no new runtime dependency and no change to rendered audio or goldens. In audio_pulse.c and audio_winmm.c only the call of the draw function changes: its name, and a third argument that says the audio loop is behind. In audio_pulse.c a clean quit also restores the terminal before it prints the resume line.
- **FR-013**: README, ARCHITECTURE, CHANGELOG, stretto.1, the --help text, the ui.h comment and scripts/windows-smoke.md MUST describe the new display, stating facts only: no quality claims, and no test results in README.
- **FR-014**: The display MUST never interrupt the sound. On Linux the wait for a full terminal MUST be capped at 8 ms per frame, however the terminal behaves. On Windows the audio loop MUST NOT make console calls while the display runs. When the loop is behind, the frame MUST be built but not sent. On Linux, headless mode MUST NOT read keys.

### Key Entities

- **Dot grid**: brightness of every dot, kept between frames.
- **Signal history**: filter state and the last 220 filtered samples.
- **Running peak**: the zoom reference.

## Success Criteria *(mandatory)*

Each is reported with its measured value.

- **SC-001**: Bit-exact golden and multi-seed tests pass with no golden regenerated.
- **SC-002**: All three size caps pass: Windows packed 49 152 B, Linux packed 34 816 B, Linux stripped 57 344 B. No cap is raised; if one would be exceeded, work stops and the numbers are shown.
- **SC-003**: At 80x24, over 60 s renders of seeds 1, 7, 42 and 1234, on every seed: median share of portrait rows with a lit cell at least 60%; 10th percentile at least 33%; 95th percentile zoom change per frame at most 6%.
- **SC-004**: Worst-case draw time under 1 ms per frame on the development machine, excluding the terminal write; the write time is reported separately. **NOT MET** (2026-12-25): a draw takes at most 0.23 ms back to back, but single draws in live runs take longer; see plan.md.
- **SC-005**: No buffer overrun at 120 columns and a very tall terminal.
- **SC-006**: Unit tests cover silence, full-scale input, braille output, ASCII fallback, NO_COLOR and 1-2 row terminals; the ui.c coverage gate passes.
- **SC-007**: Linux and Windows builds pass.
- **SC-008**: README, ARCHITECTURE and CHANGELOG describe the new display.
- **SC-009**: No gap in the sound over 60 s of music (seed 7) at 120x40 and maximized, and none while the terminal is paused for 5 s, on Linux and Windows.

## Constitution Check (v1.4.4)

| Principle | How this feature complies |
|---|---|
| I Tiny binary (binding) | SC-002. Recorded page headroom is 324 B; crossing one 4 KB page is accepted, raising a cap is not. |
| II C99 and Zig | Change is in C; no new dependency. |
| III Deterministic (binding) | Integer only; audio path untouched; SC-001. |
| IV Ambient aesthetic | Rendered audio unchanged; the display no longer interrupts live audio (FR-014, SC-009). |
| V Modular | The portrait stays in the ui module; no new module edge. |
| VI Test discipline (binding) | SC-006. |
| VII No partial features (binding) | Fallback, tests and docs ship with the portrait; old code is removed. |
| VIII Why, not what | Comments explain constants and constraints only. |
| IX Cross-platform (binding) | Linux and Windows both covered; FR-008; SC-007. |
| X Generative > random | Not affected. |

## Assumptions

- Frames are built on the audio loop, about 47 per second (48000 / 1024). A slow terminal shows fewer.
- A scratch version compiled to about 1,070 B of code and 62 KB of .bss, without the fallback. The shipped arrays are larger: a 57 600 B dot grid and a 114 688 B frame buffer (two of them on Windows).
- Size figures are the last recorded ones and are measured again during implementation.
