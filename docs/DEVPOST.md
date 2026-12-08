# Devpost submission (copy into the form)

**Project name:** PitStop

**Tagline (short description):** Change the controller of a running 1 kHz robot between two control ticks, on QNX 8.0: ghost lap on a digital twin, swap, rollback, guard. Even when an AI wrote it.

**Category:** Robotics & Medical. Also entering: Best Use of QNX-specific Technologies, and Best Codelab/Tutorial (the codelab is linked below).

**Links**
- Code: https://github.com/Jyotirmoy-006/pitstop
- Project page, video and a dashboard replay of a QNX recording: https://pitstop-iota-sepia.vercel.app
- Codelab: https://pitstop-iota-sepia.vercel.app/codelab (source: `docs/CODELAB.md`)
- Video: upload `pitstop_demo.mp4` (2:59) to YouTube and paste the link

---

## Inspiration

Machines that need active control can't be switched off to update: a balancing robot, an infusion pump, a production line. The usual "stop the old program, start the new one" leaves the motor with nobody in charge. On our test robot, a 1.5 s restart made it fall in 4 of the last 7 runs on QNX, and in 15 of 20 simulated runs. And a buggy update is usually found once it's already in control. Regulators ask for updates under a controlled, documented process: UN R156 for vehicles, and the FDA's December 2024 guidance on predetermined change control plans for AI-enabled devices. And now people want language models to write controllers. We wanted an update path that a real-time OS can make safe.

## What it does

PitStop is an upgrade system for a 1 kHz control loop on QNX 8.0. A balancing robot (a cart-pole physics model behind a QNX resource manager) keeps running while you deploy a new controller. Every update goes through the same gates:

1. **Ghost lap.** The new version drives a digital twin, forked from the robot's current state, through 24 s of kicks, side wind and sensor noise. It runs at 4× speed on spare CPUs. Test calls carry the same fields as live ones, so no flag tells the candidate it is being tested (timing could still give it away).
2. **Sync.** It takes over the old version's internal state and runs on live data for 200 ms. More than 2 late answers, or a crash, and it's rejected.
3. **Swap.** Between two ticks of the 1 kHz loop. No tick goes without a motor command during the swap.
4. **Watch.** For 5 s, leaving ±6° rolls back, in the same tick, to the previous version, which is kept warm as a standby.
5. **Guard.** After the watch, a 12° hard limit catches a controller that degrades slowly in service. A controller that is late too often fails over to the standby.

On top of that:
- **The AI pit crew.** You type a goal in plain words, a local model (Qwen2.5-Coder via Ollama) writes a controller, a sandbox checks it, and the goal is measured on the live robot.
- **Least privilege.** Controllers run unprivileged. A release that tries to drive the motor itself is refused by QNX, and one that tries to command the robot through the dashboard is refused by `telemd`.
- **Self-recovery.** If PitStop itself is killed, QNX SLM restarts it, its safety net catches the robot, and it redeploys the last good controller. If the robot's driver is killed, SLM restarts it and the live loop reconnects.

## How we built it

Everything that runs on QNX is C, built with `qcc` from SDP 8.0, on QNX OS 8.0 x86_64 in QEMU/KVM under WSL2 on a Windows laptop, with no extra hardware. The processes:
- `plantd`: the robot, resource manager `/dev/cartpole`, 1 kHz physics at priority 63;
- `pitstopd`: the live loop at priority 60 on CPU 0, the upgrade pipeline at priority 30 on CPUs 1–2, resource manager `/dev/pitstop`;
- one process per controller;
- `telemd`: the dashboard over HTTP, unprivileged.

The AI pit crew, the evaluation and the simulation checks are Python on the host.

**Where the QNX-specific parts are (for verification):**

| QNX mechanism | Code | Evidence |
|---|---|---|
| `MsgSend`/`MsgReceive`/`MsgReply` with `TimerTimeout` per controller call; channels without `_NTO_CHF_UNBLOCK` | `qnx/pitstopd/pitstopd.c: ctl_call()`, `qnx/libpitctl/pitctl.c` | `docs/evidence/timing.txt`, codelab |
| Client-driven priority: the same controller binary at priority 30 on probation and 60 in charge | `pitstopd.c: live_thread(), shadow_thread()` | `docs/evidence/dev_pitstop.txt` (`pidin`) |
| Resource managers with `devctl`, `read`, `write` | `qnx/plantd/plantd.c`, `pitstopd.c: io_write()` | `docs/evidence/smoke_test.txt` |
| Least privilege: `posix_spawnattr_setcred` (own uid per controller), `procmgr_ability` (abilities denied and locked), root-only actuator, `ConnectClientInfo` for command authorisation | `pitstopd.c: spawn_prog(), operator_client(), handle_security()`, `pitctl.c: drop_abilities()`, `plantd.c: io_open()` | smoke test "v3 rogue", `docs/SECURITY.md` |
| SLM (System Launch and Monitor): restart on failure of the supervisor and the driver | `qnx/scripts/pitstop-slm.xml`, `pitstopd.c: load_last_good()` | `docs/evidence/restarts.txt` (6 + 6 runs) |
| Timer pulses, `ThreadCtl` run masks, explicit priority-inheritance mutexes, `mlockall`, `slog2` | `qnx/common/rtutil.h`, `pitstopd.c` | `docs/evidence/` |

