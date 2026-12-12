# Bazel test budgets on Linux

Bazel creates a cgroup for each Linux sandbox and enforces the memory limit
and CPU rate. A [read-only observer](budget.py) runs inside the sandbox via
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
does not load a dependency’s rc file. The observer requires /usr/bin/python3.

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
- The observer samples aggregate `cpu.stat` every 20 ms, including sandbox
  startup and its own CPU use. It signals the test process group on overrun
  and checks CPU again on exit. Polling can overshoot. Detached workers can
  escape the signal, so final cleanup relies on Bazel's sandbox.
- The kernel enforces `memory.max`. Any `oom_kill` in `memory.events` fails
  the test even if the parent ignores a worker's death. The observer shares
  the limit. If it dies first, Bazel can fail without a structured report.
  Handled allocation errors without an OOM kill aren't classified as OOM.
- Limits apply per sandbox invocation. This experiment assumes trusted local
  tests and does not cover remote execution, containers or aggregation across
  shards and retries. Experimental flags can change across Bazel versions.

## VM measurements

Medians of three runs per target. See [raw measurements](results.jsonl).

| Target | Wall s | CPU s | Peak MiB | Result |
| --- | ---: | ---: | ---: | --- |
| `//:baseline` | 0.431 | 0.431 | 10.33 | PASS |
| `//:paced` | 6.069 | 0.489 | 10.31 | PASS |
| `//:sleeping` | 6.028 | 0.087 | 10.27 | PASS |
| `//:cpu_over` | 4.954 | 5.015 | 11.01 | CPU |
| `//:medium_cpu` | 2.727 | 5.450 | 10.68 | PASS |
| `//:memory_over` | 0.044 | 0.052 | 256.00 | MEMORY |
| `//:medium_memory` | 0.043 | 0.051 | 298.48 | PASS |
| `//:ordinary_failure` | 0.021 | 0.025 | 10.45 | FAIL |

The paced case adds sleeps to the baseline work. Two workers each requesting
2.7 CPU-seconds exceed the small budget and finish under medium. The memory
fixture holds 144 MiB in the parent and allocates another 144 MiB in a child.
The parent returns success even if the child dies. The observer caught the
OOM kill in all three small runs. The medium runs completed without a kill.
