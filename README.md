# Bazel test budgets on Linux

Bazel creates a cgroup for each Linux sandbox and enforces the memory limit
and CPU rate. A [read-only observer](observer.cc) runs inside the sandbox via
`--run_under`. It checks the kernel settings before launching the test,
enforces a cumulative CPU budget and checks for OOM kills before returning.

| Size | CPU seconds | Max cores | Memory | Default Bazel timeout |
| --- | ---: | ---: | ---: | ---: |
| small | 5 | 1 | 256 MiB | 60 s |
| medium | 60 | 2 | 1 GiB | 300 s |
| large | 600 | 3 | 4 GiB | 900 s |
| enormous | 3600 | 4 | 16 GiB | 3600 s |

These budgets are experimental. The fixtures exercise small and medium.
[.bazelrc](.bazelrc) sets the native resource requests by size and enforces
them for TestRunner actions. Keep the observer's independent expectations
in sync with intentional policy changes.

The public executable target is `@test_budgets//:observer`. Import this module
with a pinned Bzlmod override and pass that label to `--run_under`. Copy the
resource flags from [.bazelrc](.bazelrc) into the consuming workspace. Bazel
does not load a dependency’s rc file. The observer builds with the Linux C++20 toolchain and requires pidfd_open.

## Try it

Tested on Debian 13 arm64, Linux 6.12 and Bazel 9.3.0. Requires Linux sandbox
support, systemd with DelegateSubgroup, cgroup v2 with CPU and memory
controllers, Python 3.10+, Bazelisk on the system PATH and sudo access.

```sh
./test //:baseline
./benchmark 3 > /tmp/results.jsonl
./test //:hang  # optional manual probe, expect TIMEOUT after one minute
```

The launcher uses sudo to start a temporary systemd service. Bazel and the
tests run as the invoking user. The launcher enables the delegated controllers
outside the sandbox. The observer requires a read-only cgroup mount inside.
Use `./test` for enforcement. Plain `bazel test` omits the observer.

The benchmark expects Bazel exit 3 because three targets deliberately fail.
A second invocation checks a successful child that finishes over budget
between polls. The benchmark checks all nine outcomes and returns zero
on success. Wall time covers execution after preflight, excluding the build.

## Failure modes

- Missing delegation can silently leave native limits unset. The observer
  rejects an unexpected sandbox path, writable mount, wrong CPU or memory
  limit, or enabled swap. Try `./test --default_test_resources=memory=512 //:baseline`.
  The baseline should fail before launch. The path check assumes Bazel 9.3.0's
  naming convention. Parent cgroups can impose tighter constraints.
- The observer waits on a process file descriptor for immediate exit
  notification. It schedules CPU checks from the remaining budget and
  configured core quota. The timeout is the larger of 500 ms and the
  remaining CPU time divided by the number of cores. The minimum wait
  affects termination latency only. Aggregate CPU includes sandbox setup
  and the observer itself. It signals the test process group on overrun
  and checks CPU again on exit. Polling can overshoot. Detached workers can
  escape the signal, so final cleanup relies on Bazel's sandbox.
- The kernel enforces `memory.max`. Any `oom_kill` in `memory.events` fails
  the test even if the parent ignores a worker's death. The observer shares
  the limit. If it dies first, Bazel can fail without a structured report.
  Handled allocation errors without an OOM kill aren't classified as OOM.
- Limits apply per sandbox invocation. This experiment assumes trusted local
  tests and does not cover remote execution, containers or aggregation across
  shards and retries. Experimental flags can change across Bazel versions.

## Performance acceptance test

Run `./acceptance` before releasing a change. It checks all nine enforcement
cases and runs `./profile --check`. The latter can also run independently.
It builds with `-c opt`, disables test caching and runs one job at a time.
It fails on a missing observation or when the difference between wrapped
and unwrapped medians exceeds any ceiling below.

| Workload | Runs per variant | Maximum added cost |
| --- | ---: | --- |
| No-op | 30 | 0.60 ms CPU, 1.50 ms elapsed, 1,024 KiB peak RSS |
| One second asleep near the CPU limit | 3 | 8 ms CPU, 20 voluntary context switches |

These ceilings allow headroom over the Debian 13 arm64 measurements.
The memory check catches the extra runtime libraries seen in the first
C++20 build. The near-limit check catches aggressive timer polling.
Use a quiet host for comparisons. The test needs delegated cgroups and
runs outside the normal Bazel suite so it can compare both execution modes.

## Observer overhead

