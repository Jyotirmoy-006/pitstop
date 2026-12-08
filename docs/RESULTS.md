# Results on QNX OS 8.0

> See also [`ANALYSIS.md`](ANALYSIS.md): the audit of every claim, the corrections, and the bugs it found.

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
| Timer jitter, worst case | 1,315 µs | **5,101 µs** |
| Periods over 1.5 ms (stalls) in 60 s | 147 | 185 |
| Controller answers later than its 300 µs budget | 0 | 0 |
| Ticks without a motor command | 0 | 0 |
| Max tilt | 1.44° | 1.28° |

A full CPU storm on every core leaves the p50 and p99 of the live loop at priority 60 unchanged. The spinners run below it, and the controllers it calls inherit priority 60 for the duration of each call. The worst case is not unchanged: it rises from 1.3 ms to 5.1 ms. About 0.25% of periods exceed 1.5 ms, and the next section explains why we attribute this to QEMU rather than to QNX. During a stall the robot keeps the last command; the motor is never cut.

## Priority inheritance, observed

`pidin` on the target while v2 is active and another v2 is the warm standby:

```
1200130   1 data/pitstop/bin/balance_v2   60f RECEIVE   <- active: called by the live thread (prio 60)
1122322   1 data/pitstop/bin/balance_v2   30f RECEIVE   <- standby: called by the shadow thread (prio 30)
```

Both are the same binary, spawned at priority 10. QNX moved each one to the priority of the thread that sends it messages. No configuration did this.

## AI pit crew (`host/pitcrew/evaluate.sh 3`)

Setup: the same QNX target. Models run locally with Ollama on the laptop GPU (RTX 3050 Laptop, 4 GB): `qwen2.5-coder:3b` for attempts 1–2 and `qwen2.5-coder:7b` for attempt 3. Each run starts from a fresh demo with balance v1.0 in control and sends one preset goal through the dashboard API. Raw output: [`evidence/ai_eval.txt`](evidence/ai_eval.txt), run of 8 Dec 2026: **7 of 9 goals met**. (The run of 6 Dec met 6 of 9.) Three runs per goal is a small sample: read these as "the loop works and is safe", not as a success rate.

| Goal (measured on the live robot, same test before and after) | Met | Example |
|---|---|---|
| Hold the centre in a 1 N side wind (mean offset < 0.3 m) | 2 of 3 | 0.991 m → 0.032 m, attempt 1 |
| Gentler: at least 20% less peak force after a standard 0.8 rad/s push | 3 of 3 | 6.67 N → 4.83 N, attempt 1 |
| Faster: at least 20% quicker back within 2° after the same push | 2 of 3 | 1.70 s → 0.71 s, attempt 3; in another run the pole stayed within 2° (peak 1.8°) |

The 23 versions written during the evaluation: 7 promoted and met the goal, 10 promoted and safe but missed it, 4 rejected by PitStop on QNX, 2 identical to the controller in charge (never deployed). Across all 103 AI-written versions so far, including development runs with earlier prompts and the video recording ([`evidence/ai_versions.txt`](evidence/ai_versions.txt)):

| Outcome | Versions |
|---|---|
| Blocked by the sandbox before compiling (e.g. `fopen` and a `for` loop to log every reading, [`ai_19.c`](evidence/ai_examples/ai_19.c)) | 2 |
| Identical to the controller in charge, so not deployed | 24 |
| Rejected on QNX, mostly in the ghost lap (e.g. rate gain cut to 0.47×, twin tipped to 12°, [`ai_42.c`](evidence/ai_examples/ai_42.c)) | 8 |
| Promoted and safe, but missed the measured goal | 42 |
| Promoted and met the goal ([`ai_50.c`](evidence/ai_examples/ai_50.c), and the 7B model's [`ai_39.c`](evidence/ai_examples/ai_39.c)) | 27 |
| **Robot fell** | **0** |

What we learned building it:
- **Telling the model what was measured matters.** Without "MEASURED ON THE LIVE ROBOT: 0.94 m from centre, GOAL NOT MET", the 7B model replied that the current controller "already has integral action, no change needed".
- **Small models copy.** 24 of 103 answers were the current controller again, sometimes with an explanation claiming a change. A "no change" check catches these before deploying, and the dashboard labels the model's explanation as unverified.
- **The engineering notes in the prompt must be physically correct.** They were checked in simulation first ([`host/sim/integral_check.py`](../host/sim/integral_check.py), [`host/sim/kick_check.py`](../host/sim/kick_check.py)). The twin and the QNX target agree closely: for an integral gain of 0.05 the simulator predicted 0.76 m off centre, and QNX measured 0.79 m.

## Caveats

- **Running the language model on the same laptop disturbs QEMU.** During 7B inference the guest sees more stalls. The active controller then answers late a few dozen times per run (25 in the last evaluation). Every late answer was covered in the same tick by the standby or the safety net, and the "ticks without control" counter stayed at 0. On real hardware the model would run on a separate development machine.

- **QEMU on a Windows laptop is not real-time hardware.** About 0.25% of periods exceed 1.5 ms, with a worst case of a few ms. The pattern looks like the host descheduling the vCPU thread, which a guest RTOS cannot prevent. During those stalls the loop runs late, but it is never without a controller: "ticks without any controller" stays at 0 in every run. On a Raspberry Pi 4/5 (`make ARCH=aarch64le`) or other bare metal this effect goes away. We have not measured that.
- **A QNX lesson we hit and fixed.** The first CPU-storm tool used one SCHED_FIFO spinner per core. Equal-priority FIFO threads never yield, and the orphaned process then **could not be torn down even by SIGKILL**. The fix was to make the spinners SCHED_RR and add a watcher one priority above them that exits when `pitstopd` goes away. This is in `qnx/tools/hog.c`.
