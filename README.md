# PitStop

**Change the controller of a running 1 kHz robot between two control ticks, without the motor ever cutting out, even when an AI wrote the new one.** Built on QNX OS 8.0.

![PitStop dashboard during an AI pit crew run](docs/img/dashboard_ai.png)

**Project page, 3-minute video and a dashboard replay you can open in a browser:** <https://pitstop-iota-sepia.vercel.app> (the replay is the real dashboard fed with telemetry recorded from the QNX target; its buttons are disabled). The site is built by [`site/build.py`](site/build.py).

**Codelab:** [call an untrusted process from a 1 kHz loop on QNX 8.0, with a time budget](docs/CODELAB.md) (message passing, priority inheritance, `_NTO_CHF_UNBLOCK` and the clock tick, all measured; code in [`codelab/`](codelab/)). Also on the site: <https://pitstop-iota-sepia.vercel.app/codelab>.

> **Verify in 5 minutes.** Everything that runs on QNX is in [`qnx/`](qnx/). The QNX-specific parts, and the evidence for each:
>
> | What | Code | Evidence |
> |---|---|---|
> | 1 kHz live loop: timer pulses, CPU pinning, bounded `MsgSend` with `TimerTimeout` | [`pitstopd.c`](qnx/pitstopd/pitstopd.c) `live_thread()`, `ctl_call()`; [`rtutil.h`](qnx/common/rtutil.h) | [`timing.txt`](docs/evidence/timing.txt) |
> | Priority inheritance through message passing (same binary at prio 60 and 30) | `ctl_call()`; controllers in [`libpitctl/pitctl.c`](qnx/libpitctl/pitctl.c) | [`dev_pitstop.txt`](docs/evidence/dev_pitstop.txt) (`pidin`) |
> | Resource managers `/dev/cartpole` and `/dev/pitstop` | [`plantd.c`](qnx/plantd/plantd.c), `pitstopd.c` `io_write()` | [`smoke_test.txt`](docs/evidence/smoke_test.txt) |
> | Least privilege: controllers spawned unprivileged (`posix_spawnattr_setcred`), abilities locked (`procmgr_ability`), root-only actuator, caller credentials from `ConnectClientInfo` | `pitstopd.c` `spawn_prog()`, `operator_client()`, `handle_security()`; `pitctl.c` `drop_abilities()`; `plantd.c` `io_open()` | smoke test "v3 rogue"; [`SECURITY.md`](docs/SECURITY.md) |
> | Restart of the supervisor by QNX SLM | [`pitstop-slm.xml`](qnx/scripts/pitstop-slm.xml), `pitstopd.c` `load_last_good()` | smoke test "kill -9 pitstopd itself" |
> | The upgrade pipeline: ghost lap, sync, swap, watch, guard | `pitstopd.c` `shadow_thread()` | smoke test, [`pitstopd_events.log`](docs/evidence/pitstopd_events.log) |
>
> What is real and what isn't: QNX 8.0 runs in QEMU on a laptop, and the robot is a physics simulation behind a resource manager. What we claim and what we don't is in [`docs/ANALYSIS.md`](docs/ANALYSIS.md). Why it matters is in [`docs/IMPACT.md`](docs/IMPACT.md).

Robots, infusion pumps, factory lines and cars can't be switched off to install a software update. The usual "stop the old program, start the new one" leaves the motor without a controller. In this demo the new version needs 1.5 s to start, and the robot usually falls (always far outside any safe envelope; see [docs/ANALYSIS.md](docs/ANALYSIS.md)). A buggy update is usually only discovered once it is already in control.

PitStop is a real-time upgrade system for a 1 kHz control loop on QNX. A balancing robot (cart and inverted pole, simulated) keeps running while you deploy a new controller. PitStop then:

