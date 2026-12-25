# Tasks: Phase portrait display

**Input**: [spec.md](spec.md), [plan.md](plan.md). Tests come before the code they cover.

## Phase 1: Setup
- [x] T001 Copy the tree to a build directory outside the checkout; check the tools (gcc, zig, mingw, upx, kcov); build origin/main and record its sizes and page headroom.

## Phase 2: Foundational
- [x] T002 Declare `ui_draw_portrait`, `ui_build_frame` and `UI_FRAME_CAP` in ui.h; change the call line in audio_pulse.c and audio_winmm.c.

## Phase 3: User Story 1 - the portrait (P1, MVP)
Test on its own: build frames from known signals and inspect the bytes.
- [x] T003 [US1] In tests/unit/test_ui.c replace the scope tests with: silence, full-scale input, braille bytes, trail fade, NO_COLOR, 1 and 2 row terminals, 120 columns x very tall with guard bytes, resize between frames. See them fail.
- [x] T004 [US1] In ui.c add the filter, history, running peak, dot grid, square plot and braille output; delete `build_oscilloscope_grid`.
- [x] T005 [US1] Measure signal levels on seeds 1, 7, 42, 1234; ask for the silence floor.
- [x] T006 [US1] Measure rows share, zoom change, draw time and terminal write time.

## Phase 4: User Story 2 - ASCII fallback (P2)
Test on its own: build frames with UTF-8 off.
- [x] T007 [US2] In tests/unit/test_ui.c add the ASCII fallback and locale-variable tests. See them fail.
- [x] T008 [US2] In ui.c add the ramp and the LC_ALL, LC_CTYPE, LANG check.

## Phase 5: User Story 3 - Windows console restored (P2)
Test on its own: compare the code page before and after a run.
- [x] T009 [US3] In ui.c save, set and restore the console output code page.
- [x] T010 [US3] Build the Windows exe; check the code page before and after a run and the braille in the classic console; ask how to handle the result.

## Phase 6: Polish
- [x] T011 [P] Update the --help strings in main.c and the comment in ui.h.
- [x] T012 [P] Update README.md, ARCHITECTURE.md, CHANGELOG.md, stretto.1 and scripts/windows-smoke.md.
- [x] T013 Run the bit-exact, multi-seed, unit, coverage, size-gate and Windows builds; record the measured value of each exit criterion.
- [x] T014 Independent check of the diff by a separate reviewer.

## Phase 7: The sound never waits for the display (FR-014, reopened after T014)
- [x] T015 In ui.c move the write loop unchanged into `ui_write_frame`. Add the tests and see them fail: full output, slow output and late frame in tests/unit/test_ui.c; colour reset (with and without NO_COLOR) and non-blocking stdout in tests/test_smoke_live.sh.
- [x] T016 Linux: cap the wait at 8 ms per frame, then drop the rest; make stdout non-blocking; reset the colour on quit.
- [x] T017 Windows: pass the late flag from audio_winmm.c; make every console call from a console thread in ui.c; add the help overlay to scripts/windows_smoke.py.
- [x] T018 Time both platforms with music at 120x40, maximized and paused (SC-009).
- [x] T019 Update the texts, repeat T013, and have the whole change checked again by a separate reviewer.
- [x] T020 Fix what that check found: the resume line on a full terminal, the cap's precision, the colour before the help overlay, Ctrl+Break, the key check in headless mode, and smoke checks that never entered raw mode.

## Dependencies
T001 -> T002 -> US1 -> US2 -> US3 -> Polish -> T015 -> T016 -> T017 -> T018 -> T019 -> T020. US2 and US3 need US1. T011 and T012 can run in parallel.
