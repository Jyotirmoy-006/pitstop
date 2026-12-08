# PitStop: analysis of the working logic, and reality checks

Audit of 6–8 Dec 2026. Every claim PitStop makes was checked three ways:

- against the code;
- in the simulator (`host/sim/reality_checks.py`, `host/sim/drift_check.py`), which uses the same plant model and noise as QNX;
- on the QNX 8.0 target (`host/smoke_test.py`, `host/reality_qnx.py`).

Wrong claims were corrected. The bugs and gaps found were fixed and re-verified on QNX.

## 1. How it works, step by step

### One control tick (1 kHz, `pitstopd` live thread, priority 60, CPU 0)

1. A periodic **timer pulse** wakes the thread (`rt_periodic_pulse`, `MsgReceivePulse`). If the guest was paused, the queued pulses run back to back, so no tick is silently lost.
2. It reads the robot with `devctl(DCMD_CARTPOLE_GET)` on `/dev/cartpole`. `plantd` answers at the caller's priority (QNX server priority inheritance).
3. It takes a snapshot of the roles (active, standby) under a mutex. Promotion, rollback and failover only change pointers, so a swap always lands **between two ticks**.
4. It calls the active controller: `MsgSend` with `TimerTimeout` (300 µs, send and reply). The controller channel is created without `_NTO_CHF_UNBLOCK`, so a timeout releases the caller at once, even while the controller is still computing.
5. On a late answer, the **standby** answers for this tick. After 3 late answers in a row, or if the controller has died, the standby takes over for good (failover). With no standby, the **built-in safety-net LQR** answers.
6. **Runtime assurance**, acting in the same tick:
   - for 5 s after a promotion, a tilt beyond ±6° rolls back to the previous version (the *watch*);
   - at all times, a tilt beyond 12° hands over to the standby (the *guard*, added in this audit).
7. It writes the force with `devctl(DCMD_CARTPOLE_SET)`. `plantd` keeps a command for 20 ms, then cuts the motor (actuator watchdog).
8. It publishes telemetry to shared memory (seqlock) for the dashboard, and the state to the shadow thread.

### One upgrade (shadow thread, priority 30, CPUs 1–2)

1. **Spawn** the new version (`posix_spawn`, SCHED_FIFO 10). It registers itself by writing to `/dev/pitstop`. The kernel's `ctp->info.pid` must match, and only a process that `pitstopd` spawned is accepted.
2. **Ghost lap.** The candidate drives a copy of the robot, forked from its current state, with the same physics model and its own noise. The script is 24 s of twin time, run at 4× real time (about 6 s): kicks of ±0.8 rad/s at 1 s and 3 s, a 1 N side wind from 5 to 13 s, a 1.2 rad/s kick at 15 s, and a quiet settle from 16 to 24 s. The candidate sees noisy sensors (0.1° angle, 0.6°/s rate, 1 mm position). It is rejected if the twin tips beyond 12°, the cart reaches the end stop (±2.2 m), oscillation grows in the settle phase (RMS up 1.5× and above 1.5°), it is late on more than 5 calls and more than 0.1% of them, or it stops answering. *(Before this audit the ghost lap was 3 s with two kicks; see section 2.)* Because the shadow thread calls it at priority 30, the candidate runs at 30 and can't delay the live loop. That is QNX priority inheritance, visible in `pidin`.
3. **Sync.** The old version exports its internal state and the new one imports it. Then it runs on live sensor data for 200 ms, not in control. It is rejected if it crashes or answers late more than twice. The mean gap to the controller in charge over the last 50 ms is reported, not gated (section 4 explains why).
4. **Promote.** The pointers are swapped; the previous version becomes the warm standby.
5. **Watch.** For 5 s, leaving ±6° rolls back.

## 2. Claims against evidence

