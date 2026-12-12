# Bazel test budgets on Linux

Bazel creates a cgroup for each Linux sandbox and enforces the memory limit
and CPU rate. A [read-only observer](observer.c) runs inside the sandbox via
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
does not load a dependency’s rc file. The observer builds with the Linux C toolchain and requires pidfd_open.

## Try it

Tested on Debian 13 arm64, Linux 6.12 and Bazel 9.3.0. Requires Linux sandbox
support, systemd with DelegateSubgroup, cgroup v2 with CPU and memory
controllers, Python 3, Bazelisk on the system PATH and sudo access.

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
It checks all eight outcomes and selected measurements, then returns zero
on success. Wall time covers execution after preflight, excluding the build.

## Failure modes

- Missing delegation can silently leave native limits unset. The observer
  rejects an unexpected sandbox path, writable mount, wrong CPU or memory
  limit, or enabled swap. Try `./test --default_test_resources=memory=512 //:baseline`.
  The baseline should fail before launch. The path check assumes Bazel 9.3.0's
  naming convention. Parent cgroups can impose tighter constraints.
- The observer waits on a process file descriptor for immediate exit
  notification. It schedules CPU checks from the remaining budget and
  configured core quota, allowing two 100 ms periods for bursts. Within
  that margin it polls every 2 ms. Aggregate CPU includes sandbox setup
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

## Observer overhead

Run `./profile` to compare unwrapped and observed tests. To include the
previous implementation, run the following from this checkout. Keep the
comparison script in the workspace because the sandbox hides host /tmp.

```sh
git show 4136790:budget.py > previous.py
chmod +x previous.py
./profile previous.py
```

[measure.c](measure.c) times fork to exit inside each fresh Linux sandbox.
It uses wait4 for child tree CPU time and the largest individual process's
peak RSS. This excludes the harness, Bazel analysis, compilation and sandbox
setup. RSS is not aggregate cgroup memory. The no-op uses /bin/true and the
idle case sleeps for one second. Results below are medians on the same VM.
The difference between each wrapped and unwrapped median estimates overhead.

| Case | Observer | Runs | Wall ms | CPU ms | Peak RSS KiB |
| --- | --- | ---: | ---: | ---: | ---: |
| noop | none | 30 | 0.216 | 0.182 | 1160.0 |
| noop | Python | 30 | 32.741 | 12.262 | 11316.0 |
| noop | C | 30 | 0.474 | 0.465 | 1268.0 |
| idle | none | 5 | 1002.074 | 1.214 | 1316.0 |
| idle | Python | 5 | 1040.612 | 39.345 | 11316.0 |
| idle | C | 5 | 1006.349 | 2.063 | 1320.0 |

## VM measurements

Medians of three runs per target. See [raw measurements](results.jsonl).

| Target | Wall s | CPU s | Peak MiB | Result |
| --- | ---: | ---: | ---: | --- |
| `//:baseline` | 0.410 | 0.419 | 5.62 | PASS |
| `//:paced` | 6.067 | 0.421 | 5.55 | PASS |
| `//:sleeping` | 6.013 | 0.022 | 5.59 | PASS |
| `//:cpu_over` | 4.981 | 5.002 | 6.35 | CPU |
| `//:medium_cpu` | 2.722 | 5.418 | 6.20 | PASS |
| `//:memory_over` | 0.022 | 0.028 | 256.00 | MEMORY |
| `//:medium_memory` | 0.016 | 0.025 | 294.52 | PASS |
| `//:ordinary_failure` | 0.006 | 0.017 | 6.12 | FAIL |

The paced case adds sleeps to the baseline work. Two workers each requesting
2.7 CPU-seconds exceed the small budget and finish under medium. The memory
fixture holds 144 MiB in the parent and allocates another 144 MiB in a child.
The parent returns success even if the child dies. The observer caught the
OOM kill in all three small runs. The medium runs completed without a kill.
