#!/usr/bin/python3
"""Local Bazel --run_under wrapper. The monitor stays outside the test cgroup."""

import json
import os
import subprocess
import sys
import time
import uuid
from pathlib import Path

# CPU seconds, MiB
LIMITS = {
    "small": (5, 256),
    "medium": (60, 1024),
    "large": (600, 4096),
    "enormous": (3600, 16384),
}


def read_stats(path):
    return {
        k: int(v) for k, v in (line.split() for line in path.read_text().splitlines())
    }


def run():
    size = os.environ["TEST_SIZE"]
    seconds, mib = LIMITS[size]
    current = Path(
        "/sys/fs/cgroup" + Path("/proc/self/cgroup").read_text().strip().split("::")[1]
    )
    if current.name != "runner":
        raise RuntimeError("Run in a delegated service using ./test")
    group = current.parent / ("test-" + uuid.uuid4().hex)
    group.mkdir()

    def enter():
        (group / "cgroup.procs").write_text("0")

    try:
        (group / "memory.max").write_text(str(mib << 20))
        (group / "memory.swap.max").write_text("0")
        (group / "memory.oom.group").write_text("1")
        if os.getenv("BENCH_THROTTLE") == "1":
            (group / "cpu.max").write_text("5000 100000")
        start = time.monotonic()
        with subprocess.Popen(sys.argv[1:], preexec_fn=enter) as proc:  # noqa: PLW1509 - single-threaded monitor
            while proc.poll() is None:
                if read_stats(group / "cpu.stat")["usage_usec"] > seconds * 1000000:
                    (group / "cgroup.kill").write_text("1")
                    break
                time.sleep(0.02)
            code = proc.wait()
        elapsed = time.monotonic() - start
        stats = read_stats(group / "cpu.stat")
        cpu = stats["usage_usec"] / 1000000
        peak = int((group / "memory.peak").read_text()) / (1 << 20)
        oom = read_stats(group / "memory.events")["oom_kill"]
        outcome = "FAIL" if code else "PASS"
        if oom:
            outcome = "MEMORY"
        elif cpu > seconds:
            outcome = "CPU"
        print(
            "BUDGET",
            json.dumps(
                {
                    "target": os.environ["TEST_TARGET"],
                    "size": size,
                    "wall_s": round(elapsed, 3),
                    "cpu_s": cpu,
                    "peak_mib": round(peak, 2),
                    "oom_kills": oom,
                    "exit": code,
                    "outcome": outcome,
                }
            ),
            flush=True,
        )
        return (
            1 if outcome in ("MEMORY", "CPU") else (code if code >= 0 else 128 - code)
        )
    finally:
        (group / "cgroup.kill").write_text("1")
        for _ in range(100):
            if not read_stats(group / "cgroup.events")["populated"]:
                break
            time.sleep(0.01)
        group.rmdir()


if __name__ == "__main__":
    sys.exit(run())