| Claim | Status | Evidence |
|---|---|---|
| A swap leaves **0 ticks without a motor command** | ✅ true, but the strong evidence is the actuator's | `pitstopd` counts ticks on which no motor command was written: a failed sensor read, or no controller and no safety net (since 8 Dec 2026 a failed read counts too; before, it only counted the second case, which the always-on safety net makes nearly impossible). Always 0. This is PitStop counting itself, so the independent check is `plantd`'s. New: `plantd` counts physics steps on a command at least 2 ms old, and steps with the motor cut. Fresh VM, 60 s: **0 skipped, 0 cut** ([`evidence/whole_tick.txt`](evidence/whole_tick.txt)). Full 16-scenario run: **157 skipped (about 0.05%), 0 cut** ([`evidence/smoke_test.txt`](evidence/smoke_test.txt)). Before rebooting a 3 h old VM: 14–29 skipped (up to 0.07%), 0 cut |
| The candidate can't disturb the live loop | ✅ | Priority 60 vs 30 for the same binary, in `pidin`. Late answers during ghost laps: 0 |
| Sign-flip / crash / slow releases are rejected before touching the robot | ✅ | 16/16 regression run on QNX |
| Time bomb is "rolled back in the same tick" | ⚠️ **corrected** | Rollback happens in the tick that detects 6°. The bad push starts about **70 ms earlier**, and the pole peaks at about **13°** (simulator 13.0°; QNX 11.9–13.4° across runs, seen at 30 Hz). It never fell in 20 simulated runs or on QNX |
| `kill -9` → the standby takes over in the same tick | ✅ | `MsgSend` to a dead process fails immediately; the standby answers in the same tick |
| Naive restart **drops the robot** | ⚠️ **corrected** | Depends on the start-up time. Simulator, 20 runs per gap: 0 falls up to 800 ms; 15/20 falls at 1.5 s. Peak tilt: 3° at 500 ms, 12–27° at 800 ms. On QNX at 1.5 s: **4 falls in the last 7 runs**. True statement: "with a 1.5 s start-up the robot usually falls, and always leaves any safe envelope" |
| The ghost lap is a sufficient safety gate | ❌ **was false; fixed twice** | A controller with too much integral action (Ki 2–8) passed the old 3 s ghost lap *and* the 5 s watch, then swung to 44° (simulator). **Fix 1:** a permanent 12° guard, which caught `v3_drift` on QNX 0.7–2.2 s after its watch ended. **Fix 2:** the ghost lap is now 24 s of twin time at 4× speed, with wind, a harder kick and a growth check (`host/sim/ghost_scenario.py` checks it against 9 controllers). On QNX `v3_drift` is now **rejected before it ever drives** (twin tipped to 12° at 4.7 s). Good versions pass with 0 late answers out of 24,000 calls. The guard stays as the backstop, and now has its own scenario: `v3_wear` passes the ghost lap and the watch, fades in service, and the guard catches it on QNX |
| AI "gentler" goal measured correctly | ⚠️ **was biased; fixed** | The peak force was read from 30 Hz telemetry, under-reading the 1 kHz peak by 9% on average (20% worst) against a 20% threshold. **Fix:** `pitstopd` publishes the true 1 kHz peak (`fpk`). Audit of past successes: the two in the evaluation (ai v60, v61) really lowered the rate gain to about 0.7×. A development-era "success" (ai v18) only changed the integral gain and was not real |
| Sandbox keeps model code inside the function | ❌ **was incomplete; fixed** | `return 0; } float g; {` had balanced braces and was accepted. It failed later in `qcc`, so nothing ran. **Fix:** brace depth may never drop below zero. Tests added for two escape attempts |
| Controller round trip p99 16–28 µs | ⚠️ **depends on VM uptime** | Fresh VM: 20–34 µs p99 ([`evidence/timing.txt`](evidence/timing.txt)). After about 3 h of uptime: 316 µs p99, and the whole tick p99 reached 916 µs. **A VM reboot restores it.** The cause (QEMU, KVM under WSL, or the guest) is not isolated |
| "Without missing a 1 ms deadline" (the README's first headline) | ❌ **was overstated; reworded** | Once a tick starts, its work is fast: whole tick from timer wake to motor written, fresh VM, **p99 134 µs, max 701 µs** ([`evidence/whole_tick.txt`](evidence/whole_tick.txt); earlier runs: p99 88–104 µs). But the ticks don't always start on time. [`evidence/timing.txt`](evidence/timing.txt) shows 67 periods over 1.5 ms in 60 s idle (worst 1.5 ms) and 160 under the CPU storm (worst **8.5 ms**). Across runs, the worst period ranges from 1.2 to 23 ms. During these stalls `plantd` holds the last command (counted as skipped updates) and the motor is never cut. The headline is now "between two control ticks, without the motor ever cutting out" |
| The CPU storm leaves the loop "unchanged" | ⚠️ **corrected** | True for p50 and p99 timer jitter: 30 / 245 µs idle, 25 / 235 µs under the storm. The worst case is set by host stalls, not by the storm, and varies from run to run |

## 3. Bugs found and fixed during this audit

1. **Guard blamed the rescuer.** The first version of the 12° guard fired on the very next tick after a rollback, because the pole was still tilting to 13° while v2 recovered it. It then removed v2 too, leaving only the safety net. **Fix:** a 2 s grace period after any change of controller. Found by the regression run, then re-verified at 10/10.
2. **"Host stalls" was inflated.** One 5 ms pause produces about 5 ticks off schedule, because of the catch-up burst. It is now labelled "ticks >0.5 ms off schedule".
3. **Latency histogram saturated at 400 µs**, which hid how bad a long-running VM was. It now runs up to 1 ms.
4. **The sandbox** allowed the function-scope escape described above.
5. **The "gentle" goal** used under-sampled peaks.
6. **Actuator counts were attributed to the wrong mode.** The stale and motor-cut steps that `plantd` reports since the previous tick were credited to the safety mode of the current tick. Steps from a naive restart (safety net off) could be counted against PitStop if the net was switched back on in between. They are now attributed to the previous tick's mode.
7. **A fallen rod stopped at a fixed 90°**, lying inside the rail. It now comes to rest where the cell geometry puts it: on the rail tray (about 110°) or on the top corner of an end-stop post (`cp_rest_angle` in `qnx/common/cartpole_model.h`). Upright, these limits are all beyond 90°, so the balancing dynamics are unchanged.
8. **The guard fired on a robot that had already fallen.** After a naive restart (the baseline the regression uses to show what PitStop prevents), the rod lay on the tray and the 12° guard kept reporting a trip, which mixed the baseline's result with guard events. The guard now skips a fallen robot (`!st.fallen` in `qnx/pitstopd/pitstopd.c`): once the rod is down there is nothing left to guard, and the fall itself is already reported.
9. **"Ticks without control" could hardly ever count anything.** It only counted ticks where neither a controller nor the always-on safety net produced a force, and it skipped ticks whose sensor read failed (no command written). It now counts every tick on which no motor command was written while PitStop was in charge. The headline evidence is now `plantd`'s own count of motor-cut steps, which PitStop can't influence.
10. **A failed sensor read was never detected.** `plant_get()` returned `devctl()`'s result and the live loop compared it with -1. But `devctl()` returns an error number, never -1, so a failed read went on with stale data. It now checks for `EOK`. Both robot calls also got a kernel timeout (`TimerTimeout`, 500 µs), so a stalled `plantd` can't block the live loop.
11. **Real-time basics were assumed, not stated.** Priority inheritance was the QNX default, and memory was never explicitly locked. `pitstopd` and `plantd` now create their mutexes with `PTHREAD_PRIO_INHERIT` and call `mlockall()` before any thread starts.

Found in a second, independent review (8 Dec), fixed and re-verified on QNX (16/16 scenarios):

12. **A controller could command the robot over HTTP.** Controllers were refused by `/dev/pitstop` and `/dev/cartpole`. But nothing stopped one from opening a TCP socket to the dashboard on the same machine and posting `safety off`. `telemd` now refuses commands whose TCP source is the target itself. `v3_rogue` tries exactly this, and the attempt shows up as a SECURITY event.
13. **The cross-site check could be faked from the URL.** `telemd` searched the whole request for `X-PitStop:`, so a query string like `/api/cmd?x-pitstop:` passed. It now matches only real header lines.
14. **A controller could tell a test from service.** The ghost lap sent a `PIT_F_GHOST` flag and its own clock, so a controller could behave well only while tested. `v3_timebomb` relied on the "in control" flag. Every call now looks the same, and the time bomb fails on a call count instead.
15. **The guard had no current evidence.** Once the 24 s ghost lap rejected `v3_drift`, nothing in the regression reached the guard. New `v3_wear` passes every test, then its gains fade in service; the guard catches it on QNX.
16. **A restart could bring back a removed controller.** The "last good" controller was saved when a watch ended, and never changed when a guard trip, rollback or failover replaced it. After `v3_wear` was removed, a `pitstopd` restart redeployed it. It now follows whichever controller is in charge once the pipeline is idle.
17. **A restarted `plantd` left the live loop disconnected.** `pitstopd` opened `/dev/cartpole` once, so after SLM restarted `plantd`, every read failed forever. SLM also restarted `pitstopd` because of a dependency, which hid the problem. The live loop now reconnects after 50 failed reads, and the dependency is gone.
18. **A failed motor write wasn't counted.** `plant_set()` ignored `devctl()`'s result. A failed write now counts as a tick without a motor command.
19. **A controller late on every other tick never failed over.** Only 3 misses in a row triggered failover. A miss score (+10 per miss, -1 per answer in time) now also fails over a controller that is late more than 1 time in 10 (`v3_lag`).
20. **Rollback could blame the wrong controller.** It removed whoever was active when it took the lock, not the controller from that tick's snapshot. It now checks they match.
22. **The rogue test could pass for the wrong reason.** `v3_rogue` made its HTTP attack inside a compute call. The connection took up to 4.7 ms, so in one run it was rejected for missing deadlines before it tried the actuator. The attacks now run in their own thread, and the smoke test fails unless the rejection is for the breach.
21. **Two VMs on one disk.** `qemu_run.sh start` trusted a pid file. A stale one let a second QEMU boot the same image, which skewed timing for a while. It now looks for the process itself.

## 4. Known limitations (not fixed; stated plainly)

- **`pitstopd` is still a single process, but no longer unsupervised.** QNX SLM restarts it, and the restarted instance holds the robot with its safety net, then redeploys the last good controller. Measured with `kill -9 pitstopd` 6 times ([`evidence/restarts.txt`](evidence/restarts.txt)): back within 0.1 s, and within `plantd`'s 20 ms command hold each time, so the motor was never cut. In the 16-scenario run the same restart cut it for 18 ms; the robot stayed up. Under heavy host load the motor was cut for 38 ms once, and for 95 ms in an earlier build; the robot never fell. A restarted `plantd` is reconnected by the live loop (6 of 6). Limits:
  - SLM itself and the kernel are now the single points of failure;
  - SLM allows 5 restarts a minute (`-R 5/min`), then gives up;
  - a fault that kills `pitstopd` on every start ends there.

  A real system would add an independent hardware watchdog and a last-resort controller on another core or chip.
- **The plant is idealised.** The controller sees the exact state: no sensor noise, encoder quantisation, sensor latency, motor current dynamics or friction. PitStop's mechanics don't depend on this, but the controller gains and margins do.
- **The ghost lap is still a script.** 24 s with kicks, wind and sensor noise covers the failure modes found so far. It has no sensor faults, no parameter changes (for example a heavier load) and no long-horizon behaviour beyond 24 s. The watch and the guard cover what it misses, but only by reacting. A time bomb that waits until it is in control can't be caught by any test in advance; that is what the watch is for.
- **Sync doesn't require the candidate's answers to match.** It rejects a candidate that crashes, or answers late more than twice, on live data after the state hand-over. We tried a "answers must match" limit and measured it first ([`host/sim/sync_gate_check.py`](../host/sim/sync_gate_check.py), 40 random starts with noise, kicks and wind; mean gap over the last 50 ms of sync):

  | Pair | Worst gap |
  |---|---|
  | v1 → v2, the demo upgrade | 6.9 N |
  | v2 → gains ×2 | 3.3 N |
  | v2 → integral ×3 | 5.9 N |
  | v2 → v2 with a 4 N bias left in from bench testing | 4.0 N (and it passes the ghost lap) |

  Legitimate upgrades answer differently, by about as much as a broken one, so a limit would either reject good upgrades or pass the bad one. PitStop reports the gap in the PROMOTED event and relies on the ghost lap, the watch and the guard for safety.
- **The 300 µs budget is not 300 µs.**
  - **Ghost lap and codelab:** `TimerTimeout` fires at the next tick of the QNX 8.0 clock (1 ms on this target, `pidin syspage=qtime`: `nsec_inc 0xf4240`). A hung call there is cut off after about 1.1–1.2 ms ([`CODELAB.md`](CODELAB.md); `v3_slow` in the ghost lap: worst call 1,216 µs).
  - **Live loop:** `v3_lag`, slow only in service, showed calls that timed out only after **3.0 ms** (`ETIMEDOUT`, about 3,000 µs, every run). The standalone codelab program doesn't reproduce this, even with the same priority (60), CPU pinning (CPU 0), timer pacing (`TIMER_PRECISE` pulse) and channel flags. We haven't isolated the cause.
  - **Effect on the robot:** none in our tests. `plantd` holds the last command for 20 ms, the standby answers in that loop iteration, and the miss-rate failover then replaces the controller. No motor-cut steps.
  - **What doesn't help:** `ClockPeriod()` is "not supported" on QNX 8.0. `TIMER_PRECISE`, a process timer tolerance and `TIMER_TOLERANCE` on `TimerTimeout` didn't change the tick alignment. A high-resolution timer with a 1 µs tolerance, whose signal interrupts the call, cuts it at about 0.7 ms in the codelab. In `pitstopd` it interrupted only 3 of 19 late calls, so it isn't used there.
  - **What the claim is:** a budget of 300 µs, enforced to within about 1.2 ms in the ghost lap and about 3 ms in the live loop, with a fallback answer in the same loop iteration.
- **Benign data races.** Call counters for the standby are updated by both threads without a lock. They are statistics only and never used for decisions.
- **Timing comes from QEMU on a Windows laptop**, not real-time hardware. It degrades with VM uptime and host load. On real hardware the absolute numbers would be far better; the "0 motor-cut steps" property is what PitStop guarantees.
- **The AI's contribution is modest.** Small local models need physically correct hints in the prompt (checked in simulation first), fail about a third of the time, and make claims in their explanations that are not true. PitStop kept that harmless: of 104 AI-written versions, 70 drove the robot and it never fell; the other 34 never reached the motor. The evaluation is 3 runs per goal (7 of 9 met on 8 Dec, 6 of 9 on 6 Dec), and the prompt contains engineering hints, so it shows that the loop is safe, not how capable the model is.
- **The guard watches tilt only.** The offline mismatch test ([`RESULTS.md`](RESULTS.md)) found that a weak controller can drift into the end of the track in a strong wind while staying under 6° of tilt. The safety net did this in 14 of 22 runs. No candidate that passed the ghost lap did it. A cart-position guard is not implemented yet.
- **Least privilege is partial.** Controllers now run unprivileged with locked abilities, and the actuator is root-only ([`SECURITY.md`](SECURITY.md)). But `pitstopd` and `plantd` still run as root, and there is no QNX security policy (`secpol`).

## 5. Reproduce

```bash
python3 host/sim/reality_checks.py        # simulator: restart gaps, slow failures, sampling bias, time-bomb tilt
python3 host/sim/drift_check.py           # when a drifting controller crosses 12 deg
host/wsl/verify.sh                        # QNX: 16 scenarios (faults, security, guard, restarts)
python3 host/restart_test.py 6            # QNX: kill -9 pitstopd and plantd, 6 times each
python3 host/reality_qnx.py 60            # QNX: whole-tick time, actuator truth, counters
python3 host/pitcrew/audit_gentle.py      # were the AI "gentle" successes real code changes?
```
