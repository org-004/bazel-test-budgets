#!/usr/bin/python3
"""Measure a command inside the sandbox, excluding Bazel and harness startup."""

import argparse
import os
import statistics
import subprocess
import sys
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument(
    "--check", action="store_true", help="fail on performance regressions"
)
parser.add_argument("comparisons", nargs="*", help="additional observer executables")
args = parser.parse_args()
failures = []
root = Path(__file__).resolve().parent
os.chdir(root)
subprocess.run(
    ["bazel", "--batch", "build", "-c", "opt", "//:measure", "//:observer"], check=True
)
print(
    "test observer n median_wall_ms median_cpu_ms median_maxrss_KiB inblock oublock voluntary involuntary",
    flush=True,
)
cases = [("noop", 30), ("near", 3)]
if not args.check:
    cases.append(("idle", 5))
for case, n in cases:
    for observer in ["none", *args.comparisons, "bazel-bin/observer"]:
        cmd = [str(root / "bazel-bin/measure")]
        if case == "near":
            cmd.append("--near")
        if observer != "none":
            cmd.append(str(Path(observer).resolve(strict=True)))
        run = subprocess.run(
            [
                "./test",
                "-c",
                "opt",
                "--nocache_test_results",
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
        reports = sum(line.startswith("BUDGET {") for line in run.stdout.splitlines())
        if (
            run.returncode
            or len(samples) != n
            or reports != (0 if observer == "none" else n)
        ):
            sys.exit(
                f"Unexpected measurements for {case} {observer}\n{run.stdout[-1600:]}"
            )
        values = [statistics.median(col) for col in zip(*samples, strict=True)]
        print(case, observer, n, *(round(v, 3) for v in values), flush=True)
        if observer == "none":
            baseline = values
        elif args.check:
            wall, cpu, rss, _, _, switches, _ = (
                x - y for x, y in zip(values, baseline, strict=True)
            )
            limits = (
                [("CPU ms", cpu, 0.6), ("wall ms", wall, 1.5), ("RSS KiB", rss, 1024)]
                if case == "noop"
                else [("CPU ms", cpu, 8), ("voluntary switches", switches, 20)]
            )
            for metric, delta, ceiling in limits:
                if delta > ceiling:
                    failures.append(
                        f"{observer} {case} added {delta:.3f} {metric}, limit {ceiling}"
                    )
if failures:
    sys.exit("\n".join(failures))
if args.check:
    print("Observer performance checks passed")
