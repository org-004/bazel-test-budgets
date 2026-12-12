# Bazel test budgets on Linux

Declare a test's size in BUILD.bazel. The local runner reads Bazel's `TEST_SIZE`
and gives each test invocation a fresh cgroup v2. All its workers share one
CPU budget and one memory limit. Bazel still enforces the elapsed time limit.

| Size | CPU seconds | Memory | Default Bazel timeout |
| --- | ---: | ---: | ---: |
| small | 5 | 256 MiB | 60 s |
| medium | 60 | 1 GiB | 300 s |
| large | 600 | 4 GiB | 900 s |
| enormous | 3600 | 16 GiB | 3600 s |

These are experimental budgets. The fixtures exercise small and medium.

## Try it

Use a trusted Linux checkout with systemd supporting DelegateSubgroup,
cgroup v2 with CPU and memory controllers, Python 3, Bazelisk on the system
PATH and sudo access. Tested on Debian 13 arm64, Linux 6.12 and Bazel 9.3.0.

```sh
./test //:baseline
./test --test_size_filters=small //:baseline //:throttled
./benchmark 3 > results.jsonl
./test //:hang  # separate manual probe, expect TIMEOUT after one minute
```

The launcher uses sudo to start a temporary systemd service. Bazel and the
tests run as the invoking user. The service delegates a subtree to that user.
The runner enables the controllers there, outside the test groups. It uses
local execution, batch mode and uncached test results. Plain `bazel test`
bypasses the monitor.

The benchmark checks seven targets per run. Three intentionally fail, so
`./test //...` should exit 3. The benchmark checks the Bazel exit code,
each outcome and resource measurements, then exits zero on success.
Each JSON line describes one test invocation. Wall time excludes the Bazel
build and service startup.

## How it works

- [budget.py](budget.py) runs via Bazel's `--run_under`. The child joins its
  group before exec. The monitor stays outside and polls `cpu.stat` every
  20 ms. It kills the group on overrun and checks the final reading too.
  Concurrent workers and scheduling delays can increase overshoot.
- The kernel enforces `memory.max` with swap disabled. The monitor reads
  `memory.peak` and detects OOM kills through `memory.events`. An allocation
  that fails without an OOM kill can surface as an ordinary test failure.
- The throttling fixture sets `cpu.max` to 5 ms per 100 ms to simulate
  scarce CPU. Waiting consumes no CPU budget. Severe starvation can still
  trigger Bazel's wall timeout.
- This prototype assumes trusted tests. They share the runner's user and
  can change delegated controls. It doesn't implement lint, remote execution
  or aggregation across shards and retries. A Bazel timeout can terminate
  the monitor before it emits a record.

## VM measurements

Medians of three runs per target. See [raw measurements](results.jsonl).

| Target | Wall s | CPU s | Peak MiB | Result |
| --- | ---: | ---: | ---: | --- |
| `//:baseline` | 0.434 | 0.407 | 2.98 | PASS |
| `//:throttled` | 8.124 | 0.414 | 2.98 | PASS |
| `//:sleeping` | 6.031 | 0.013 | 2.98 | PASS |
| `//:cpu_over` | 2.530 | 5.025 | 3.76 | CPU |
| `//:medium_cpu` | 2.739 | 5.408 | 3.80 | PASS |
| `//:memory_over` | 0.040 | 0.020 | 256.00 | MEMORY |
| `//:ordinary_failure` | 0.030 | 0.007 | 2.99 | FAIL |

The baseline and throttled targets burn 0.4 CPU-seconds each. Both passed
even though the throttled run took over five seconds of elapsed time.
Two workers burning 2.7 CPU-seconds each exceeded the shared small budget
and passed under medium. The memory fixture held 144 MiB in the parent and
allocated another 144 MiB in its child. The kernel killed the group.
The ordinary failure preserved exit code 7.

The six-second sleep passed. A separate run of `./test //:hang`, which
requests a 120-second sleep, reported `TIMEOUT in 60.0s`.
