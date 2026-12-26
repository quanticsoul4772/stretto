# Windows Live-Path Smoke Runbook (native validation)

**Audience**: developers validating `stretto.exe`'s **native Windows
live path** — waveOut audio, the real-console UI, keystroke handling,
and the winmm MIDI surface. Complements `tests/test_crossplatform.sh`
(render bit-exactness, which never exercises the live path) and
`scripts/midi-smoke.md` (MIDI bench validation).

First systematic run: 2026-07-11 (069 arc) on Windows 11 — all
automated checks passed; findings recorded per section below.

| Field | Value |
|---|---|
| Surface | waveOut live audio (`audio_winmm.c`), console UI (`ui.c` `_WIN32` half), winmm MIDI (`audio_midi_winmm.c`) |
| Automation | `scripts/windows_smoke.py` (this runbook's automated half; needs Python 3 + optionally `pip install pywinpty` for the real-console checks) |
| Manual-only | Ctrl-C-as-keystroke (§6) — pty layers cannot emulate keyboard Ctrl-C |

## ⚠ The spawn rule (learned twice, kept forever)

The synth is a **live audio** program: a leaked process is not silent
CI debris, it is sound in the operator's room. Every spawn in every
harness gets a hard deadline, and cleanup that works however the harness
ends, killed included.

Stop only the process you started, through its handle or its id, never
by name: the operator may be playing another `stretto.exe`.

```
taskkill //F //PID <pid>          # Git Bash
taskkill /F /PID <pid>            # cmd / PowerShell
```

`scripts/windows_smoke.py` enforces this with per-phase timeouts, stops
each process it started, and runs inside a job object that Windows ends
together with the script. Do not write a synth-spawning check without a
deadline and a cleanup like these.

## 1. Build

```bash
# from WSL (mingw cross-compile; no Windows toolchain needed)
make win        # -> stretto.exe at the repo root, runs natively
```

## 2. Automated half

```bash
# from Git Bash on the Windows host, repo root:
python scripts/windows_smoke.py
```

Covers, each with observable pass/fail and a deadline:

| # | Check | Expectation |
|---|---|---|
| 1 | `--version` / `--help` | exit 0, `stretto <ver>` / `usage:` on stdout |
| 2 | Native-FS render determinism | two `--render 4 --seed 42` runs byte-identical; if a WSL `synth` sits in the repo root, its hash must match too (cross-platform bit-exactness, live re-check) |
| 3 | stdout-dash piping | `--render 2 - \| file` byte-identical to file render (Git Bash pipes are binary-safe; PowerShell < 7.4 is NOT — documented in README) |
| 4 | winmm MIDI, zero-input-device host | `--midi-list-devices` → contract message, exit 0; `--midi` / `--midi N` / `--midi-default` → exact contract errors, exit 1 |
| 5 | waveOut live smoke | `--no-ui` survives 6 s (device opened, no crash), then is terminated BY THE HARNESS (expected — TerminateProcess, no exit-code assertion) |
| 6 | Real-console UI (needs pywinpty) | ConPTY session: ANSI escapes + rich status panel render (`stretto` + `scale`, UI mode engaged, not degrade); `?` shows the help overlay, `?` again closes it; `s` then `q` → clean exit 0; resume line contains `--seed` and `--scale lydian` |
| 7 | NO_COLOR (needs pywinpty) | ConPTY with NO_COLOR=1: status panel renders with zero SGR sequences; `q` exits 0 |
| 8, 9 | `q` and Ctrl+Break overlap | in a console without a window, both orders: the process waits for the running restore, ends, and the console modes and code page are back |
| 10 | Console closed | pseudo-console closed while playing, alone and overlapping a quit in both orders: the process ends by itself |
| 11 | The sound goes away (CI only) | the Windows audio service is stopped while `--no-ui` plays: exit 1, with the reason and the resume line. Skipped elsewhere, because it silences every program |

Sections 8 and 9 force the overlap in the shipped exe by pausing its
main and console threads from outside. The break goes only to the
process group of the exe they started.

## 2b. CI variant (079)

`.github/workflows/windows-smoke.yml` runs ALL eleven sections weekly
(Mon 05:17 UTC), on manual dispatch, and on pushes to main touching the
Windows/UI surface. Two jobs:

- **build-reference** (ubuntu-24.04, the golden image): `make && make
  win` in ONE tree (shared generated tables), renders the 4 s seed-42
  Linux reference and uploads `stretto.exe` + `reference.sha256`.
- **windows-smoke** (windows-2025): installs a VB-CABLE virtual audio
  endpoint via `LABSN/sound-ci-helpers` (SHA-pinned; Scream's signing
  cert expired 2023 and is a non-starter on hosted runners), preflights
  the endpoint with `sounddevice`, drops the reference hash at
  `scripts/reference.sha256` (turning section 2's cross-platform
  bit-exactness check LIVE - previously dev-box-only via
  `tests/test_crossplatform.sh`), then runs this script.

Stays manual on the desk: §6 Ctrl-C-as-keystroke (ConPTY cannot emulate
it) and real-speaker listening. Caveats: GitHub emails scheduled-run
failures to whoever last modified the cron line, and auto-disables
schedules after 60 days of repository inactivity. These jobs must NEVER
be added to the main-protection ruleset (no pull_request trigger - a
required context from here would block every PR).

## 3. Known CRT quirk (not a bug)

The headless-degrade notice ("stdin/stdout is not a terminal") IS
printed on Windows, but MS CRT **fully buffers redirected stderr**
(glibc never buffers stderr) — so a hard-killed process discards it.
Normal exits flush. If a redirected-stderr capture looks empty after a
kill, that is the buffering, not a missing notice.

## 4. ConPTY input limits (why §6 exists)

Writing bytes to a pseudo-console's input pipe is not pressing keys:
conhost's input layer decides what the client sees. Printable keys and
`q` pass through; a raw `0x03` does **not** arrive as a Ctrl-C
keystroke (verified 2026-07-11 — it is swallowed: neither a KEY_EVENT
nor a CTRL_C_EVENT reaches the app). Any automated "Ctrl-C test" via a
pty is therefore testing the pty, not the app.

## 5. What the 2026-07-11 run established

- Real-console UI, live keys, resume line, waveOut playback, all
  winmm MIDI failure paths, native render determinism, stdout piping:
  **all pass**; no code changes needed.
- The winmm wildcard/index/default error paths matched the
  specs/003 contract strings exactly on real Windows — the first
  in-the-wild exercise of the 059 `WAVE_MAPPER` removal.

## 6. Manual-only: Ctrl-C as keystroke

In a real Windows Terminal / conhost window:

```
.\stretto.exe
# wait for audio + portrait, then press Ctrl-C
```

PASS: clean quit, terminal restored, `resume with: --seed N` printed,
no crash dialog. The handling is `ui.c`'s `con_read_key` (0x03 →
`q`, reachable because raw mode clears `ENABLE_PROCESSED_INPUT`).
Status: **not yet human-verified** as of 2026-07-11; the code path is
present and the equivalent `q` path passes under ConPTY.

## 7. Manual-only: a paused window

In a classic console window (not Windows Terminal), while it plays,
select some text with the mouse and wait a few seconds. Then press Esc.

PASS: the display stops while the text is selected, the sound does not,
and the display carries on after Esc.