The target compiles as C++20 with exceptions disabled. The optimized
Debian 13 arm64 build with GCC 14.2 linked only libc and the Linux loader.
Check your build with `readelf -d bazel-bin/observer` since toolchains vary.

The [implementation comparison](comparison.csv) measured 60 no-op tests per
variant under Bazel `-c opt`. The lean implementation uses clock_gettime,
typed durations, RAII descriptors and allocation-free parsing. Median added
CPU time was 0.264 ms, compared with 0.269 ms for v0.1.0 and 0.526 ms for
the experimental C++20 build using steady_clock and exceptions. The 0.005 ms
difference from C is within measurement noise.

### Historical polling comparison

[Measured medians](overhead.csv) across 114 sandbox runs of the original C
implementations. The current observer retains the 500 ms policy.

Run `./profile` for the current observer. To compare the former 2 ms
minimum and 200 ms early wakeup, build the previous observer first.

```sh
git show b6b5216:observer.c | cc -x c - -o prior
./profile prior
```

[measure.c](measure.c) uses wait4 to measure the child tree inside a fresh
sandbox. No-op runs /bin/true. Idle sleeps one second. Near sleeps the same
second after the harness consumes 4.81 CPU-seconds of a five-second budget.
Measurements exclude this preparation, compilation and sandbox setup.
Each row reports medians on Debian 13 arm64. Subtract the unwrapped median
for an estimate of overhead. Small samples are sensitive to scheduling.

| Case | Observer | Runs | Wall ms | CPU ms | Peak RSS KiB | Blocks in | Blocks out | Voluntary switches | Involuntary switches |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| near | none | 3 | 1003.309 | 1.069 | 1320.0 | 0.0 | 0.0 | 2.0 | 0.0 |
| near | 2 ms | 3 | 1007.047 | 14.061 | 1320.0 | 0.0 | 8.0 | 410.0 | 0.0 |
| near | 500 ms | 3 | 1006.989 | 2.445 | 1320.0 | 0.0 | 8.0 | 6.0 | 0.0 |
| noop | none | 30 | 0.214 | 0.177 | 1160.0 | 0.0 | 0.0 | 1.0 | 0.0 |
| noop | 2 ms | 30 | 0.51 | 0.481 | 1268.0 | 0.0 | 0.0 | 3.0 | 0.0 |
| noop | 500 ms | 30 | 0.503 | 0.473 | 1268.0 | 0.0 | 0.0 | 3.0 | 0.0 |
| idle | none | 5 | 1005.801 | 1.071 | 1320.0 | 0.0 | 0.0 | 2.0 | 0.0 |
| idle | 2 ms | 5 | 1005.076 | 1.978 | 1320.0 | 0.0 | 0.0 | 4.0 | 0.0 |
| idle | 500 ms | 5 | 1005.206 | 2.044 | 1332.0 | 0.0 | 0.0 | 4.0 | 0.0 |

Peak RSS is the largest individual process peak. Voluntary context switches
include blocking waits. They help show polling cost, but cannot count hardware
interrupts. Linux [block accounting](https://github.com/torvalds/linux/blob/v6.12/include/linux/task_io_accounting_ops.h)
uses 512-byte units. A report appended to the test log can dirty a page.
Block charges depend on caching and writeback and do not measure physical
disk traffic. Reading cpu.stat fetches kernel counters from a virtual file.

## VM measurements

Medians of three runs per target. See [raw measurements](results.jsonl).

| Target | Wall s | CPU s | Peak MiB | Result |
| --- | ---: | ---: | ---: | --- |
| `//:late_success` | 0.266 | 5.084 | 4.59 | CPU |
| `//:baseline` | 0.416 | 0.417 | 5.87 | PASS |
| `//:paced` | 6.092 | 0.419 | 5.64 | PASS |
| `//:sleeping` | 6.015 | 0.023 | 5.80 | PASS |
| `//:cpu_over` | 5.003 | 5.029 | 6.11 | CPU |
| `//:medium_cpu` | 3.260 | 6.518 | 6.00 | PASS |
| `//:memory_over` | 0.029 | 0.030 | 256.00 | MEMORY |
| `//:medium_memory` | 0.020 | 0.030 | 294.23 | PASS |
| `//:ordinary_failure` | 0.010 | 0.016 | 5.38 | FAIL |

The late_success fixture starts with about 190 ms left and burns 260 ms.
The child exits zero before the first timer expires. The final cpu.stat
read must still fail the test. Two workers each requesting 3.25 CPU-seconds
trigger active termination under small and finish under medium. The memory
fixture holds 144 MiB in the parent and allocates another 144 MiB in a child.
The observer detects OOM even when the parent ignores the worker's death.
