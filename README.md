# PitStop

**Change the controller of a running 1 kHz robot between two control ticks, without the motor cutting out, even when an AI wrote the new one.** Built on QNX OS 8.0.

![PitStop dashboard during an AI pit crew run](docs/img/dashboard_ai.png)

- **See it in 1 minute, no install:** <https://pitstop-iota-sepia.vercel.app>. It has the 3-minute video and a **replay of the real dashboard**, fed with telemetry recorded from the QNX target; its buttons are disabled.
- **Codelab:** [call an untrusted process from a 1 kHz loop on QNX 8.0, with a time budget](docs/CODELAB.md). It covers message passing, priority inheritance, `_NTO_CHF_UNBLOCK`, the clock tick and high-resolution timers, all measured on QNX. The code is in [`codelab/`](codelab/), and it's also on the site: <https://pitstop-iota-sepia.vercel.app/codelab>.

> **Where the QNX parts are, and the evidence for each.** Everything that runs on QNX is in [`qnx/`](qnx/). The raw output is in [`docs/evidence/`](docs/evidence/).
>
> | What | Code | Evidence |
> |---|---|---|
> | 1 kHz live loop: timer pulses, CPU pinning, `MsgSend` with `TimerTimeout` per call | [`pitstopd.c`](qnx/pitstopd/pitstopd.c) `live_thread()`, `ctl_call()`; [`rtutil.h`](qnx/common/rtutil.h) | [`timing.txt`](docs/evidence/timing.txt), [`whole_tick.txt`](docs/evidence/whole_tick.txt) |
> | Priority inheritance through message passing: the same binary at prio 60 and 30 | `ctl_call()`; controllers in [`libpitctl/pitctl.c`](qnx/libpitctl/pitctl.c) | [`dev_pitstop.txt`](docs/evidence/dev_pitstop.txt) (`pidin`) |
> | Resource managers `/dev/cartpole` and `/dev/pitstop` | [`plantd.c`](qnx/plantd/plantd.c), `pitstopd.c` `io_write()` | [`smoke_test.txt`](docs/evidence/smoke_test.txt) |
> | Least privilege: controllers spawned unprivileged (`posix_spawnattr_setcred`), abilities locked (`procmgr_ability`), root-only actuator, caller credentials from `ConnectClientInfo` | `pitstopd.c` `spawn_prog()`, `operator_client()`, `handle_security()`; `pitctl.c` `drop_abilities()`; `plantd.c` `io_open()` | smoke test "v3 rogue"; [`SECURITY.md`](docs/SECURITY.md) |
> | QNX SLM restarts the supervisor and the robot's driver | [`pitstop-slm.xml`](qnx/scripts/pitstop-slm.xml); `pitstopd.c` `load_last_good()`, reconnect in `live_thread()` | [`restarts.txt`](docs/evidence/restarts.txt) |
> | The upgrade pipeline: ghost lap, sync, swap, watch, guard | `pitstopd.c` `shadow_thread()`, `live_thread()` | smoke test, [`pitstopd_events.log`](docs/evidence/pitstopd_events.log) |
>
> **What is real and what isn't:** QNX 8.0 really runs it, in QEMU on a laptop, and the robot is a physics simulation behind a resource manager. [`docs/ANALYSIS.md`](docs/ANALYSIS.md) audits every claim and lists what was wrong and fixed. [`docs/IMPACT.md`](docs/IMPACT.md) explains why it matters.

Robots, infusion pumps, factory lines and cars can't be switched off to install a software update. The usual "stop the old program, start the new one" leaves the motor without a controller. In this demo the new version needs 1.5 s to start, and the robot fell in 4 of the last 7 runs on QNX and in 15 of 20 simulated runs. It always left any safe envelope. A buggy update is usually found only once it is already in control.

PitStop is an upgrade system for a 1 kHz control loop on QNX. A balancing robot (cart and inverted pole, simulated) keeps running while you deploy a new controller. PitStop then:

