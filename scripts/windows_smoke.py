#!/usr/bin/env python3
"""Automated half of scripts/windows-smoke.md: native Windows live-path
validation for stretto.exe. Runs on the maintainer's desk (any shell;
paths resolve relative to this file) and in CI via
.github/workflows/windows-smoke.yml, which builds stretto.exe on the
golden ubuntu image and drops scripts/reference.sha256 so section 2's
cross-platform hash check goes live:

    python scripts/windows_smoke.py

Spawn rule (see the runbook, learned twice): EVERY synth spawn here has
a hard deadline, and is stopped through its own handle or process id, so
that a stretto.exe the operator is playing is left alone. The script also
runs inside a job object that ends with it (tie_to_this_script), so no
stretto.exe it started survives it, killed or interrupted included - a
leaked process is audible sound in the operator's room, not silent debris.

pywinpty (pip install pywinpty) enables the real-console checks (6, 7);
without it they SKIP.
"""
import ctypes
import ctypes.wintypes as wt
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import time

EXE = os.path.join(os.path.dirname(__file__), "..", "stretto.exe")
EXE = os.path.abspath(EXE)
FAIL = 0


def report(name, ok, detail=""):
    global FAIL
    tag = "ok" if ok else "FAIL"
    print(f"  {name}: {tag}" + (f" - {detail}" if detail and not ok else ""))
    if not ok:
        FAIL = 1


def run(args, timeout=30, **kw):
    return subprocess.run([EXE] + args, capture_output=True, timeout=timeout, **kw)


def refused(name, args, message):
    """These arguments must end the exe at once, with this message."""
    try:
        r = run(args + ["--no-ui"], timeout=10)
    except subprocess.TimeoutExpired:       # run() has ended it
        report(name, False, "it played instead")
        return
    report(name, r.returncode == 1 and message in r.stderr,
           r.stderr.decode(errors="replace").strip())


def audio_service_stops():
    """waveOutWrite then fails for real. Only for a machine that nobody
    is listening to."""
    def service(verb):
        r = subprocess.run(["powershell", "-NoProfile", "-Command",
                            f"{verb}-Service audiosrv -ErrorAction Stop"
                            + (" -Force" if verb == "Stop" else "")],
                           capture_output=True, timeout=60)
        report(f"{verb.lower()} the audio service", r.returncode == 0,
               repr(r.stderr))
    p = subprocess.Popen([EXE, "--no-ui", "--seed", "7"],
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                         stderr=subprocess.PIPE)
    try:
        time.sleep(3)
        report("plays before that", p.poll() is None)
        service("Stop")
        _, err = p.communicate(timeout=10)
        report("ends with an error", p.returncode == 1, f"rc={p.returncode}")
        report("says why", b"the sound device is gone" in err, repr(err))
        report("prints the resume line",
               b"resume with: --seed 7" in err, repr(err))
    except subprocess.TimeoutExpired:
        report("ends with an error", False, "still running after 10 s")
    finally:
        p.kill()
        p.wait(10)
        service("Start")


