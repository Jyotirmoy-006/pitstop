# PitStop

**Change the controller of a running robot without missing a 1 ms deadline, even when an AI wrote the new one.** Built on QNX OS 8.0.

![PitStop dashboard during an AI pit crew run](docs/img/dashboard_ai.png)

Robots, infusion pumps, factory lines and cars can't be switched off to install a software update. The usual "stop the old program, start the new one" leaves the motor without a controller. In this demo the new version needs 1.5 s to start, and the robot usually falls (always far outside any safe envelope; see [docs/ANALYSIS.md](docs/ANALYSIS.md)). A buggy update is usually only discovered once it is already in control.

PitStop is a real-time upgrade system for a 1 kHz control loop on QNX. A balancing robot (cart and inverted pole, simulated) keeps running while you deploy a new controller. PitStop then:

1. **Starts it next to the old one.** The old version stays in control during start-up.
2. **Runs a ghost lap.** The new version drives a *digital twin* of the robot, forked from the real robot's current state, through 24 s of scripted test: kicks both ways, an 8 s side wind, a harder kick, and a quiet settle that checks for growing oscillation. It sees the twin through noisy sensors. The twin is a simulation, so PitStop runs it at 4× real time on spare CPUs; it takes about 6 s and can't disturb the live loop. The dashboard shows the ghost next to the real robot.
3. **Syncs.** The old version hands over its internal state, and the new one runs on live sensor data for 200 ms.
4. **Swaps at a tick boundary.** No tick goes without control.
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

**Measured on QNX** ([`docs/RESULTS.md`](docs/RESULTS.md), [`docs/evidence/ai_eval.txt`](docs/evidence/ai_eval.txt)): from a fresh robot, the pit crew met the goal in **6 of 9 runs**. For example, the cart went from **0.98 m to 0.04 m** off centre in a 1 N wind, in about 40 s end to end. Across all 68 AI-written versions, PitStop rejected every unsafe one: the sandbox blocked an attempt to write a log file from the 1 kHz loop, and the ghost lap rejected versions that tipped the twin over. **The robot never fell, and QNX's counter of ticks without control read 0 every time we checked it.** Small local models are unreliable; PitStop makes that harmless.

## Why QNX

The design relies on QNX behaviour that a typical Linux stack doesn't give you:

| Mechanism | Where it's used |
|---|---|
| **Synchronous message passing** (`MsgSend`/`MsgReceive`/`MsgReply`) with **`TimerTimeout`** gives a hard 300 µs budget per controller call | `qnx/pitstopd/pitstopd.c: ctl_call()` |
| **Server priority inheritance.** The same controller binary runs at **priority 60** when the live thread calls it and at **30** when the shadow thread calls it, as `pidin` shows. A candidate on probation can't delay the live loop | `pitstopd.c: live_thread()`, `shadow_thread()` |
| Channels created **without `_NTO_CHF_UNBLOCK`**, so a hung or slow controller can never hold the caller past its timeout | `qnx/libpitctl/pitctl.c` |
| **Resource managers.** The robot is `/dev/cartpole` (`devctl` API, plus `cat`/`echo`). The upgrade manager is `/dev/pitstop` (`echo deploy balance_v2 > /dev/pitstop`) | `qnx/plantd/plantd.c`, `pitstopd.c` |
| **Process isolation and kernel-verified identity.** Every controller, including AI-written ones, is its own process. It can only register itself, and only if `pitstopd` spawned it (`ctp->info.pid`) | `pitstopd.c: handle_register()` |
| **Timer pulses** for the 1 kHz loops, **`ThreadCtl` run masks** to keep the live loop on CPU 0, **`posix_spawn`** with SCHED_FIFO attributes, **`slog2`** event logging, **POSIX shared memory** with seqlocks for telemetry | `qnx/common/rtutil.h`, `pitstopd.c`, `qnx/telemd/telemd.c` |

## Results on QNX 8.0 (QEMU x86_64, KVM)

| | |
|---|---|
| 10 upgrade and fault scenarios ([`host/smoke_test.py`](host/smoke_test.py)), incl. a slow drift caught by the guard | **10/10 pass**, 0 ticks without control |
| Actuator's own count (`plantd`), fresh VM, 60 s | **0** steps on a skipped update, **0** steps with the motor cut |
| Whole tick, timer wake → motor written, fresh VM | p99 **104 µs**, max 426 µs (deadline 1 ms) |
| Time bomb | rolled back about 70 ms after the bad push; peak tilt about 13° |
| Naive "stop, start" baseline, 1.5 s start-up | 1.5 s without control; robot falls in most runs |
| Controller round trip (`MsgSend` → `MsgReply`), p99 | **16 µs** idle, **28 µs** under a CPU storm on every core |
| Timer jitter p50 / p99 | 25–30 µs / 235–240 µs, unchanged by the CPU storm |
| AI pit crew, fresh robot, final configuration | goal met in **6/9** runs, **0 falls**, every unsafe version rejected |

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
python3 host/smoke_test.py     # 10 scenarios against the QNX target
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
  controllers/           balance_v1, balance_v2, four bad v3 releases, template for AI-written ones
  tools/hog.c            CPU storm generator
  common/                physics model shared by plant and ghost twin, protocol, telemetry layout
  Makefile               qcc build (x86_64 or aarch64le)
web/index.html           dashboard, served by telemd; the robot cell is drawn procedurally at true scale (1 m on screen = 1 m in the physics)
host/pitcrew/            AI pit crew: prompt, sandbox, qcc, deploy, goal checks, tests, evaluation
host/sim/                offline controller design and validation (numpy): gains, scenarios, AI notes
host/wsl/                setup / build / image / boot / deploy / benchmark / evidence scripts
host/smoke_test.py       10-scenario end-to-end test through the dashboard API
host/mock/               UI mock for dashboard development only (not QNX, never used as evidence)
docs/                    results, evidence, setup, idea scorecard, plan
```

## Security notes

- The dashboard API has **no login**. QEMU forwards its ports on **127.0.0.1 only**, so it is reachable from this laptop but not from the network.
- The sandbox is a static allow-list for a small subset of C. It is not a proof of correctness: a body can still compute a bad force. That case is what the ghost lap, the 300 µs budget, the 5 s watch and rollback are for.
- Controllers, including AI-written ones, currently run as root on the target. The next step is a QNX security policy (`secpol`) that lets only `pitstopd` drive `/dev/cartpole` and gives controllers no other rights.

## How PitStop differs from related work

- **Crash-restart supervisors** restart a component *after* it fails.
- **Shadow testing** runs an update without ever giving it control.
- **"AI proposes, a supervisor filters" robots** check each command an AI sends.
- **PitStop** upgrades the controller *itself* while it is in control: a ghost lap on a twin, a state hand-off, a swap between two ticks, and rollback. That is what makes it safe to let an AI write the controller.

The building blocks have research roots: the Simplex architecture, live update in Erlang and MINIX 3, canary releases. PitStop's contribution is combining them inside a 1 kHz loop on QNX, with QNX's own mechanisms doing the isolation and scheduling.

## License

MIT. See [LICENSE](LICENSE).
