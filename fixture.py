#!/usr/bin/python3
import os
import time

case = os.environ["TEST_TARGET"].split(":")[-1]


def burn(seconds):
    end = time.process_time() + seconds
    while time.process_time() < end:
        sum(range(1000))


if case in ("baseline", "throttled"):
    burn(0.4)
elif case == "hang":
    time.sleep(120)
elif case == "sleeping":
    time.sleep(6)
elif case in ("cpu_over", "medium_cpu"):
    for _ in range(2):
        if not os.fork():
            burn(2.7)
            os._exit(0)
    for _ in range(2):
        assert os.wait()[1] == 0
elif case == "memory_over":
    # Each process fits separately. Together they exceed the small budget.
    hold = bytearray(144 << 20)
    if not os.fork():
        extra = bytearray(144 << 20)
        os._exit(0)
    assert os.wait()[1] == 0
elif case == "ordinary_failure":
    raise SystemExit(7)
else:
    raise ValueError(case)
