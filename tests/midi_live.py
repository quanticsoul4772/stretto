#!/usr/bin/env python3
"""Live sound and MIDI checks for tests/test_smoke_live.sh.

    midi_live.py sound    how soon the first sound comes, how the queue
                          grows, and how soon a key is heard (specs/001
                          SC-001, SC-007)
    midi_live.py midi     a Note On is heard, and how soon; unplugging
                          (specs/003 FR-052, FR-034, SC-001)

Needs a PulseAudio null sink at 48 kHz s16 stereo, named in PULSE_SINK;
nothing is audible. "midi" also needs the ALSA sequencer (/dev/snd/seq)
with the "Midi Through" port of snd-seq-dummy.

How a note is told from the music: with a fixed --seed the music is the
same sample for sample as a render of that seed (without a silent start,
which live playback leaves out). So the recording must
equal the render until the note, and differ from it afterwards. The same
check is then repeated without sending the note, and has to fail: a test
that finds a note in anything cannot pass.
"""
import ctypes
import fcntl
import os
import pty
import re
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

import numpy as np

RATE = 48000
SEED = "7"
NOTE_LIMIT = 0.15               # s from sending a note to hearing it
START_LIMIT = 1.0               # s from starting ./synth to the first sound
SINK = os.environ["PULSE_SINK"]
THROUGH = (14, 0)               # snd-seq-dummy, fixed by the kernel

seqlib = ctypes.CDLL("libasound.so.2")
CAP_READ, CAP_WRITE, CAP_SUBS_READ = 1, 2, 32
MIDI_GENERIC, APPLICATION = 2, 1 << 20


class Event(ctypes.Structure):      # snd_seq_event_t with a note
    _fields_ = [("type", ctypes.c_uint8), ("flags", ctypes.c_uint8),
                ("tag", ctypes.c_uint8), ("queue", ctypes.c_uint8),
                ("time", ctypes.c_uint32 * 2),
                ("src", ctypes.c_uint8 * 2), ("dst", ctypes.c_uint8 * 2),
                ("channel", ctypes.c_uint8), ("note", ctypes.c_uint8),
                ("velocity", ctypes.c_uint8), ("off", ctypes.c_uint8),
                ("pad", ctypes.c_uint32 * 2)]


class Keys:
    """A virtual keyboard: a sequencer client with one port. Listed by
    --midi-list-devices only if it can be read."""

    def __init__(self, name, caps=CAP_READ | CAP_SUBS_READ):
        self.h = ctypes.c_void_p()
        if seqlib.snd_seq_open(ctypes.byref(self.h), b"default", 1, 0) < 0:
            raise SystemExit("FAIL: cannot open the ALSA sequencer")
        seqlib.snd_seq_set_client_name(self.h, name.encode())
        self.client = seqlib.snd_seq_client_id(self.h)
        self.port = seqlib.snd_seq_create_simple_port(
            self.h, b"out", caps, MIDI_GENERIC | APPLICATION)
        self.index = self.client << 8 | self.port

    def note(self, on, to=(254, 253)):          # 254: every subscriber
        ev = Event(type=6 if on else 7, queue=253, note=60,
                   velocity=127 if on else 0)
        ev.src[1] = self.port
        ev.dst[0], ev.dst[1] = to
        if seqlib.snd_seq_event_output_direct(self.h, ctypes.byref(ev)) < 0:
            raise SystemExit("FAIL: cannot send a note")

    def unplug(self):
        seqlib.snd_seq_close(self.h)


def wav(seconds):
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "ref.wav")
        subprocess.run(["./synth", "--render", str(seconds), path,
                        "--seed", SEED], check=True, timeout=60,
                       stderr=subprocess.DEVNULL)
        return np.fromfile(path, dtype="<i2", offset=44).reshape(-1, 2)


