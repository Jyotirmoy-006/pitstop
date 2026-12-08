# PitStop: analysis of the working logic, and reality checks

Audit of 6 Dec 2026. Every claim PitStop makes was checked three ways:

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
3. **Sync.** The old version exports its internal state and the new one imports it. Then it runs on live sensor data for 200 ms, not in control.
4. **Promote.** The pointers are swapped; the previous version becomes the warm standby.
5. **Watch.** For 5 s, leaving ±6° rolls back.

## 2. Claims against evidence

| Claim | Status | Evidence |
|---|---|---|
| A swap leaves **0 ticks without control** | ✅ true, now also checked from the actuator's side | `pitstopd` counts ticks where nobody produced a force: always 0. New: `plantd` counts physics steps on a command at least 2 ms old, and steps with the motor cut. Fresh VM, 60 s: **0 skipped, 0 cut**. Full 10-scenario run: **5 skipped (0.01%), 0 cut**. Before rebooting a 3 h old VM: 14–29 skipped (up to 0.07%), 0 cut |
| The candidate can't disturb the live loop | ✅ | Priority 60 vs 30 for the same binary, in `pidin`. Late answers during ghost laps: 0 |
| Sign-flip / crash / slow releases are rejected before touching the robot | ✅ | 10/10 regression run on QNX |
| Time bomb is "rolled back in the same tick" | ⚠️ **corrected** | Rollback happens in the tick that detects 6°. The bad push starts about **70 ms earlier**, and the pole peaks at about **13°** (simulator 13.0°, QNX 12.6°). It never fell in 20 simulated runs or on QNX |
| `kill -9` → the standby takes over in the same tick | ✅ | `MsgSend` to a dead process fails immediately; the standby answers in the same tick |
| Naive restart **drops the robot** | ⚠️ **corrected** | Depends on the start-up time. Simulator, 20 runs per gap: 0 falls up to 800 ms; 15/20 falls at 1.5 s. Peak tilt: 3° at 500 ms, 12–27° at 800 ms. On QNX at 1.5 s: **2 falls in the last 4 runs**. True statement: "with a 1.5 s start-up the robot usually falls, and always leaves any safe envelope" |
| The ghost lap is a sufficient safety gate | ❌ **was false; fixed twice** | A controller with too much integral action (Ki 2–8) passed the old 3 s ghost lap *and* the 5 s watch, then swung to 44° (simulator). **Fix 1:** a permanent 12° guard, which caught `v3_drift` on QNX 0.7–2.2 s after its watch ended. **Fix 2:** the ghost lap is now 24 s of twin time at 4× speed, with wind, a harder kick and a growth check (`host/sim/ghost_scenario.py` checks it against 9 controllers). On QNX `v3_drift` is now **rejected before it ever drives** (twin tipped to 12° at 4.7 s). Good versions pass with 0 late answers out of 24,000 calls. The guard stays as the backstop |
| AI "gentler" goal measured correctly | ⚠️ **was biased; fixed** | The peak force was read from 30 Hz telemetry, under-reading the 1 kHz peak by 9% on average (20% worst) against a 20% threshold. **Fix:** `pitstopd` publishes the true 1 kHz peak (`fpk`). Audit of past successes: the two in the evaluation (ai v60, v61) really lowered the rate gain to about 0.7×. A development-era "success" (ai v18) only changed the integral gain and was not real |
| Sandbox keeps model code inside the function | ❌ **was incomplete; fixed** | `return 0; } float g; {` had balanced braces and was accepted. It failed later in `qcc`, so nothing ran. **Fix:** brace depth may never drop below zero. Tests added for two escape attempts |
| Controller round trip p99 16–28 µs | ⚠️ **depends on VM uptime** | Fresh VM: 40 µs p99, 278 µs max. After about 3 h of uptime: 316 µs p99, and the whole tick p99 reached 916 µs. **A VM reboot restores it.** The cause (QEMU, KVM under WSL, or the guest) is not isolated |
| The loop meets its 1 ms deadline | ✅ on a fresh VM, now measured | New metric: the whole tick from timer wake to motor written. Fresh VM: **p99 104 µs, max 426 µs** |

