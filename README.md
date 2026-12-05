# PitStop

**Change the controller of a running robot without missing a 1 ms deadline.** Built on QNX OS 8.0.

A balancing robot runs a 1 kHz control loop on QNX. You deploy a new controller version while the robot is balancing. PitStop then:

1. **Starts it next to the old one.** The old version stays in control during start-up, even when start-up takes 1.5 s.
2. **Runs a ghost lap.** The new version drives a *digital twin* of the robot, forked from the real robot's current state, through a scripted test with two kicks. You can watch the ghost on the dashboard.
3. **Syncs.** Internal state is handed over from the old version, and the new one runs on live sensor data for 200 ms.
4. **Promotes it at a tick boundary.** No tick goes without control.
5. **Watches for 5 s.** If the robot leaves its ±6° envelope, PitStop **rolls back** within the same tick. The previous version is kept warm as a standby.

Broken releases are caught before they touch the robot: a crash, a missed deadline, or a sign error. A release that only fails after it has taken control is rolled back. `kill -9` on the active controller hands over to the standby in the same tick. The usual "stop old, start new" upgrade is included as a baseline, and it drops the robot.

> **Status (5 Dec 2026): builds with `qcc` and runs on QNX OS 8.0 (QEMU x86_64, KVM).** All 8 scenarios pass on the target, with 0 ticks without control. Under a CPU storm on every core, the loop's timing percentiles don't move (p50 25 µs, p99 235 µs jitter; controller round trip p99 28 µs). Details, raw logs and caveats are in [`docs/RESULTS.md`](docs/RESULTS.md).

## Why QNX

The design relies on QNX behaviour that a typical Linux stack doesn't give you:

| Mechanism | Where it's used |
|---|---|
| **Synchronous message passing** (`MsgSend`/`MsgReceive`/`MsgReply`) with **`TimerTimeout`** gives a hard 300 µs budget per controller call | `pitstopd.c: ctl_call()` |
| **Server priority inheritance.** The same controller binary runs at **priority 60** when the live thread calls it and at **priority 30** when the shadow thread calls it. A candidate on probation cannot delay the live loop | `pitstopd.c: live_thread()`, `shadow_thread()` |
| Channel created **without `_NTO_CHF_UNBLOCK`**, so a hung or slow controller can never hold the caller past its timeout | `libpitctl/pitctl.c` |
| **Resource managers.** The robot is `/dev/cartpole` (`devctl` API, plus `cat`/`echo`). The upgrade manager is `/dev/pitstop` (`echo deploy balance_v2 > /dev/pitstop`) | `plantd.c`, `pitstopd.c` |
| **Kernel-verified identity.** A controller can only register itself, and only if pitstopd spawned it (`ctp->info.pid`) | `pitstopd.c: handle_register()` |
| **Timer pulses** for the 1 kHz loops, **`ThreadCtl` run masks** to keep the live loop on CPU 0, **`posix_spawn`** with SCHED_FIFO attributes, and **`slog2`** event logging | `common/rtutil.h`, `pitstopd.c` |

## Repository layout

```
qnx/                     everything that runs on QNX 8.0
  plantd/                simulated robot hardware, resource manager /dev/cartpole, 1 kHz physics
  pitstopd/              live loop, upgrade pipeline, ghost twin, rollback, resource manager /dev/pitstop
  telemd/                low-priority HTTP + Server-Sent Events dashboard server
  libpitctl/             controller SDK: a hot-swappable controller in ~20 lines
  controllers/           balance_v1, balance_v2, and four bad v3 releases (faulty.c)
  tools/hog.c            CPU storm generator
  common/                shared physics model (plant and ghost twin), protocol, telemetry layout
  scripts/start.sh       start the demo on the target
  Makefile               qcc build (x86_64 or aarch64le)
web/index.html           dashboard, served by telemd
host/sim/                offline controller design + scenario validation (numpy)
host/wsl/                setup / build / image / boot / deploy helpers for WSL2 Ubuntu
host/smoke_test.py       8-scenario end-to-end test through the dashboard API
host/mock/               UI mock for dashboard development only (not QNX, never used as evidence)
docs/                    scorecard, plan, setup
```

## Build and run

- **QNX version:** QNX SDP 8.0 (QNX Everywhere, non-commercial licence)
- **Target:** QNX OS 8.0, x86_64, QEMU (KVM) on Ubuntu 24.04 under WSL2 on Windows 11. Raspberry Pi 4/5 builds with `make ARCH=aarch64le`
- **Toolchain:** `qcc` (GCC) from SDP 8.0, plus `mkqnximage`

Full steps are in [`docs/SETUP.md`](docs/SETUP.md). The short version:

```bash
host/wsl/pitstop.sh all                 # build, image, boot, deploy
python3 host/smoke_test.py              # 8 scenarios, against http://localhost:8080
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

Copy the binary to `/data/pitstop/bin/`, then run `echo deploy mine > /dev/pitstop`.

## How PitStop differs from related entries

- **Crash-restart projects** restart a component *after* it fails.
- **Shadow testing** runs an update without ever giving it control.
- **PitStop** does a *planned* upgrade of a controller while it is in control: a ghost lap on a twin, state hand-off, a swap between two ticks, and rollback.

## License

MIT. See [LICENSE](LICENSE).