## Challenges we ran into

- **Our own headline was wrong, and we fixed it.** We first claimed "without missing a 1 ms deadline". Our own timing logs showed stalls of up to 8 ms in QEMU on a laptop. The honest claim is about what the actuator sees: 0 motor-cut steps. `docs/ANALYSIS.md` records every claim we corrected.
- **The 300 µs budget isn't 300 µs.** On QNX 8.0, `TimerTimeout` fires at the next clock tick: about 1.2 ms in the ghost lap and the codelab, and up to 3 ms in the live loop in one test, where we haven't found the cause yet. `ClockPeriod()` is not supported. A high-resolution timer did cut the codelab's budget to 0.7 ms, but positional `struct itimerspec` initialisers had first disarmed it silently. We measured all of this, wrote it up as the codelab, and corrected the docs.
- **An independent review found real holes, and we fixed them.** A controller could post `safety off` to the dashboard over loopback. A restart could bring back a controller the guard had just removed. A restarted driver left the loop disconnected. Each has a scenario now.
- **A test that couldn't fail.** Our first "ticks without control" counter could hardly ever count anything, and a failed `devctl()` was never detected, because it returns an error number, not -1. We now lead with the robot's own count of motor-cut steps.
- **"Answers must match" is not a safety test.** In simulation, legitimate upgrades differ from the old controller by up to 6.9 N, about as much as a broken one. So sync reports the gap and doesn't gate on it.
- **SIGKILL couldn't stop a FIFO CPU hog.** Equal-priority FIFO spinners on every core never yield, so the kill never ran. The CPU-storm tool now uses round-robin with a watcher.

## Accomplishments that we're proud of

- **16 of 16** on QNX (14 scenarios plus 2 checks):
  - crash, slow, sign-flip, drift and rogue releases rejected;
  - a time bomb rolled back;
  - a slowly fading controller caught by the guard;
  - a lagging one failed over;
  - `kill -9` on a controller, on PitStop itself and on the robot's driver.
- **0 steps with the motor cut** while PitStop was in charge, counted by the robot's actuator, not by PitStop. When a tick was late, the actuator held the previous command (157 such steps in the run, 0.05%). The one exception is outside that scope: while PitStop itself was being restarted by SLM, the motor was cut for 18 ms (inside the actuator's 20 ms hold), and the robot stayed up.
- **Whole control tick, wake to motor written:** p99 88–134 µs across runs (134 µs, max 701 µs, in the latest), against the 1 ms deadline. Timer jitter p99 is 245 µs, and the worst single periods are set by host stalls in QEMU (we report them).
- **AI pit crew:** 7 of 9 goals met in the last evaluation (3 runs per goal, a small sample). Of 104 AI-written versions, 70 drove the robot and it fell **0 times**; the other 34 were blocked, rejected or unchanged.

## What we learned

- **What a microkernel buys you.** Isolation per process, priority that follows the request, kernel-checked identity, and services that can be restarted. Each of these maps to a safety property, and on QNX they come from the OS rather than from our code.
- **Timeouts are only as good as the server's channel flags and the clock.** `_NTO_CHF_UNBLOCK` turns a hard budget into a polite request, and QNX 8's tick-aligned timeouts make a 300 µs budget closer to 1 ms.
- **Measure before you claim.** Several of our first claims were wrong, and the measurements, not reviews, showed it.
- **Small language models are unreliable.** The value is in checking every output before it drives, and in a way back when a check misses something.

**Scope.** PitStop is a research prototype on a simulated robot in QEMU. The infusion pump and hospital examples describe where the problem exists; PitStop is not medical-device software and has no clinical validation.

## What's next

- **Real hardware:** Raspberry Pi 5 (`make ARCH=aarch64le` builds), a real motor and IMU.
- **Hardware sim-to-real.** Offline, on 11 plants that differ from the twin, no candidate that passed the ghost lap failed (0 of 110 runs), and the dangerous ones failed every time (`docs/RESULTS.md`). The same run found a gap: the guard watches tilt, not cart position. The weak safety net drifted into the end of the track in a strong wind. Next is a cart-position guard, then a real motor.
- **A high-resolution timer** for the call budget in the live loop, and the cause of its 3 ms worst case.
- **A QNX security policy (`secpol`)** in place of uids.
- **A side-by-side run on Linux PREEMPT_RT.**

## Built with

qnx-os-8.0 · qnx-sdp-8.0 · qcc · c · qemu · kvm · wsl2 · python · ollama · qwen2.5-coder · numpy · javascript · html5-canvas · vercel

## Testing instructions

Full steps are in `docs/SETUP.md`. You need a free QNX Everywhere licence, WSL2 with KVM, and about 30 minutes for the SDP install. Then, inside WSL:

```
host/wsl/pitstop.sh all          # build, image, boot QEMU, deploy
open http://localhost:8080       # dashboard
python3 host/smoke_test.py       # 16 scenarios against the QNX target
```

Without installing anything, the project page has the video and a replay of the real dashboard, fed with telemetry recorded from the QNX target.