## 3. Bugs found and fixed during this audit

1. **Guard blamed the rescuer.** The first version of the 12° guard fired on the very next tick after a rollback, because the pole was still tilting to 13° while v2 recovered it. It then removed v2 too, leaving only the safety net. **Fix:** a 2 s grace period after any change of controller. Found by the regression run, then re-verified at 10/10.
2. **"Host stalls" was inflated.** One 5 ms pause produces about 5 ticks off schedule, because of the catch-up burst. It is now labelled "ticks >0.5 ms off schedule".
3. **Latency histogram saturated at 400 µs**, which hid how bad a long-running VM was. It now runs up to 1 ms.
4. **The sandbox** allowed the function-scope escape described above.
5. **The "gentle" goal** used under-sampled peaks.
6. **Actuator counts were attributed to the wrong mode.** The stale and motor-cut steps that `plantd` reports since the previous tick were credited to the safety mode of the current tick. Steps from a naive restart (safety net off) could be counted against PitStop if the net was switched back on in between. They are now attributed to the previous tick's mode.
7. **A fallen rod stopped at a fixed 90°**, lying inside the rail. It now comes to rest where the cell geometry puts it: on the rail tray (about 110°) or on the top corner of an end-stop post (`cp_rest_angle` in `qnx/common/cartpole_model.h`). Upright, these limits are all beyond 90°, so the balancing dynamics are unchanged.
8. **The guard fired on a robot that had already fallen.** After a naive restart (the baseline the regression uses to show what PitStop prevents), the rod lay on the tray and the 12° guard kept reporting a trip, which mixed the baseline's result with guard events. The guard now skips a fallen robot (`!st.fallen` in `qnx/pitstopd/pitstopd.c`): once the rod is down there is nothing left to guard, and the fall itself is already reported.

## 4. Known limitations (not fixed; stated plainly)

- **`pitstopd` is a single point of failure.** If it crashes, `plantd` cuts the motor after 20 ms and the robot falls. An inverted pendulum has no safe stop. A real system needs an independent hardware watchdog and an independent last-resort controller, ideally on another core or chip.
- **The plant is idealised.** The controller sees the exact state: no sensor noise, encoder quantisation, sensor latency, motor current dynamics or friction. PitStop's mechanics don't depend on this, but the controller gains and margins do.
- **The ghost lap is still a script.** 24 s with kicks, wind and sensor noise covers the failure modes found so far. It has no sensor faults, no parameter changes (for example a heavier load) and no long-horizon behaviour beyond 24 s. The watch and the guard cover what it misses, but only by reacting. A time bomb that waits until it is in control can't be caught by any test in advance; that is what the watch is for.
- **The sync step doesn't judge the candidate.** Its mean difference from the current controller is recorded but not used to accept or reject.
- **Benign data races.** Call counters for the standby are updated by both threads without a lock. They are statistics only and never used for decisions.
- **Timing comes from QEMU on a Windows laptop**, not real-time hardware. It degrades with VM uptime and host load. On real hardware the absolute numbers would be far better; the "0 motor-cut steps" property is what PitStop guarantees.
- **The AI's contribution is modest.** Small local models need physically correct hints in the prompt (checked in simulation first), fail about a third of the time, and make claims in their explanations that are not true. PitStop's value is that this is harmless: across 74 AI-written versions, the robot never fell.
- **Controllers run as root on the target.** A QNX security policy (`secpol`) would remove that.

## 5. Reproduce

```bash
python3 host/sim/reality_checks.py        # simulator: restart gaps, slow failures, sampling bias, time-bomb tilt
python3 host/sim/drift_check.py           # when a drifting controller crosses 12 deg
host/wsl/verify.sh                        # QNX: 10 scenarios incl. v3_drift and actuator truth
python3 host/reality_qnx.py 60            # QNX: whole-tick time, actuator truth, counters
python3 host/pitcrew/audit_gentle.py      # were the AI "gentle" successes real code changes?
```