1. **Starts it next to the old one.** The old version stays in control during start-up.
2. **Runs a ghost lap.** The new version drives a *digital twin* of the robot, forked from the real robot's current state, through 24 s of scripted test:
   - kicks both ways;
   - an 8 s side wind;
   - a harder kick;
   - a quiet settle that checks for growing oscillation.

   It sees the twin through noisy sensors. The twin is a simulation, so PitStop runs it at 4× real time on spare CPUs: about 6 s on the wall clock, without disturbing the live loop. Every call carries the same fields as a live call, so a candidate can't simply check a flag to behave well only in the test. It could still notice timing and disturbance differences ([`SECURITY.md`](docs/SECURITY.md)).
3. **Syncs.** The old version hands over its internal state, and the new one runs on live sensor data for 200 ms. It is rejected if it crashes or is late more than twice. Its answers don't have to match the old version's: a better controller answers differently by design, by several newtons (see [`host/sim/sync_gate_check.py`](host/sim/sync_gate_check.py)). So PitStop reports the gap instead of gating on it.
4. **Swaps at a tick boundary.** No tick goes without a motor command during the swap.
5. **Watches for 5 s.** If the robot leaves its ±6° envelope, PitStop rolls back in the same tick to the previous version, which it kept running as a warm standby. The pole still peaks at about 13° after a full-force bad push, but the robot recovers.
6. **Guards while in charge.** After the watch, a 12° hard limit stays on for as long as the controller is in charge. It pauses for 2 s after any change of controller, so a controller isn't blamed for a tilt it inherited. A controller that degrades slowly is replaced in the tick it crosses the limit. `v3_wear`, which passes every test and then fades, is caught this way on QNX.

If `pitstopd` itself dies, **QNX SLM restarts it**. The new instance holds the robot with its safety net and redeploys the last good controller. If the robot's driver `plantd` dies, SLM restarts it and the live loop reconnects.

## The AI pit crew

You type a goal in plain words, for example "keep the cart at the centre even when a side wind pushes it". A **local language model** writes a new controller for the live robot. It's Qwen2.5-Coder through Ollama, on the laptop's GPU, and nothing leaves the machine. PitStop decides whether the controller may drive:

```
goal ─► model writes C ─► sandbox ─► qcc for QNX ─► ghost lap ─► swap ─► 5 s watch ─► goal measured on the live robot
                ▲                                                                                  │
                └─────────────── the reason for any failure is fed back (up to 3 attempts) ───────┘
```

- **Sandbox (host).** The model writes only the body of one function. It must be straight-line C: no loops (so execution time is bounded), no pointers, no I/O, and no calls except a short list of math functions. See [`host/pitcrew/sandbox.py`](host/pitcrew/sandbox.py).
- **QNX.** The code runs as its own unprivileged process, with a time budget per call, through the full pipeline. It can't touch the robot until it passes.
- **Measured goals.** "Hold the centre", "gentler on the motor" and "recover faster from kicks" are measured on the live robot before and after, with the same test each time. The model's own explanation is shown but never trusted.
- **Model ladder.** Attempts 1–2 use the fast 3B model (about 3 s per answer). The last attempt escalates to the 7B model (about 80 s).

**Measured on QNX** ([`docs/RESULTS.md`](docs/RESULTS.md), [`ai_eval.txt`](docs/evidence/ai_eval.txt)):
- **Goals:** from a fresh robot, the pit crew met the goal in **7 of 9 runs**. That's 3 runs per goal, so it shows the loop works safely; it isn't a success rate.
- **Example:** the cart went from **0.99 m to 0.03 m** off centre in a 1 N wind, on the first attempt.
- **All 104 AI-written versions** (one row each in [`ai_versions.csv`](docs/evidence/ai_versions.csv)):

  | Outcome | Versions |
  |---|---|
  | Blocked by the sandbox (one tried to write a log file from the 1 kHz loop) | 2 |
  | Rejected on QNX, mostly in the ghost lap | 8 |
  | Identical to the controller in charge | 24 |
  | Safe, but missed the goal | 42 |
  | Met the goal | 28 |