def sha256(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


# --- overlapping restores (sections 8 to 10) ------------------------
# q and Ctrl+Break restore the console from two threads. The overlap is
# forced from outside: the exe's main thread is held while q is read,
# and its console thread is held while the first restore waits for it,
# so the second caller always arrives in the middle of the first.

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
NO_WINDOW = 0x08000000
NEW_GROUP = 0x00000200


class JOBLIMITS(ctypes.Structure):      # JOBOBJECT_EXTENDED_LIMIT_INFORMATION
    _fields_ = [("times", ctypes.c_int64 * 2), ("flags", wt.DWORD),
                ("workset", ctypes.c_size_t * 2), ("active", wt.DWORD),
                ("affinity", ctypes.c_size_t), ("classes", wt.DWORD * 2),
                ("io", ctypes.c_uint64 * 6), ("memory", ctypes.c_size_t * 4)]


def tie_to_this_script():
    """Put this process into a job that kills its members when the last
    handle to it closes. Everything started from here on belongs to the
    job, helpers and their children included, and only this process
    holds a handle. Windows closes that when the process ends, whatever
    ended it."""
    k32.CreateJobObjectW.restype = wt.HANDLE
    k32.GetCurrentProcess.restype = wt.HANDLE
    job = wt.HANDLE(k32.CreateJobObjectW(None, None))
    limits = JOBLIMITS(flags=0x2000)            # KILL_ON_JOB_CLOSE
    if not (job and k32.SetInformationJobObject(
                job, 9, ctypes.byref(limits), ctypes.sizeof(limits))
            and k32.AssignProcessToJobObject(
                job, wt.HANDLE(k32.GetCurrentProcess()))):
        raise ctypes.WinError(ctypes.get_last_error())


def declare():
    psapi = ctypes.WinDLL("psapi")
    ntdll = ctypes.WinDLL("ntdll")
    k32.OpenThread.restype = k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
    k32.CreateFileW.restype = wt.HANDLE
    k32.CreateFileW.argtypes = [wt.LPCWSTR, wt.DWORD, wt.DWORD,
                                ctypes.c_void_p, wt.DWORD, wt.DWORD, wt.HANDLE]
    for f in (k32.SuspendThread, k32.ResumeThread, k32.CloseHandle):
        f.argtypes = [wt.HANDLE]
    return psapi, ntdll


class THREADENTRY(ctypes.Structure):
    _fields_ = [("size", wt.DWORD), ("usage", wt.DWORD), ("tid", wt.DWORD),
                ("pid", wt.DWORD), ("pri", wt.LONG), ("delta", wt.LONG),
                ("flags", wt.DWORD)]


def exe_threads(pid, proc):
    """Handles of the threads that started inside the exe itself, oldest
    first: the main thread, then the console thread. (winmm and other
    system threads start inside DLLs.)"""
    psapi, ntdll = declare()
    mod, need = ctypes.c_void_p(), wt.DWORD()
    info = (ctypes.c_void_p * 3)()
    if not psapi.EnumProcessModules(wt.HANDLE(proc), ctypes.byref(mod),
                                    ctypes.sizeof(mod), ctypes.byref(need)) \
            or not mod.value:
        return []                   # not loaded yet, or gone
    psapi.GetModuleInformation(wt.HANDLE(proc), mod, ctypes.byref(info),
                               ctypes.sizeof(info))
    base, size = mod.value, (info[1] or 0) & 0xFFFFFFFF
    found = []
    snap = k32.CreateToolhelp32Snapshot(4, 0)
    e = THREADENTRY(size=ctypes.sizeof(THREADENTRY))
    more = k32.Thread32First(wt.HANDLE(snap), ctypes.byref(e))
    while more:
        if e.pid == pid:
            h = k32.OpenThread(0x0042, False, e.tid)   # suspend, query
            start = ctypes.c_void_p()
            ntdll.NtQueryInformationThread(wt.HANDLE(h), 9,
                                           ctypes.byref(start), 8, None)
            t = [ctypes.c_ulonglong() for _ in range(4)]
            k32.GetThreadTimes(wt.HANDLE(h), *map(ctypes.byref, t))
            if base <= (start.value or 0) < base + size:
                found.append((t[0].value, h))
            else:
                k32.CloseHandle(h)
        more = k32.Thread32Next(wt.HANDLE(snap), ctypes.byref(e))
    k32.CloseHandle(snap)
    return [h for _, h in sorted(found)]


def wait_for(what, seconds):
    end = time.time() + seconds
    while time.time() < end:
        got = what()
        if got:
            return got
        time.sleep(0.02)
    return None


def two_threads(pid, proc):
    both = wait_for(lambda: (lambda t: t if len(t) == 2 else None)(
        exe_threads(pid, proc)), 5)
    time.sleep(1.0)                 # let it play and register its handler
    return both


class KEYREC(ctypes.Structure):
    _fields_ = [("type", wt.WORD), ("pad", wt.WORD), ("down", wt.BOOL),
                ("repeat", wt.WORD), ("vk", wt.WORD), ("scan", wt.WORD),
                ("char", wt.WCHAR), ("state", wt.DWORD)]


def overlap_child(order):
    """Runs in its own console, which has no window. Starts the exe
    there, overlaps q with a break sent to that process alone, and
    prints what the console looks like afterwards."""
    declare()
    con = lambda n: wt.HANDLE(k32.CreateFileW(n, 0xC0000000, 3, None, 3, 0, None))

    def console():
        out = []
        for n in ("CONIN$", "CONOUT$"):
            h, m = con(n), wt.DWORD()
            k32.GetConsoleMode(h, ctypes.byref(m))
            k32.CloseHandle(h)
            out.append(m.value)
        return out + [k32.GetConsoleOutputCP()]

    k32.SetConsoleOutputCP(437)     # anything but the exe's own 65001
    before = console()
    p = subprocess.Popen([EXE, "--seed", "7"],
                         stdin=os.open("CONIN$", os.O_RDWR | os.O_BINARY),
                         stdout=os.open("CONOUT$", os.O_RDWR | os.O_BINARY),
                         stderr=subprocess.DEVNULL, creationflags=NEW_GROUP)
    guard = threading.Timer(25, p.kill)
    guard.start()
    try:
        both = two_threads(p.pid, int(p._handle))
        if not both:
            print(json.dumps({"error": "threads not found"}))
            return
        audio, screen = both
        during = console()
        k32.SuspendThread(audio)
        h, n = con("CONIN$"), wt.DWORD()
        for down in (1, 0):
            rec = KEYREC(1, 0, down, 1, 0x51, 0, "q", 0)
            k32.WriteConsoleInputW(h, ctypes.byref(rec), 1, ctypes.byref(n))
        wait_for(lambda: k32.GetNumberOfConsoleInputEvents(
            h, ctypes.byref(n)) and n.value == 0, 3)
        time.sleep(0.2)             # q is read; the main thread has yet to see it
        k32.SuspendThread(screen)
        steps = [lambda: k32.ResumeThread(audio),
                 lambda: k32.GenerateConsoleCtrlEvent(1, p.pid)]
        if order == "break-first":
            steps.reverse()
        steps[0]()
        time.sleep(1.0)
        steps[1]()
        time.sleep(1.0)
        early = p.poll() is not None    # ended with the restore unfinished
        k32.ResumeThread(screen)
        t0 = time.time()
        try:
            p.wait(timeout=8)
            ended = True
        except subprocess.TimeoutExpired:
            ended = False
        print(json.dumps({"before": before, "during": during, "early": early,
                          "ended": ended, "after": console(),
                          "secs": round(time.time() - t0, 1)}))
    finally:
        guard.cancel()
        if p.poll() is None:
            p.kill()


def overlap(order):
    r = subprocess.run([sys.executable, os.path.abspath(__file__),
                        "--overlap-child", order],
                       capture_output=True, text=True, timeout=45,
                       creationflags=NO_WINDOW)
    try:
        return json.loads(r.stdout.strip().splitlines()[-1])
    except (IndexError, ValueError):
        return {"error": (r.stderr or "no output").strip()[-300:]}


def close_console(quit_at=None):
    """Run the exe in a pseudo-console and close that, which sends what
    closing a window sends. quit_at overlaps it with q: "first" or
    "second". Windows kills a process that has not ended
    after 5 s, so ending sooner means it did not get stuck. Returns
    (seconds or None, detail)."""
    declare()

    class COORD(ctypes.Structure):
        _fields_ = [("x", ctypes.c_short), ("y", ctypes.c_short)]

    class STARTUPINFOEX(ctypes.Structure):
        _fields_ = [("cb", wt.DWORD), ("names", ctypes.c_void_p * 3),
                    ("nums", wt.DWORD * 8), ("show", wt.WORD * 2),
                    ("res2", ctypes.c_void_p), ("std", wt.HANDLE * 3),
                    ("attrs", ctypes.c_void_p)]

    class PROCESS_INFORMATION(ctypes.Structure):
        _fields_ = [("process", wt.HANDLE), ("thread", wt.HANDLE),
                    ("pid", wt.DWORD), ("tid", wt.DWORD)]

    in_r, in_w, out_r, out_w = (wt.HANDLE() for _ in range(4))
    k32.CreatePipe(ctypes.byref(in_r), ctypes.byref(in_w), None, 0)
    k32.CreatePipe(ctypes.byref(out_r), ctypes.byref(out_w), None, 0)
    k32.CreatePseudoConsole.argtypes = [COORD, wt.HANDLE, wt.HANDLE, wt.DWORD,
                                        ctypes.POINTER(ctypes.c_void_p)]
    pc = ctypes.c_void_p()
    if k32.CreatePseudoConsole(COORD(100, 30), in_r, out_w, 0,
                               ctypes.byref(pc)) != 0:
        return None, "CreatePseudoConsole failed"
    size = ctypes.c_size_t()
    k32.InitializeProcThreadAttributeList(None, 1, 0, ctypes.byref(size))
    attrs = ctypes.create_string_buffer(size.value)
    k32.InitializeProcThreadAttributeList(attrs, 1, 0, ctypes.byref(size))
    k32.UpdateProcThreadAttribute(attrs, 0, ctypes.c_size_t(0x20016), pc,
                                  ctypes.c_size_t(8), None, None)
    si = STARTUPINFOEX(cb=ctypes.sizeof(STARTUPINFOEX),
                       attrs=ctypes.cast(attrs, ctypes.c_void_p).value)
    si.nums[7] = 0x100              # use the (empty) handles given here
    pi = PROCESS_INFORMATION()
    if not k32.CreateProcessW(None, ctypes.create_unicode_buffer(
            f'"{EXE}" --seed 7'), None, None, False, 0x00080000, None, None,
            ctypes.byref(si), ctypes.byref(pi)):
        return None, f"CreateProcess failed ({ctypes.get_last_error()})"

    def drain():
        buf, n = ctypes.create_string_buffer(65536), wt.DWORD()
        while k32.ReadFile(out_r, buf, 65536, ctypes.byref(n), None) and n.value:
            pass

    def close():
        k32.ClosePseudoConsole(pc)

    threading.Thread(target=drain, daemon=True).start()
    try:
        both = two_threads(pi.pid, pi.process)
        if not both:
            return None, "threads not found"
        if quit_at:
            n = wt.DWORD()
            k32.SuspendThread(both[0])
            k32.WriteFile(in_w, b"q", 1, ctypes.byref(n), None)
            time.sleep(0.5)
            k32.SuspendThread(both[1])
        if quit_at == "first":
            k32.ResumeThread(both[0])
            time.sleep(0.5)         # the quit waits for the screen
        if k32.WaitForSingleObject(wt.HANDLE(pi.process), 0) == 0:
            return None, "ended before the console was closed"
        t0 = time.time()
        threading.Thread(target=close, daemon=True).start()
        if quit_at == "second":
            time.sleep(0.5)         # the close handler waits for the screen
            k32.ResumeThread(both[0])
        if quit_at:
            time.sleep(0.5)         # and the other one for the first
            k32.ResumeThread(both[1])
        done = k32.WaitForSingleObject(wt.HANDLE(pi.process), 10000) == 0
        return (time.time() - t0 if done else None), "" if done else "still running after 10 s"
    finally:
        k32.TerminateProcess(wt.HANDLE(pi.process), 1)      # no-op if ended


def main():
    if not os.path.isfile(EXE):
        print(f"FAIL: {EXE} not found - run 'make win' in WSL first")
        return 1

    print("=== 1. version / help ===")
    r = run(["--version"])
    report("--version", r.returncode == 0 and r.stdout.startswith(b"stretto "))
    r = run(["--help"])
    report("--help", r.returncode == 0 and r.stdout.startswith(b"usage:"))

    print("=== 2. native-FS render determinism ===")
    with tempfile.TemporaryDirectory() as td:
        a, b = os.path.join(td, "a.wav"), os.path.join(td, "b.wav")
        ra = run(["--render", "4", a, "--seed", "42"], timeout=120)
        rb = run(["--render", "4", b, "--seed", "42"], timeout=120)
        ok = ra.returncode == 0 and rb.returncode == 0 and sha256(a) == sha256(b)
        report("two seed-42 renders byte-identical", ok)
        # Cross-platform re-check when a WSL-built synth render exists:
        # the caller may drop reference.sha256 next to this script.
        ref = os.path.join(os.path.dirname(__file__), "reference.sha256")
        if os.path.isfile(ref):
            want = open(ref).read().split()[0]
            report("matches Linux reference hash", sha256(a) == want)
        else:
            print("  (no scripts/reference.sha256 - cross-platform hash check skipped;"
                  " tests/test_crossplatform.sh covers it)")

        print("=== 3. stdout-dash piping ===")
        r = run(["--render", "2", "-", "--seed", "42"], timeout=120)
        c = os.path.join(td, "c.wav")
        rc = run(["--render", "2", c, "--seed", "42"], timeout=120)
        ok = (r.returncode == 0 and rc.returncode == 0
              and hashlib.sha256(r.stdout).hexdigest() == sha256(c))
        report("stdout render == file render", ok)

    print("=== 4. winmm MIDI paths (host input-device count applies) ===")
    r = run(["--midi-list-devices"])
    devices = [ln for ln in r.stdout.decode(errors="replace").splitlines() if ln.strip()]
    report("--midi-list-devices exit 0", r.returncode == 0)
    if devices:
        # contracts/cli.md: "<index> <name>"; the index is what --midi takes
        report("every line is '<index> <name>'",
               all(re.fullmatch(r"\d+ \S.*", ln) for ln in devices),
               f"{len(devices)} device(s)")
        refused("--midi 999 fails loud", ["--midi", "999"],
                b"index 999 unavailable")
    else:
        report("zero-device notice",
               b"no MIDI input devices found" in r.stderr)
        refused("wildcard fails loud", ["--midi"], b"no MIDI input devices found")
        refused("--midi 5 fails loud", ["--midi", "5"], b"index 5 unavailable")
        refused("--midi-default fails loud", ["--midi-default"],
                b"index 0 unavailable")

    print("=== 5. waveOut live smoke (6 s, harness-terminated) ===")
    # stderr is CAPTURED (not DEVNULL) so a remote/CI failure shows
    # the actual error line (e.g. "waveOutOpen failed (code N)") -
    # exit(1) is a normal exit, so the CRT flushes it (the runbook's
    # killed-process stderr caveat does not apply here).
    p = subprocess.Popen([EXE, "--no-ui"],
                         stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        time.sleep(6)
        alive = p.poll() is None
        detail = ""
        if not alive:
            err = p.stderr.read().decode(errors="replace").strip()
            first = err.splitlines()[0] if err else "(no stderr)"
            detail = f"exited early rc={p.returncode}: {first}"
        report("alive after 6 s (waveOut playing)", alive, detail)
    finally:
        p.kill()
        try:
            p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            pass
        if p.stderr:
            p.stderr.close()

    for n, order in ((8, "quit-first"), (9, "break-first")):
        print(f"=== {n}. q and Ctrl+Break overlap, {order} (no window) ===")
        res = overlap(order)
        report("the exe had changed the console",
               res.get("before") != res.get("during"), str(res))
        report("process waits for the restore", res.get("early") is False, str(res))
        report("process ends", res.get("ended") is True, str(res))
        report("console modes and code page are back",
               "after" in res and res["after"] == res["before"], str(res))

    print("=== 10. console closed while playing (pseudo-console) ===")
    for quit_at, label in ((None, "ends by itself"),
                           ("first", "ends by itself, closed during a quit"),
                           ("second", "ends by itself, quit during the close")):
        secs, detail = close_console(quit_at)
        report(label,
               secs is not None and secs < 4.5,
               detail if secs is None else f"{secs:.1f} s")

    try:
        import winpty  # type: ignore
    except ImportError:
        print("=== 6/7. SKIP: pywinpty not installed (pip install pywinpty) ===")
        return FAIL

    def pty_session(env=None, keys=("?", "?", "s", "q"), settle=3.0, deadline=25.0):
        """Run the exe in a real ConPTY; return (pre-key output, tail,
        exitstatus). HARD deadline: kills the pty process regardless."""
        proc = winpty.PtyProcess.spawn([EXE], dimensions=(30, 100), env=env)
        t0 = time.time()
        buf, tail = "", ""
        try:
            # Accumulate across the settle window: a single read can
            # return a partial early chunk without a full status-row
            # frame (ConPTY delivers in bursts).
            while time.time() - t0 < settle:
                try:
                    c = proc.read(4096)
                    buf += c if c else ""
                except Exception:
                    break
                if not c:
                    time.sleep(0.05)
            for k in keys:
                proc.write(k)
                time.sleep(0.8)
            # Drain until EOF (read raises) or the hard deadline -
            # NOT a fixed iteration count: empty reads are common in
            # the window between the quit key and process exit, and
            # the resume line lands at the very end of the stream.
            while time.time() - t0 < deadline:
                try:
                    c = proc.read(4096)
                except Exception:
                    break              # EOF: stream complete
                if c:
                    tail += c
                else:
                    time.sleep(0.05)
        finally:
            if proc.isalive():
                proc.terminate(force=True)
        return buf, tail, proc.exitstatus

    print("=== 6. real-console UI (ConPTY) ===")
    buf, tail, code = pty_session()
    report("ANSI UI drawn", "\x1b[" in buf)
    # ConPTY dims are (30, 100) -> the 074 rich panel path. "stretto"
    # sits in panel L1, "scale" in L2 (each contiguous inside one
    # literal, so SGR runs can never split the word).
    report("status panel rendered", "stretto" in buf and "scale" in buf)
    report("help overlay shown", "stretto keys" in tail)
    report("q quits clean (exit 0)", code == 0, f"exitstatus={code}")
    report("resume line with touched scale",
           "resume with: --seed" in tail and "--scale lydian" in tail)

    print("=== 7. NO_COLOR (ConPTY) ===")
    env = dict(os.environ)
    env["NO_COLOR"] = "1"
    buf, tail, code = pty_session(env=env, keys=("q",))
    import re
    sgr = re.findall(r"\x1b\[[0-9;]*m", buf)
    report("status panel without SGR", ("scale" in buf) and len(sgr) == 0,
           f"sgr={len(sgr)}")
    report("q quits clean (exit 0)", code == 0, f"exitstatus={code}")

    print("=== 11. the sound goes away while playing (CI only) ===")
    if os.environ.get("GITHUB_ACTIONS") != "true":
        print("  SKIP: stops the Windows audio service, for all programs")
    else:
        audio_service_stops()

    return FAIL


if __name__ == "__main__":
    if sys.argv[1:2] == ["--overlap-child"]:
        overlap_child(sys.argv[2])
        sys.exit(0)
    tie_to_this_script()
    rc = main()
    print("PASS" if rc == 0 else "FAIL")
    sys.exit(rc)
