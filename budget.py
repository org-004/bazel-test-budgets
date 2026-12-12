#!/usr/bin/python3
"""Check Bazel's native Linux sandbox limits without writing cgroup files."""

import json
import os
import signal
import subprocess
import sys
import time
from pathlib import Path

# Independent expectations for CPU seconds, memory MiB and concurrent CPUs.
LIMITS = {
    "small": (5, 256, 1),
    "medium": (60, 1024, 2),
    "large": (600, 4096, 3),
    "enormous": (3600, 16384, 4),
}


def counters(path):
    return {
        k: int(v) for k, v in (line.split() for line in path.read_text().splitlines())
    }


def verify(mib, cores):
    entry = next(
        line
        for line in Path("/proc/self/cgroup").read_text().splitlines()
        if line.startswith("0::/")
    )
    group = Path("/sys/fs/cgroup") / entry[4:]
    if not group.match("blaze_*_spawns.slice/sandbox_*.scope"):
        raise ValueError("missing Bazel sandbox cgroup (check delegation)")
    if not os.statvfs(group).f_flag & os.ST_RDONLY:
        raise ValueError("sandbox has writable cgroup access")
    for name, expected in [("memory.max", mib << 20), ("memory.swap.max", 0)]:
        actual = (group / name).read_text().strip()
        if actual != str(expected):
            raise ValueError(f"{name} expected {expected}, got {actual}")
    quota, period = (group / "cpu.max").read_text().split()
    if quota == "max" or int(quota) != cores * int(period):
        raise ValueError(f"cpu.max expected {cores} cores, got {quota} {period}")
    return group


def run():
    size = os.environ["TEST_SIZE"]
    seconds, mib, cores = LIMITS[size]
    group = verify(mib, cores)

    def usage():
        return counters(group / "cpu.stat")["usage_usec"]

    start = time.monotonic()
    # The sandbox is fresh per invocation. Count setup and observer CPU too.
    with subprocess.Popen(sys.argv[1:], start_new_session=True) as proc:
        while proc.poll() is None:
            if usage() > seconds * 1_000_000:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                break
            time.sleep(0.02)
        code = proc.wait()
    cpu = usage() / 1_000_000
    peak = int((group / "memory.peak").read_text()) / (1 << 20)
    oom = counters(group / "memory.events")["oom_kill"]
    outcome = "FAIL" if code else "PASS"
    if oom:
        outcome = "MEMORY"
    elif cpu > seconds:
        outcome = "CPU"
    report = {
        "target": os.environ["TEST_TARGET"],
        "size": size,
        "wall_s": round(time.monotonic() - start, 3),
        "cpu_s": cpu,
        "peak_mib": round(peak, 2),
        "oom_kills": oom,
        "exit": code,
        "outcome": outcome,
    }
    print("BUDGET", json.dumps(report), flush=True)
    return 1 if outcome in ("CPU", "MEMORY") else (code if code >= 0 else 128 - code)


if __name__ == "__main__":
    try:
        sys.exit(run())
    except (OSError, KeyError, ValueError, StopIteration) as error:
        sys.exit(f"BUDGET INFRASTRUCTURE ERROR: {error}")