- **Safety:** 70 of the 104 drove the robot (the 42 + 28 rows); the robot fell **0 times** while they were measured. The other 34 never reached the motor. These are development runs with repeated prompts and similar code, so they are not independent trials.

Small local models are unreliable: a third of these outputs were blocked, rejected or unchanged, and most of the ones that ran missed their goal. PitStop kept the rejected ones off the motor.

## Why QNX

The design relies on QNX behaviour that a typical Linux stack doesn't give you:

| Mechanism | Where it's used |
|---|---|
| **Synchronous message passing** (`MsgSend`/`MsgReceive`/`MsgReply`). Each controller is its own process, called once per tick, with a **`TimerTimeout`** budget of 300 µs. QNX 8.0 enforces it at the 1 ms clock tick, not exactly: about 1.2 ms in the ghost lap and the codelab, and up to 3 ms in the live loop in our tests (see the limitation in [`ANALYSIS.md`](docs/ANALYSIS.md)). Either way, the standby or the safety net answers in the same loop iteration | `qnx/pitstopd/pitstopd.c: ctl_call()` |
| **Client-driven priority.** The same controller binary runs at **priority 60** when the live thread calls it and at **30** when the shadow thread calls it, as `pidin` shows. A candidate on probation can't delay the live loop | `pitstopd.c: live_thread()`, `shadow_thread()` |
| Channels created **without `_NTO_CHF_UNBLOCK`**, so a timeout releases the caller even while the controller is still computing ([codelab](docs/CODELAB.md): with the flag, a 300 µs budget turned into a 3.1 ms stall) | `qnx/libpitctl/pitctl.c` |
| **Resource managers.** The robot is `/dev/cartpole` (`devctl` API, plus `cat`/`echo`). The upgrade manager is `/dev/pitstop` (`echo deploy balance_v2 > /dev/pitstop`) | `qnx/plantd/plantd.c`, `pitstopd.c` |
| **Process isolation and kernel-verified identity.** A controller can only register itself, and only if `pitstopd` spawned it (`ctp->info.pid`) | `pitstopd.c: handle_register()` |
| **Least privilege, enforced by QNX.** `pitstopd` spawns every controller with its own unprivileged uid (`posix_spawnattr_setcred`). Each controller denies and locks its process-manager abilities (`procmgr_ability`). The actuator is root-only, so a controller that tries to drive the motor itself is refused by the kernel's permission check; `plantd` reports it and PitStop rejects it. Commands are accepted by caller credentials (`ConnectClientInfo`) | `pitstopd.c: spawn_prog(), operator_client(), handle_security()`, `pitctl.c: drop_abilities()`, `plantd.c: io_open()` |
| **SLM (System Launch and Monitor)** starts `plantd`, `pitstopd` and `telemd` and restarts any that dies | `qnx/scripts/pitstop-slm.xml`, `pitstopd.c: load_last_good()` |
| **Timer pulses** for the 1 kHz loops, **`ThreadCtl` run masks** to keep the live loop on CPU 0, explicit **priority-inheritance mutexes**, **`mlockall`**, **`slog2`** event logging, **POSIX shared memory** with seqlocks for telemetry | `qnx/common/rtutil.h`, `pitstopd.c`, `qnx/telemd/telemd.c` |

## Results on QNX 8.0 (QEMU x86_64, KVM, fresh VM, 8 Dec 2026)

