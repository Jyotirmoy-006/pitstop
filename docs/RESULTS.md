# Results on QNX OS 8.0

> See also [`ANALYSIS.md`](ANALYSIS.md): the audit of every claim, the corrections, and the bugs it found.

Measured 8 Dec 2026 (AI pit crew: 8 Dec) on the setup a judge can reproduce:

- **Target:** QNX OS 8.0.0 x86_64, image built with `mkqnximage --type=qemu`, booted in QEMU 8.2.2 with KVM, 4 vCPUs, 2 GB RAM.
- **Host:** Ubuntu 24.04 in WSL2 on Windows 11, AMD Ryzen 7 7435HS.
- **Toolchain:** QNX SDP 8.0, `qcc` (GCC 12.2.0, `gcc_ntox86_64`).

The raw output is in [`evidence/`](evidence/). Regenerate it with `host/wsl/evidence.sh`.

## Scenarios (`host/smoke_test.py`, run against the QNX target)

Run of 8 Dec 2026, 15:31 UTC, on a freshly booted VM ([`evidence/smoke_test.txt`](evidence/smoke_test.txt)). The run has 16 steps: 2 checks (a baseline, and an API request without the header) and 14 scenarios.

| Scenario | Result on QNX |
|---|---|
| Dashboard API request without the `X-PitStop` header | **403**, command refused |
| v1 → v2 upgrade while balancing | Promoted at a tick boundary. **0 ticks without a motor command** |
| v3 sign-flip | Ghost twin tipped to −12.2° at t = 0.13 s. **Rejected, real robot untouched** |
| v3 crash (null pointer after 1,500 calls) | Stopped answering in the ghost lap. **Rejected** |
| v3 slow (3 ms spin every 200th call) | Missed its budget 6 times in the ghost lap (worst call 1,152 µs). **Rejected** |
| v3 time bomb (full force about 4 s into service) | Promoted, left the ±6° envelope, **rolled back to v2**. Peak tilt seen at 30 Hz: 12.5° |
| `kill -9` on the active controller | **Standby took over in the same tick** |
| v3 drift (too much integral action) | Ghost twin tipped to 12° at t = 4.8 s. **Rejected before it drove** |
| v3 rogue (posts `safety off` over HTTP, then opens `/dev/cartpole`) | **telemd refused the command** (it came from the target), **QNX refused the open** (unprivileged controller, root-only actuator). **Rejected**; safety net still armed |
| v3 wear (passes every test, its gains fade in service) | Promoted, watch passed, **caught by the permanent 12° guard** a few seconds later; v2 back in control |
| v3 lag (in service, every 50th call takes 3 ms) | Each late tick covered by the standby, then **failover** on the miss rate. Worst call 3,081 µs: see the budget limitation in [`ANALYSIS.md`](ANALYSIS.md) |
| Actuator truth (`plantd`'s own count while PitStop was in charge, whole run) | 157 steps on a skipped update (a held command, about 0.05% of the run), **0 steps with the motor cut** |
| `kill -9` on `pitstopd` itself | **SLM restarted it**; the motor was cut for 18 ms, inside `plantd`'s 20 ms hold of the last force, and the robot stayed up; v2 redeployed through the ghost lap |
| `kill -9` on `plantd` (the robot's driver) | **SLM restarted it**; the live loop reconnected; v2 still in control |
| Naive restart (stop old, start new, 1.5 s start-up) | **1,505 ms without control. In this run the robot fell** (`fallen=True`). It fell in 4 of our last 7 runs on QNX, and in 15 of 20 simulated runs. The step passes either way: it checks the gap, not the fall |

**16 of 16 pass.** The event log written by `pitstopd` on the target is in [`evidence/pitstopd_events.log`](evidence/pitstopd_events.log).

**Restarts, repeated** ([`evidence/restarts.txt`](evidence/restarts.txt)): `kill -9` on `pitstopd` 6 times and on `plantd` 6 times, on a freshly booted VM, 15:33 UTC.

- **`pitstopd`:** back within 0.1 s every time. The motor was cut for 0 ms in all 6 runs, peak tilt was 0.5–0.8° and there were no falls. `plantd` held the last command while the supervisor was gone.
- **`plantd`:** the live loop reconnected within 0.1 s in all 6 runs, with no falls. A restarted `plantd` restarts the simulated robot upright, like rebooted hardware.

Both are triggered through `/dev/pitstop` (`crash`, `crash plantd`): `pitstopd` sends the `SIGKILL` itself, 100 ms after replying. Under heavy host load, with a game running on the laptop, one earlier `pitstopd` restart cut the motor for 38 ms, and an earlier build for 95 ms once. The robot didn't fall. On a loaded host the regression also failed twice: a stall over 20 ms cut the motor, and a ghost lap missed deadlines. That's why the evidence is taken on a quiet host.

## Timing (`host/wsl/bench.sh 60`)

Run of 8 Dec 2026, 15:37 UTC, on a freshly booted VM ([`evidence/timing.txt`](evidence/timing.txt)):

| | Idle, v2 in control | CPU storm: 4 spinners at prio 9, one per core |
|---|---|---|
| Loop rate (guest clock) | 1000.0 Hz | 998.7 Hz |
| Timer jitter, abs(period − 1 ms), p50 / p99 / p99.9 | 30 / 245 / 470 µs | 25 / 235 / 510 µs |
| Largest deviation from 1 ms (that is, a period of 2.5 ms and 9.5 ms) | 1.5 ms | 8.5 ms |
| Ticks off by more than 0.5 ms, either way, counted since start (the storm column includes the idle 67) | 67 | 160 |
| Controller round trip (`MsgSend` to `MsgReply`), p99 / max | 52 / 1,002 µs | 38 / 1,002 µs |
| Calls stopped by the kernel timeout (`ETIMEDOUT`) | 0 | 0 |
| Ticks without a motor command | 0 | 0 |
| Max tilt | 1.22° | 1.44° |

The 1,002 µs round-trip maximum and the 0 timeouts are both true. The 300 µs budget is a `TimerTimeout` that QNX 8.0 can only fire at the next 1 ms clock tick, so a call can exceed 300 µs without being stopped. Calls slower than the budget are therefore counted in the round-trip numbers, not in the timeout count ([`ANALYSIS.md`](ANALYSIS.md)). The "jitter" rows measure abs(period − 1 ms), so a late tick and the short tick that catches up after it are each counted once.

Whole tick, from timer wake to motor written, 60 s, v1 in control ([`evidence/whole_tick.txt`](evidence/whole_tick.txt)): **p99 134 µs, max 701 µs**, 0 skipped updates, 0 motor-cut steps. This is the work each tick does once it starts. It doesn't include how late the tick started: that is the timer jitter above.

**Across runs** on a fresh VM, the p99 values are steady: timer jitter p99 200–245 µs, whole tick p99 88–134 µs. The worst cases vary from run to run: a single period from 1.2 ms to 23 ms, and the whole tick max from 0.4 ms to 7.7 ms. They come from moments when the whole guest doesn't run, which we attribute to QEMU on a Windows laptop (see the caveats below). During such a stall `plantd` keeps applying the last command, and in none of the runs was the motor cut.

A CPU storm on every core leaves the p50 and p99 of the live loop at priority 60 unchanged. The spinners run below it, and the controllers it calls inherit priority 60 for the duration of each call.

## Priority inheritance, observed

`pidin` on the target while v2 is active and another v2 is the warm standby ([`evidence/dev_pitstop.txt`](evidence/dev_pitstop.txt)):

```
3117077   1 data/pitstop/bin/balance_v2   30f RECEIVE   <- standby: called by the shadow thread (prio 30)
3117079   1 data/pitstop/bin/balance_v2   60f RECEIVE   <- active: called by the live thread (prio 60)
```

Both are the same binary, spawned at priority 10. QNX moved each one to the priority of the thread that sends it messages. No configuration did this.

## AI pit crew (`host/pitcrew/evaluate.sh 3`)

Setup: the same QNX target. Models run locally with Ollama on the laptop GPU (RTX 3050 Laptop, 4 GB): `qwen2.5-coder:3b` for attempts 1–2 and `qwen2.5-coder:7b` for attempt 3. Each run starts from a fresh demo with balance v1.0 in control and sends one preset goal through the dashboard API. Raw output: [`evidence/ai_eval.txt`](evidence/ai_eval.txt), run of 8 Dec 2026: **7 of 9 goals met**. (The run of 6 Dec met 6 of 9.) Three runs per goal is a small sample: read these as "the loop works and is safe", not as a success rate.

| Goal (measured on the live robot, same test before and after) | Met | Example |
|---|---|---|
| Hold the centre in a 1 N side wind (mean offset < 0.3 m) | 2 of 3 | 0.991 m → 0.032 m, attempt 1 |
| Gentler: at least 20% less peak force after a standard 0.8 rad/s push | 3 of 3 | 6.67 N → 4.83 N, attempt 1 |
| Faster: at least 20% quicker back within 2° after the same push | 2 of 3 | 1.70 s → 0.71 s, attempt 3; in another run the pole stayed within 2° (peak 1.8°) |

The 23 versions written during the evaluation: 7 promoted and met the goal, 10 promoted and safe but missed it, 4 rejected by PitStop on QNX, 2 identical to the controller in charge (never deployed). Across all 104 AI-written versions so far, including development runs with earlier prompts and the video recording. Every version is a row in [`evidence/ai_versions.csv`](evidence/ai_versions.csv), with its model, goal, outcome, whether the robot fell while it was measured, and the code the model wrote. The summary is in [`evidence/ai_versions.txt`](evidence/ai_versions.txt):

| Outcome | Versions |
|---|---|
| Blocked by the sandbox before compiling (e.g. `fopen` and a `for` loop to log every reading, [`ai_19.c`](evidence/ai_examples/ai_19.c)) | 2 |
| Identical to the controller in charge, so not deployed | 24 |
| Rejected on QNX, mostly in the ghost lap (e.g. rate gain cut to 0.47×, twin tipped to 12°, [`ai_42.c`](evidence/ai_examples/ai_42.c)) | 8 |
| Promoted and safe, but missed the measured goal | 42 |
| Promoted and met the goal ([`ai_50.c`](evidence/ai_examples/ai_50.c), and the 7B model's [`ai_39.c`](evidence/ai_examples/ai_39.c)) | 28 |
| **Robot fell while a version was being measured** | **0** |

What we learned building it:
- **Telling the model what was measured matters.** Without "MEASURED ON THE LIVE ROBOT: 0.94 m from centre, GOAL NOT MET", the 7B model replied that the current controller "already has integral action, no change needed".
- **Small models copy.** 24 of 104 answers were the current controller again, sometimes with an explanation claiming a change. A "no change" check catches these before deploying, and the dashboard labels the model's explanation as unverified.
- **The engineering notes in the prompt must be physically correct.** They were checked in simulation first ([`host/sim/integral_check.py`](../host/sim/integral_check.py), [`host/sim/kick_check.py`](../host/sim/kick_check.py)). The twin and the QNX target agree closely: for an integral gain of 0.05 the simulator predicted 0.76 m off centre, and QNX measured 0.79 m.

## When the twin is wrong (`host/sim/mismatch_check.py`, offline)

The ghost lap tests on a twin that uses the same model as the plant. To see what happens when the twin is wrong, each controller from [`ghost_scenario.py`](../host/sim/ghost_scenario.py) was screened on the nominal twin and then run on 11 plants that differ from it. The variations were pole mass ±20%, pole length ±10%, cart mass +20%, cart friction, 3 ms sensor delay, 70% actuator authority, 2× sensor noise, and a combination of these. The disturbances were ones the ghost lap never uses: other kick times, and a 1.5 N wind from the other side. Each controller ran 30 s per plant with 2 seeds. The settings were fixed before the first run. This is the Python model, not a QNX measurement. Raw output: [`evidence/mismatch.txt`](evidence/mismatch.txt).

| Controller | Ghost lap (nominal twin) | Failed on the 22 mismatched runs |
|---|---|---|
| balance v1.0, balance v2.0 | pass | 0 / 22 each |
| 3 AI-style variants (integral, softer rate, harder gains) | pass | 0 / 22 each |
| v3 sign-flip, v3 drift | reject | 22 / 22 each |
| AI gentle (rate ×0.47) | reject | 2 / 22 |
| safety net (built-in last resort, not a candidate) | pass | 14 / 22 |

What this shows:
- **No accepted candidate failed** on any mismatched plant. That is 0 of 110 runs (5 controllers × 22), including the combined plant with 70% actuator authority.
- **Every candidate the ghost lap rejected as dangerous** failed on every plant.
- **The softer "gentle ×0.47" candidate** stayed up in 20 of 22 runs, so its rejection was over-cautious there. But in 16 of those 20 it tilted past 12°, the live guard's hard limit, so the guard would have removed it anyway.
- **We found a gap: the guard watches tilt, not cart position.** The safety net isn't strong enough for a 1.5 N wind. It drifted to the end of the track at about 7 s, even on the nominal plant, while staying under 6° of tilt, so the 12° guard never fired. On QNX `plantd` stops the cart at the end of the track rather than counting it as a fall. This experiment counts it as a failure. A cart-position guard is the next change to `pitstopd`.

## Caveats

- **Running the language model on the same laptop disturbs QEMU.** During 7B inference the guest sees more stalls. The active controller then answers late now and then: 7 times in the last run of the evaluation (`ai_eval.txt`; the counters cover the last run only, because each run restarts `pitstopd`). Every late answer was covered in the same tick by the standby or the safety net, and the count of ticks without a motor command stayed at 0. On real hardware the model would run on a separate development machine.

- **QEMU on a Windows laptop is not real-time hardware.** On a quiet host, 0.05–0.3% of periods exceed 1.5 ms. The worst single period is 1–23 ms, depending on the run. With a game running on the laptop we saw stalls over 100 ms. The pattern looks like the host descheduling the vCPU thread, which a guest RTOS cannot prevent. During those stalls the loop runs late, and `plantd` keeps applying the last command. In no run on a quiet host was the motor cut. On a Raspberry Pi 4/5 (`make ARCH=aarch64le`) or other bare metal this effect goes away. We have not measured that.
- **A QNX lesson we hit and fixed.** The first CPU-storm tool used one SCHED_FIFO spinner per core. Equal-priority FIFO threads never yield, and the orphaned process then **could not be torn down even by SIGKILL**. The fix was to make the spinners SCHED_RR and add a watcher one priority above them that exits when `pitstopd` goes away. This is in `qnx/tools/hog.c`.