class Session:
    """The synth playing into the null sink, and a recording of it. Both
    are stopped on every path, and die on their own at the deadline."""

    def __init__(self, args, deadline=40, ui=False, seed=SEED, settle=1):
        self.data = bytearray()
        self.heard_at = None        # when the first sound arrived
        self.rec = subprocess.Popen(
            ["timeout", "-k", "2", str(deadline), "parec", "--raw",
             "--format=s16le", f"--rate={RATE}", "--channels=2",
             "--latency-msec=20", f"--device={SINK}.monitor"],
            stdout=subprocess.PIPE)
        threading.Thread(target=self._read, daemon=True).start()
        time.sleep(settle)
        self.started_at = time.monotonic()
        cmd = ["timeout", "--foreground", "-k", "2", str(deadline),
               "./synth", "--seed", seed] + args
        self.term = None
        if ui:                      # on a terminal, with the display
            self.term, slave = pty.openpty()
            fcntl.ioctl(slave, termios.TIOCSWINSZ,
                        struct.pack("HHHH", 60, 240, 0, 0))
            self.synth = subprocess.Popen(
                cmd, stdin=slave, stdout=slave, stderr=subprocess.PIPE,
                start_new_session=True, env=dict(os.environ, LC_ALL="C.UTF-8"))
            os.close(slave)
            threading.Thread(target=self._drain, daemon=True).start()
        else:
            self.synth = subprocess.Popen(
                cmd + ["--no-ui"], stdin=subprocess.DEVNULL,
                stderr=subprocess.PIPE)

    def _drain(self):
        try:
            while os.read(self.term, 65536):
                pass
        except OSError:             # the synth is gone
            pass

    def _read(self):
        while True:
            b = os.read(self.rec.stdout.fileno(), 65536)
            if not b:
                return
            if self.heard_at is None and b.strip(b"\0"):
                self.heard_at = time.monotonic()
            self.data += b

    def now(self):
        return len(self.data) // 4

    def pid(self):
        out = subprocess.run(["pgrep", "-P", str(self.synth.pid), "-x", "synth"],
                             capture_output=True, text=True).stdout.split()
        return int(out[0]) if out else None

    def threads(self):
        pid = self.pid()
        return len(os.listdir(f"/proc/{pid}/task")) if pid else 0

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        for p in (self.synth, self.rec):
            p.terminate()           # timeout passes it on
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()

    def audio(self):
        b = bytes(self.data)
        return np.frombuffer(b[:len(b) // 4 * 4], dtype="<i2").reshape(-1, 2)


def difference(live, ref):
    """(index in live where it leaves the render, index in live where the
    render starts, the difference signal from there), index None if it
    never leaves it. The recorder may join a little late, so where the
    render starts is found by correlating a second of music."""
    at = RATE + RATE // 2
    piece = live[at:at + RATE, 0].astype(float)
    if len(piece) < RATE or not piece.any():
        raise SystemExit("FAIL: the recording is too short or silent")
    size = 1 << 21
    c = np.fft.irfft(np.fft.rfft(ref[:, 0].astype(float), size)
                     * np.conj(np.fft.rfft(piece, size)), size)
    k = int(np.argmax(c[:len(ref)]))
    start = at - k                      # negative: the recorder was late
    a, b = max(start, 0), max(-start, 0)
    n = min(len(live) - a, len(ref) - b)
    d = live[a:a + n].astype(np.int32) - ref[b:b + n]
    off = np.flatnonzero(np.abs(d).max(axis=1) > 2)
    return (a + int(off[0]) if len(off) else None), a, d


def key_is_heard(ref):
    """specs/001 SC-007, with the display on a 240x60 terminal: r turns
    the reverb down, so the sound leaves the render with it."""
    def run(left):
        with Session([], ui=True) as s:
            time.sleep(4)
            at = s.now()
            os.write(s.term, b"rrr")
            time.sleep(1)
            where, _, _ = difference(s.audio(), ref)
        if where is not None and where >= at:
            late = (where - at) / RATE
            if late <= NOTE_LIMIT:
                print(f"PASS: a key is heard after {late * 1000:.0f} ms")
                return True
            raise SystemExit(f"FAIL: the key was heard after "
                             f"{late * 1000:.0f} ms, limit {NOTE_LIMIT * 1000:.0f}")
        if not left:
            raise SystemExit("FAIL: the key was not heard" if where is None else
                             "FAIL: the recording left the render before the key")
        return False
    with_retries(run)


class NoNote(SystemExit):
    pass


def expect_note(s, ref, send, stop, what, tries_left):
    """Send a note now; it must appear in the recording in time. What is
    measured includes the recorder, which is up to about 20 ms behind."""
    time.sleep(0.2)
    at = s.now()
    send()
    time.sleep(0.6)
    stop()
    time.sleep(1.4)
    where, start, d = difference(s.audio(), ref)
    if where is not None and where < at:
        if tries_left:
            return False            # audio was dropped; start over
        raise SystemExit(f"FAIL: {what}: the recording left the render "
                         f"{(at - where) / RATE:.2f} s before the note")
    if where is None:
        raise NoNote(f"FAIL: {what}: no note in the audio")
    # What was added must be that note: key 60 plays A7 (FR-010),
    # in five of the six scales; seed 7 starts in Dorian.
    seg = d[where - start + 2400:where - start + 2400 + 16384, 0].astype(float)
    spec = np.abs(np.fft.rfft(seg * np.hanning(len(seg))))
    f = np.fft.rfftfreq(len(seg), 1 / RATE)
    note = spec[(f > NOTE_HZ * 0.98) & (f < NOTE_HZ * 1.02)].max()
    if note < 20 * np.median(spec[(f > 100) & (f < 8000)]):
        if tries_left:
            return False            # dropped audio again
        raise SystemExit(f"FAIL: {what}: what changed is not the note")
    late = (where - at) / RATE
    if late > NOTE_LIMIT:
        raise SystemExit(f"FAIL: {what}: the note came after {late * 1000:.0f} "
                         f"ms, limit {NOTE_LIMIT * 1000:.0f}")
    print(f"PASS: {what}: heard after {late * 1000:.0f} ms")
    return True


NOTE_HZ = 440 * 2 ** ((105 - 69) / 12)


def with_retries(run):
    for left in (2, 1, 0):
        if run(left):
            return


def first_sound(_ref):
    """specs/001 SC-001. No retry: a slow start is what this looks for.
    Seed 293 begins with four seconds of silence, which live playback
    leaves out. A null sink that was idle can sleep for up to 2 s before
    it plays anything; the recorder wakes it in that time."""
    with Session([], seed="293", settle=2.5) as s:
        time.sleep(3)
        if s.heard_at is None:
            raise SystemExit("FAIL: no sound within 3 s of the start")
        took = s.heard_at - s.started_at
        if took > START_LIMIT:
            raise SystemExit(f"FAIL: first sound after {took:.2f} s")
        print(f"PASS: first sound {took * 1000:.0f} ms after the start")


def queued_ms():
    """The synth's queue as PulseAudio reports it, the largest of a few."""
    most = 0
    for _ in range(10):
        out = subprocess.run(["pactl", "list", "sink-inputs"], timeout=5,
                             capture_output=True, text=True,
                             env=dict(os.environ, LC_ALL="C")).stdout
        for one in out.split("Sink Input #")[1:]:
            if 'application.name = "stretto"' in one:
                n = re.findall(r"(?:Buffer|Sink) Latency: (\d+) usec", one)
                most = max(most, sum(map(int, n)) / 1000)
        time.sleep(0.05)
    return most


def queue_grows(_ref):
    """The queue starts short. When the synth is held up so long that it
    runs dry, it gets longer, but not without end."""
    with Session([]) as s:
        time.sleep(3)
        start = queued_ms()
        seen = []
        for _ in range(8):
            pid = s.pid()
            if pid is None:
                raise SystemExit("FAIL: the synth is gone")
            os.kill(pid, signal.SIGSTOP)
            try:
                time.sleep(0.35)        # over 512 ms would not count
            finally:                    # stopped, it could not be ended
                os.kill(pid, signal.SIGCONT)
            time.sleep(0.8)
            seen.append(queued_ms())
    what = f"{start:.0f} ms, then " + ", ".join(f"{q:.0f}" for q in seen)
    if not 20 <= start <= 130:
        raise SystemExit(f"FAIL: the queue does not start short: {what}")
    if max(seen) < 2 * start:
        raise SystemExit(f"FAIL: the queue does not grow: {what}")
    if max(seen) > 600:
        raise SystemExit(f"FAIL: the queue has no limit: {what}")
    print(f"PASS: the queue grows when it runs dry, up to a limit: {what}")


def note_through_loopback(ref):
    keys = Keys("Smoke Sender", 0)
    def run(left):
        with Session(["--midi"]) as s:
            time.sleep(4)
            return expect_note(s, ref, lambda: keys.note(True, THROUGH),
                               lambda: keys.note(False, THROUGH),
                               "Note On through the loopback", left)
    with_retries(run)
    keys.unplug()


def fails_without_the_note(ref):
    def run(left):
        with Session(["--midi"]) as s:
            time.sleep(4)
            try:
                if not expect_note(s, ref, lambda: None, lambda: None,
                                   "no note sent", left):
                    return False
            except NoNote:
                print("PASS: the same check fails when no note is sent")
                return True
            raise SystemExit("FAIL: heard a note that was never sent")
    with_retries(run)


def losing_one_keyboard(ref):
    def run(left):
        a, b = Keys("Keys A"), Keys("Keys B")
        with Session(["--midi"]) as s:
            time.sleep(3)
            a.unplug()
            time.sleep(0.5)
            ok = expect_note(s, ref, lambda: b.note(True), lambda: b.note(False),
                             "the other keyboard after unplugging one", left)
            b.unplug()
            return ok
    with_retries(run)


def losing_the_last_keyboard(ref):
    def run(left):
        k = Keys("Keys C")
        with Session(["--midi", str(k.index)]) as s:
            time.sleep(3)
            before = s.threads()
            k.unplug()
            after = before
            for _ in range(30):
                time.sleep(0.1)
                after = s.threads() or after        # 0: not found just now
                if after == before - 1:
                    break
            at = s.now()
            time.sleep(2)
            where, _, _ = difference(s.audio(), ref)
            if where is not None and left:
                return False
            if s.synth.poll() is not None or s.now() - at < RATE:
                raise SystemExit("FAIL: the synth stopped with its last keyboard")
            if where is not None:
                raise SystemExit("FAIL: unplugging changed the music")
            if after != before - 1:
                raise SystemExit("FAIL: the MIDI thread did not end "
                                 f"({before} threads, then {after})")
            print("PASS: the last keyboard gone: MIDI thread ended, music goes on")
            return True
    with_retries(run)


def unconnectable_keyboard(_ref):
    k = Keys("No Subscribers", CAP_READ)
    lst = subprocess.run(["./synth", "--midi-list-devices"], timeout=10,
                         capture_output=True, text=True).stdout
    if f"{k.index} No Subscribers out\n" not in lst:
        raise SystemExit(f"FAIL: the port is not listed:\n{lst}")
    r = subprocess.run(["timeout", "-k", "2", "5", "./synth", "--no-ui",
                        "--midi", str(k.index)], stdin=subprocess.DEVNULL,
                       capture_output=True, text=True)
    k.unplug()
    if r.returncode != 1 or f"device index {k.index} unavailable" not in r.stderr:
        raise SystemExit(f"FAIL: exit {r.returncode}: {r.stderr}")
    print("PASS: a port that cannot be connected is an error")


if __name__ == "__main__" and sys.argv[1:] == ["sound"]:
    first_sound(None)
    queue_grows(None)
    key_is_heard(wav(30))
elif __name__ == "__main__":
    reference = wav(30)
    note_through_loopback(reference)
    fails_without_the_note(reference)
    losing_one_keyboard(reference)
    losing_the_last_keyboard(reference)
    unconnectable_keyboard(reference)