| | |
|---|---|
| End-to-end test ([`host/smoke_test.py`](host/smoke_test.py)): 14 upgrade, fault, security and recovery scenarios plus 2 checks | **16/16 pass** ([`smoke_test.txt`](docs/evidence/smoke_test.txt)) |
| Bad releases | sign-flip, crash, slow and drift **rejected in the ghost lap**; time bomb **rolled back** by the watch; wear **caught by the guard**; lag **failed over** on its miss rate |
| A controller that goes around PitStop (`v3_rogue`) | its HTTP command is **refused by telemd**, its open of the actuator is **refused by QNX**, and it is **rejected** |
| Actuator's own count (`plantd`) while PitStop was in charge | **0 steps with the motor cut** in every run. Skipped updates (last command held): 0 in 60 s of steady control, 157 over the whole 16-scenario run |
| `kill -9` on `pitstopd`, 6 times | **SLM restarted it** within 0.1 s; motor cut for 0 ms each time; no falls. In the 16-scenario run: 18 ms of cut, robot stayed up ([`restarts.txt`](docs/evidence/restarts.txt)) |
| `kill -9` on `plantd`, 6 times | SLM restarted it; the live loop reconnected within 0.1 s; no falls |
| Whole tick, timer wake → motor written, 60 s ([`whole_tick.txt`](docs/evidence/whole_tick.txt)) | p99 **134 µs**, max 701 µs (deadline 1 ms); 88–134 µs p99 across runs. This doesn't include how late the tick started: see timer jitter |
| Timer jitter, abs(period − 1 ms), p50 / p99 | 30 / 245 µs idle, 25 / 235 µs under a CPU storm on every core |
| Timer jitter, worst single period | 1.5 ms idle and 8.5 ms under the storm. Across runs: 1.2–23 ms. This is QEMU on a laptop, not real-time hardware: see the caveats in [`docs/RESULTS.md`](docs/RESULTS.md) |
| Controller round trip (`MsgSend` → `MsgReply`), p99 | **52 µs** idle, **38 µs** under the storm |
| AI pit crew | goal met in **7/9** runs; 104 AI-written versions, 70 of them drove the robot, **0 falls** |
| Twin ≠ plant, offline ([`mismatch.txt`](docs/evidence/mismatch.txt)): 11 mismatched plants, unseen disturbances | candidates that passed the ghost lap: **0 of 110 runs failed**; dangerous ones: failed every run. Gap found: the guard watches tilt, not cart position ([`RESULTS.md`](docs/RESULTS.md)) |

## Build and run

- **QNX version:** QNX SDP 8.0 (QNX Everywhere, non-commercial licence)
- **Target:** QNX OS 8.0, x86_64, in QEMU 8.2 with KVM, on Ubuntu 24.04 under WSL2 on Windows 11. `make ARCH=aarch64le` builds for Raspberry Pi 4/5 (not tested on hardware).
- **Toolchain:** `qcc` (GCC 12.2) from SDP 8.0, plus `mkqnximage`
- **AI pit crew (optional):** Ollama with `qwen2.5-coder:3b` and `qwen2.5-coder:7b`, Python 3 standard library only

Full steps are in [`docs/SETUP.md`](docs/SETUP.md). The short version, inside WSL Ubuntu:

```bash
host/wsl/pitstop.sh all        # qcc build, mkqnximage, boot QEMU, deploy under SLM, start the AI pit crew if Ollama is there
# open http://localhost:8080 in Windows (http://localhost:8080/?cell shows only the robot cell, full window)
python3 host/smoke_test.py     # 16 scenarios against the QNX target, about 5 minutes
host/wsl/evidence.sh           # regenerate docs/evidence/
host/pitcrew/evaluate.sh 3     # repeatable AI evaluation -> docs/evidence/ai_eval.txt
```

From a QNX shell (`host/wsl/pitstop.sh ssh`):

```sh
cat /dev/pitstop                         # status
echo deploy balance_v2 > /dev/pitstop    # upgrade the running robot
echo kick 0.8 > /dev/cartpole            # push it
```

## Writing your own hot-swappable controller

```c
#include "libpitctl/pitctl.h"
static float compute(const pit_compute_msg_t *m, void *u) {
    return 30.0f * m->s.th + 8.0f * m->s.thd;      /* force in newtons */
}
static const pitctl_ops_t ops = { .name = "mine", .version = "0.1", .compute = compute };
int main(int argc, char **argv) { return pitctl_main(argc, argv, &ops); }
```

