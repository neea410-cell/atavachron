"""Regression tests for the preset bank in an isolated directory."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(binary, *args, expected=0, report=None):
    command = [str(binary), *(str(arg) for arg in args)]
    result = subprocess.run(command, timeout=60, check=False, stdout=report, stderr=subprocess.STDOUT)
    require(result.returncode == expected, f"{args[0]}: exit {result.returncode}, expected {expected}")


def wait_markers(markers, jobs):
    deadline = time.monotonic() + 8
    while not all(marker.is_file() for marker in markers):
        require(all(job.poll() is None for job in jobs), "writer exited before reaching the barrier")
        require(time.monotonic() < deadline, "writer did not reach the barrier")
        time.sleep(0.005)


def clean_up(jobs):
    for job in jobs:
        if job.poll() is None:
            job.kill()
            job.wait()


def concurrent(binary, bank, gate, report):
    jobs = []
    try:
        for slot in ("0", "6"):
            jobs.append(subprocess.Popen([str(binary), "--writer", str(bank), str(gate), slot], stdout=report))
        wait_markers([Path(f"{gate}.0"), Path(f"{gate}.6")], jobs)
        gate.touch()
        for job in jobs:
            require(job.wait(timeout=20) == 0, f"writer exited with {job.returncode}")
    finally:
        clean_up(jobs)
    run(binary, "--verify-writers", bank, report=report)


def emit(message, report):
    if report is None:
        print(message, flush=True)
    else:
        report.write(message + "\n")
        report.flush()


def suite(binary, scratch, report=None):
    with tempfile.TemporaryDirectory(dir=scratch, prefix="bank-process-") as folder:
        root = Path(folder)
        run(binary, root / "suite", report=report)
        fixture = root / "suite" / "Config"
        migrated = next(fixture.rglob("Arcane Harmonics/Atavachron/user.bank"))
        previous = migrated.read_bytes()
        size = int.from_bytes(previous[12:16], "little")
        require(size == 500, "test fixture is not a v2 bank")
        pristine = bytearray(previous)
        offset = 16 + 6 * size
        pristine[offset:offset + size] = bytes(size)
        bank = root / "user.bank"
        backup = root / "user.bank.bak"

        bank.write_bytes(pristine)
        run(binary, "--before-replace", bank, expected=42, report=report)
        require(bank.read_bytes() == pristine == backup.read_bytes(), "before-replace bytes changed")
        run(binary, "--verify-crash-before", bank, report=report)
        run(binary, "--after-replace", bank, expected=42, report=report)
        after_crash = bank.read_bytes()
        require(len(after_crash) == len(pristine) and backup.read_bytes() == pristine, "after-replace recovery mismatch")
        require(after_crash[:offset] == pristine[:offset] and after_crash[offset + size:] == pristine[offset + size:],
                "after-replace changed slots next to U7")
        run(binary, "--verify-crash-after", bank, report=report)
        require(backup.read_bytes() == after_crash, "the next write did not back up the recovered bank")
        emit("ok B08 old/new banks reopened; next write succeeds without replacing leftover staging files", report)

        both_empty = bytearray(pristine)
        both_empty[16:16 + size] = bytes(size)
        for cycle in range(100):
            bank.write_bytes(both_empty)
            backup.unlink(missing_ok=True)
            concurrent(binary, bank, root / f"start-{cycle}", report)
        emit("ok B09 100 child-process pairs, both clients read before barrier and both slot changes survived", report)

        bank.write_bytes(previous)
        # Start with an exactly representable time on both Windows and Linux mounts.
        # DrvFs can round a timestamp reported by stat when os.utime sets it again.
        stamp = 1_700_000_000_000_000_000
        os.utime(bank, ns=(stamp, stamp))
        require(bank.stat().st_mtime_ns == stamp, "the filesystem could not set the initial timestamp")
        gate = root / "stale-go"
        stale = subprocess.Popen([str(binary), "--stale-editor", str(bank), str(gate)], stdout=report)
        try:
            wait_markers([Path(f"{gate}.stale")], [stale])
            run(binary, "--fresh-rename", bank, report=report)
            os.utime(bank, ns=(bank.stat().st_atime_ns, stamp))
            require(bank.stat().st_mtime_ns == stamp, "the filesystem did not preserve the supplied timestamp")
            gate.touch()
            require(stale.wait(timeout=20) == 0, f"stale editor exited with {stale.returncode}")
        finally:
            clean_up([stale])
        emit("ok B10 two processes, same timestamp, Save/Rename/Empty rejected until refresh", report)


def main():
    binary = Path(sys.argv[1]).resolve(strict=True)
    scratch = Path(sys.argv[2]).resolve(strict=True) if len(sys.argv) > 2 else binary.parent
    suite(binary, scratch)


if __name__ == "__main__":
    main()