1. **Starts it next to the old one.** The old version stays in control during start-up.
2. **Runs a ghost lap.** The new version drives a *digital twin* of the robot, forked from the real robot's current state, through 24 s of scripted test: kicks both ways, an 8 s side wind, a harder kick, and a quiet settle that checks for growing oscillation. It sees the twin through noisy sensors. The twin is a simulation, so PitStop runs it at 4× real time on spare CPUs; it takes about 6 s and can't disturb the live loop. The dashboard shows the ghost next to the real robot.
3. **Syncs.** The old version hands over its internal state, and the new one runs on live sensor data for 200 ms. It must answer every tick in time and must not crash. Its answers don't have to match the old version's: a better controller answers differently by design (by several newtons, see [`host/sim/sync_gate_check.py`](host/sim/sync_gate_check.py)), so PitStop reports the gap instead of gating on it.
4. **Swaps at a tick boundary.** Every tick still gets a motor command.
5. **Watches for 5 s.** If the robot leaves its ±6° envelope, PitStop rolls back within the same tick to the previous version, which it kept running as a warm standby.
6. **Guards forever.** A 12° hard limit applies at all times, so a controller that grows unstable slowly, after passing the ghost lap and the watch, is still replaced in the tick it crosses the limit.

## The AI pit crew

You type a goal in plain words, for example "keep the cart at the centre even when a side wind pushes it". A **local language model** (Qwen2.5-Coder through Ollama, on the laptop's GPU, nothing leaves the machine) writes a new controller for the live robot. PitStop decides whether it may drive:

```
goal ─► model writes C ─► sandbox ─► qcc for QNX ─► ghost lap ─► swap ─► 5 s watch ─► goal measured on the live robot
                ▲                                                                                  │
                └─────────────── the reason for any failure is fed back (up to 3 attempts) ───────┘
```

- **Sandbox (host).** The model writes only the body of one function. It must be straight-line C: no loops (so execution time is bounded), no pointers, no I/O, no calls except a short list of math functions. See [`host/pitcrew/sandbox.py`](host/pitcrew/sandbox.py).
- **QNX.** The code runs as its own process, with a 300 µs budget per call, through the full ghost-lap pipeline. It can't touch the robot until it passes.
- **Measured goals.** "Hold the centre", "gentler on the motor" and "recover faster from kicks" are measured on the live robot before and after, with the same test each time. The model's own explanation is shown but never trusted.
- **Model ladder.** Attempts 1–2 use the fast 3B model (about 3 s per answer). The last attempt escalates to the 7B model (about 80 s).

**Measured on QNX** ([`docs/RESULTS.md`](docs/RESULTS.md), [`docs/evidence/ai_eval.txt`](docs/evidence/ai_eval.txt)): from a fresh robot, the pit crew met the goal in **7 of 9 runs** (run of 8 Dec 2026; the previous run met 6 of 9). For example, the cart went from **0.99 m to 0.03 m** off centre in a 1 N wind, on the first attempt. Of all **103** AI-written versions so far ([`ai_versions.txt`](docs/evidence/ai_versions.txt)): 2 were blocked by the sandbox (one tried to write a log file from the 1 kHz loop), 8 were rejected on QNX (mostly ghost laps that tipped the twin over), 24 were identical to the controller in charge, 42 were safe but missed the goal, and 27 met it. **The robot never fell. PitStop's count of ticks without a motor command read 0, and the robot's own actuator counted 0 steps with the motor cut.** Small local models are unreliable; PitStop makes that harmless.

## Why QNX

The design relies on QNX behaviour that a typical Linux stack doesn't give you:

| Mechanism | Where it's used |
|---|---|
| **Synchronous message passing** (`MsgSend`/`MsgReceive`/`MsgReply`) with **`TimerTimeout`** bounds every controller call: a 300 µs budget, enforced at the kernel's 1 ms timer resolution: QNX 8.0 fires the timeout at the next clock tick, so a hung call is cut off after at most about 1.2 ms (measured), not exactly 300 µs ([`codelab`](docs/CODELAB.md)) | `qnx/pitstopd/pitstopd.c: ctl_call()` |
| **Server priority inheritance.** The same controller binary runs at **priority 60** when the live thread calls it and at **30** when the shadow thread calls it, as `pidin` shows. A candidate on probation can't delay the live loop | `pitstopd.c: live_thread()`, `shadow_thread()` |
| Channels created **without `_NTO_CHF_UNBLOCK`**, so a hung or slow controller can never hold the caller past its timeout | `qnx/libpitctl/pitctl.c` |
| **Resource managers.** The robot is `/dev/cartpole` (`devctl` API, plus `cat`/`echo`). The upgrade manager is `/dev/pitstop` (`echo deploy balance_v2 > /dev/pitstop`) | `qnx/plantd/plantd.c`, `pitstopd.c` |
| **Process isolation and kernel-verified identity.** Every controller, including AI-written ones, is its own process. It can only register itself, and only if `pitstopd` spawned it (`ctp->info.pid`) | `pitstopd.c: handle_register()` |
| **Least privilege, enforced by QNX.** `pitstopd` spawns every controller with its own unprivileged uid (`posix_spawnattr_setcred`). Each controller locks away its process-manager abilities (`procmgr_ability`). The actuator `/dev/cartpole` is root-only, so a controller that tries to drive the motor itself is refused by the kernel's permission check; `plantd` reports it and PitStop rejects it. Commands are accepted by caller credentials (`ConnectClientInfo`) | `pitstopd.c: spawn_prog(), operator_client(), handle_security()`, `pitctl.c: drop_abilities()`, `plantd.c: io_open()` |
| **SLM (System Launch and Monitor)** starts `plantd`, `pitstopd` and `telemd`, and restarts any that dies. A restarted `pitstopd` holds the robot with its safety net and redeploys the last good controller through the full pipeline | `qnx/scripts/pitstop-slm.xml`, `pitstopd.c: load_last_good()` |
| **Timer pulses** for the 1 kHz loops, **`ThreadCtl` run masks** to keep the live loop on CPU 0, **`posix_spawn`** with SCHED_FIFO attributes, **`slog2`** event logging, **POSIX shared memory** with seqlocks for telemetry | `qnx/common/rtutil.h`, `pitstopd.c`, `qnx/telemd/telemd.c` |

## Results on QNX 8.0 (QEMU x86_64, KVM)

| | |
|---|---|
| 13 upgrade, fault and security scenarios ([`host/smoke_test.py`](host/smoke_test.py)) | **13/13 pass** on a quiet host, 0 ticks without a motor command ([`smoke_test.txt`](docs/evidence/smoke_test.txt)) |
| A controller that opens `/dev/cartpole` itself (`v3_rogue`) | **refused by QNX** (actuator root-only, controller unprivileged), rejected before it drove |
| `kill -9` on `pitstopd` itself | **SLM restarted it** within plantd's 20 ms command hold in 6 of 6 runs (motor never cut, tilt below 1°); 38 ms of motor cut in one run on a loaded host. The robot never fell; the last good controller was redeployed through the ghost lap |
| Actuator's own count (`plantd`), fresh VM, 60 s | **0** steps on a skipped update, **0** steps with the motor cut |
| Whole tick, timer wake → motor written, fresh VM, 60 s ([`whole_tick.txt`](docs/evidence/whole_tick.txt)) | p99 **88 µs**, max 523 µs (deadline 1 ms); 0 skipped updates, 0 motor cuts |
| Time bomb | rolled back about 70 ms after the bad push; peak tilt about 13° |
| Naive "stop, start" baseline, 1.5 s start-up | 1.5 s without control; robot falls in most runs |
| Controller round trip (`MsgSend` → `MsgReply`), p99 | **22 µs** idle, **34 µs** under a CPU storm on every core |
| Timer jitter p50 / p99 | 25 / 205 µs idle, 20 / 220 µs under the CPU storm |
| Timer jitter, worst case | 1.25 ms idle, **8.4 ms** under the CPU storm; 38 and 162 periods over 1.5 ms in the 60 s runs (with the smoke test before them). This is QEMU on a laptop, not real-time hardware: see the limitations in [`docs/RESULTS.md`](docs/RESULTS.md) |
| AI pit crew, fresh robot | goal met in **7/9** runs, **0 falls** across 103 AI-written versions |

Details, raw logs and caveats are in [`docs/RESULTS.md`](docs/RESULTS.md). The audit of every claim, including what was wrong and fixed, is in [`docs/ANALYSIS.md`](docs/ANALYSIS.md).

## Build and run

- **QNX version:** QNX SDP 8.0 (QNX Everywhere, non-commercial licence)
- **Target:** QNX OS 8.0, x86_64, in QEMU 8.2 with KVM, on Ubuntu 24.04 under WSL2 on Windows 11. `make ARCH=aarch64le` builds for Raspberry Pi 4/5 (not yet tested on hardware).
- **Toolchain:** `qcc` (GCC 12.2) from SDP 8.0, plus `mkqnximage`
- **AI pit crew (optional):** Ollama with `qwen2.5-coder:3b` and `qwen2.5-coder:7b`, Python 3 standard library only

Full steps are in [`docs/SETUP.md`](docs/SETUP.md). The short version, inside WSL Ubuntu:

```bash
host/wsl/pitstop.sh all        # qcc build, mkqnximage, boot QEMU, deploy, start the AI pit crew
# open http://localhost:8080 in Windows (http://localhost:8080/?cell shows only the robot cell, full window)
python3 host/smoke_test.py     # 13 scenarios against the QNX target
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

Build it with `qcc`, copy the binary to `/data/pitstop/bin/`, then run `echo deploy mine > /dev/pitstop`. Optional `export_state`/`import_state` hooks hand internal state (for example an integrator) from one version to the next.

## Repository layout

```
qnx/                     everything that runs on QNX 8.0
  plantd/                simulated robot hardware: resource manager /dev/cartpole, 1 kHz physics
  pitstopd/              live loop, upgrade pipeline, ghost twin, rollback: resource manager /dev/pitstop
  telemd/                low-priority web server: dashboard, live telemetry, AI pit crew mailbox
  libpitctl/             controller SDK: a hot-swappable controller in ~20 lines
  controllers/           balance_v1, balance_v2, six bad v3 releases (incl. v3_rogue), template for AI-written ones
  tools/hog.c            CPU storm generator
  common/                physics model shared by plant and ghost twin, protocol, telemetry layout
  scripts/               start.sh and pitstop-slm.xml (QNX SLM: start order and restart on failure)
  Makefile               qcc build (x86_64 or aarch64le)
web/index.html           dashboard, served by telemd; the robot cell is drawn procedurally at true scale (1 m on screen = 1 m in the physics)
host/pitcrew/            AI pit crew: prompt, sandbox, qcc, deploy, goal checks, tests, evaluation
host/sim/                offline controller design and validation (numpy): gains, scenarios, AI notes
host/wsl/                setup / build / image / boot / deploy / benchmark / evidence scripts
host/smoke_test.py       13-scenario end-to-end test through the dashboard API
host/mock/               UI mock for dashboard development only (not QNX, never used as evidence)
docs/                    results, evidence, analysis, impact, security, setup, idea scorecard, plan
```

## Security notes

Full model, and what is not done, in [`docs/SECURITY.md`](docs/SECURITY.md). In short:

- **Controllers run unprivileged**, each with its own uid, with their process-manager abilities denied and locked. Only root (`pitstopd`) may open the actuator. A controller that tries is refused by QNX and rejected.
- **`telemd` drops root** after binding its port. Commands need an `X-PitStop` header, which blocks cross-site requests from other pages in the same browser. Fault injection (kill, naive restart, CPU storm) is only accepted in demo mode (`telemd -d`).
- The dashboard API has **no login**. QEMU forwards its ports on **127.0.0.1 only**, so it is reachable from this laptop but not from the network.
- The sandbox is a static allow-list for a small subset of C. It is not a proof of correctness: a body can still compute a bad force. That case is what the ghost lap, the 300 µs budget, the 5 s watch and rollback are for.
- Not done: a QNX security policy (`secpol`); `pitstopd` still runs as root; deployed binaries are not signed.

## How PitStop differs from related work

- **Crash-restart supervisors** restart a component *after* it fails.
- **Shadow testing** runs an update without ever giving it control.
- **"AI proposes, a supervisor filters" robots** check each command an AI sends.
- **PitStop** upgrades the controller *itself* while it is in control: a ghost lap on a twin, a state hand-off, a swap between two ticks, and rollback. That is what makes it safe to let an AI write the controller.

The building blocks have research roots: the Simplex architecture, live update in Erlang and MINIX 3, canary releases. PitStop's contribution is combining them inside a 1 kHz loop on QNX, with QNX's own mechanisms doing the isolation and scheduling.

## License

MIT. See [LICENSE](LICENSE).