```bash
source ~/qnx800/qnxsdp-env.sh
qcc -Vgcc_ntox86_64 -O2 -o mine mine.c qnx/libpitctl/pitctl.c -Iqnx -lm
scp -P 2222 mine root@127.0.0.1:/data/pitstop/bin/ && host/wsl/pitstop.sh ssh 'echo deploy mine > /dev/pitstop'
```

Optional `export_state`/`import_state` hooks hand internal state, for example an integrator, from one version to the next.

## Repository layout

```
qnx/                     everything that runs on QNX 8.0
  plantd/                simulated robot hardware: resource manager /dev/cartpole, 1 kHz physics
  pitstopd/              live loop, upgrade pipeline, ghost twin, rollback: resource manager /dev/pitstop
  telemd/                low-priority web server: dashboard, live telemetry, AI pit crew mailbox
  libpitctl/             controller SDK: a hot-swappable controller in ~20 lines
  controllers/           balance_v1, balance_v2, eight faulty v3 releases, template for AI-written ones
  tools/hog.c            CPU storm generator
  common/                physics model shared by plant and ghost twin, protocol, telemetry layout
  scripts/               start.sh, pitstop-slm.xml (QNX SLM), and inspect/ghostlog/conns debug helpers
  Makefile               qcc build (x86_64 or aarch64le)
web/index.html           dashboard, served by telemd; the robot cell is drawn to scale (1 m on screen = 1 m in the physics)
codelab/                 the codelab's server and client, run_all.sh, measured output
host/pitcrew/            AI pit crew: prompt, sandbox, qcc, deploy, goal checks, tests, evaluation
host/sim/                offline controller design and validation (numpy): gains, scenarios, AI notes
host/wsl/                setup, build, image, boot, deploy, benchmark and evidence scripts
host/smoke_test.py       16-scenario end-to-end test through the dashboard API
host/restart_test.py     kill -9 on pitstopd and plantd, repeated
host/replay/             records the telemetry that the site's dashboard replay plays back
host/mock/               UI mock for dashboard development only (not QNX, never used as evidence)
site/                    the project page (Vercel): landing page, dashboard replay, codelab
docs/                    results, evidence, analysis, impact, security, codelab, setup, Devpost text, plan
```

## Security notes

The full model, and what isn't done, is in [`docs/SECURITY.md`](docs/SECURITY.md). In short:

- **Controllers run unprivileged**, each with its own uid, with their process-manager abilities denied and locked. Only root (`pitstopd`) may open the actuator. A controller that tries is refused by QNX and rejected.
- **The dashboard refuses commands from processes on the target**, so a controller can't send `safety off` over HTTP. `telemd` drops root after binding its port. Commands need an `X-PitStop` header, which blocks cross-site requests from other pages in the same browser. Fault injection (kill, naive restart, CPU storm) is accepted only in demo mode (`telemd -d`).
- **The dashboard API has no login.** QEMU forwards its ports on **127.0.0.1 only**, so it is reachable from this laptop but not from the network.
- **The sandbox is a static allow-list for a small subset of C.** It doesn't prove correctness: a body can still compute a bad force. That case is what the ghost lap, the budget, the watch and the guard are for.
- **Not done:** a QNX security policy (`secpol`); `pitstopd` still runs as root; deployed binaries are not signed.

## How PitStop differs from related work

- **Crash-restart supervisors** restart a component *after* it fails.
- **Shadow testing** runs an update without ever giving it control.
- **"AI proposes, a supervisor filters" robots** check each command an AI sends.
- **PitStop** upgrades the controller *itself* while it is in control: a ghost lap on a twin, a state hand-off, a swap between two ticks, rollback and a guard. That is what makes it safe to let an AI write the controller.

The building blocks have research roots: the Simplex architecture, live update in Erlang and MINIX 3, canary releases. PitStop's contribution is combining them inside a 1 kHz loop on QNX, with QNX's own mechanisms doing the isolation, scheduling and recovery.

## License

MIT. See [LICENSE](LICENSE).
