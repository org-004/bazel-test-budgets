#!/usr/bin/python3
"""Measure a command inside the sandbox, excluding Bazel and harness startup."""

import os
import statistics
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parent
os.chdir(root)
subprocess.run(["bazel", "--batch", "build", "//:measure", "//:observer"], check=True)
print(
    "test observer n median_wall_ms median_cpu_ms median_maxrss_KiB inblock oublock voluntary involuntary",
    flush=True,
)
for case, n in [("near", 3), ("noop", 30), ("idle", 5)]:
    for observer in ["none", *sys.argv[1:], "bazel-bin/observer"]:
        cmd = [str(root / "bazel-bin/measure")]
        if case == "near":
            cmd.append("--near")
        if observer != "none":
            cmd.append(str(Path(observer).resolve(strict=True)))
        run = subprocess.run(
            [
                "./test",
                "--run_under=" + " ".join(cmd),
                "--jobs=1",
                f"--runs_per_test={n}",
                "//:idle" if case == "near" else "//:" + case,
            ],
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
        )
        samples = [
            list(map(float, line.split()[1:]))
            for line in run.stdout.splitlines()
            if line.startswith("SAMPLE ")
        ]
        if run.returncode or len(samples) != n:
            sys.exit(run.stdout[-1600:])
        print(
            case,
            observer,
            n,
            *(round(statistics.median(col), 3) for col in zip(*samples)),
            flush=True,
        )
