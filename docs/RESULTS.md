# Results on QNX OS 8.0

Measured 5 Dec 2026 on the setup a judge can reproduce:

- **Target:** QNX OS 8.0.0 x86_64, image built with `mkqnximage --type=qemu`, booted in QEMU 8.2.2 with KVM, 4 vCPUs, 2 GB RAM.
- **Host:** Ubuntu 24.04 in WSL2 on Windows 11, AMD Ryzen 7 7435HS.
- **Toolchain:** QNX SDP 8.0, `qcc` (GCC 12.2.0, `gcc_ntox86_64`).

The raw output is in [`evidence/`](evidence/). Regenerate it with `host/wsl/evidence.sh`.

## Scenarios (`host/smoke_test.py`, run against the QNX target)

| Scenario | Result on QNX |
|---|---|
| v1 → v2 upgrade while balancing | Promoted at a tick boundary. **0 ticks without control** |
| v3 sign-flip | Ghost twin tipped to −12.2° at t = 0.14 s. **Rejected, real robot untouched** |
| v3 crash (null pointer after 1500 calls) | Stopped answering at t = 1.50 s. **Rejected** |
| v3 slow (3 ms spin every 200th call) | Missed 6 deadlines (budget 300 µs). **Rejected** |
| v3 time bomb (full force 4 s after taking control) | Promoted, left the ±6° envelope, **rolled back to v2 in the same tick** |
| `kill -9` on the active controller | **Standby took over in the same tick** |
| Naive restart (stop old, start new) | **1,506 ms without control. The robot fell** |

All 8 pass. The event log written by `pitstopd` on the target is in [`evidence/pitstopd_events.log`](evidence/pitstopd_events.log).

## Timing (`host/wsl/bench.sh 60`)

| | Idle, v2 in control | CPU storm: 4 spinners at prio 9, one per core |
|---|---|---|
| Loop rate (guest clock) | 999.8 Hz | 999.5 Hz |
| Timer jitter, abs(period − 1 ms), p50 / p99 / p99.9 | 30 / 240 / 520 µs | 25 / 235 / 495 µs |
| Controller round trip (`MsgSend` to `MsgReply`), p99 | 16 µs | 28 µs |
| Live deadline misses | 0 | 0 |
| Ticks without any controller | 0 | 0 |
| Max tilt | 1.44° | 1.28° |

A full CPU storm on every core leaves the percentiles of the live loop at priority 60 unchanged. The spinners run below it, and the controllers it calls inherit priority 60 for the duration of each call.

## Priority inheritance, observed

`pidin` on the target while v2 is active and another v2 is the warm standby:

```
1200130   1 data/pitstop/bin/balance_v2   60f RECEIVE   <- active: called by the live thread (prio 60)
1122322   1 data/pitstop/bin/balance_v2   30f RECEIVE   <- standby: called by the shadow thread (prio 30)
```

Both are the same binary, spawned at priority 10. QNX moved each one to the priority of the thread that sends it messages. No configuration did this.

## Caveats

- **QEMU on a Windows laptop is not real-time hardware.** About 0.25% of periods exceed 1.5 ms, with a worst case of a few ms. The pattern looks like the host descheduling the vCPU thread, which a guest RTOS cannot prevent. During those stalls the loop runs late, but it is never without a controller: "ticks without any controller" stays at 0 in every run. On a Raspberry Pi 4/5 (`make ARCH=aarch64le`) or other bare metal this effect goes away. We have not measured that.
- **A QNX lesson we hit and fixed.** The first CPU-storm tool used one SCHED_FIFO spinner per core. Equal-priority FIFO threads never yield, and the orphaned process then **could not be torn down even by SIGKILL**. The fix was to make the spinners SCHED_RR and add a watcher one priority above them that exits when `pitstopd` goes away. This is in `qnx/tools/hog.c`.
