# PitStop: 10-day plan to submission

The deadline is **Tue 15 Dec 2026, 2:00 pm ET**. We submit by **14 Dec** so there is a day of buffer.

## Status today (Sat 5 Dec)

Done:

- Idea selected (see `IDEA_SCORECARD.md`).
- Controller gains designed, and every demo scenario validated offline: `python host/sim/design_and_check.py`.
- QNX sources drafted: `plantd`, `pitstopd`, `telemd`, `libpitctl`, 6 controller builds and `hog`.
- Dashboard (`web/index.html`) done, and tested end to end against the UI mock: `host/smoke_test.py` passes 8/8 scenarios.
- WSL2 build, image and deploy scripts done.

Not done yet:

- **Nothing has been compiled with `qcc` or run on QNX yet.** That is the first job once SDP 8.0 is installed.

## Schedule

| Day | Date | Goal | Exit criterion |
|---|---|---|---|
| 1 | Sat 5 | ✅ Idea, design, code draft, mock UI | Smoke test passes on the mock |
| 2 | Sun 6 | **You:** myQNX account, free licence, WSL Ubuntu, SDP 8.0 install (`docs/SETUP.md`). **Me:** first `qcc` build, fix compile errors | `pitstop.sh build` is clean, no warnings |
| 3 | Mon 7 | Image, boot and deploy on QEMU. Bring up plantd → pitstopd → telemd | `cat /dev/pitstop` shows v1 active. Dashboard live from QNX |
| 4 | Tue 8 | All scenarios on real QNX. Tune budgets for QEMU timing | `python host/smoke_test.py` passes 8/8 **against QNX** |
| 5 | Wed 9 | Measurements: jitter / p99 with and without CPU storm, hand-off evidence, Linux contrast table | `docs/RESULTS.md` with real numbers and raw logs |
| 6 | Thu 10 | Hardening: security policy (secpol) so only pitstopd can write `/dev/cartpole`. Autostart via mkqnximage snippets | Controller blocked from actuator by policy (demo-able) |
| 7 | Fri 11 | Stretch: "AI pit crew". A local LLM (Ollama) writes a controller, `qcc` builds it, PitStop ghost-laps it. Skip if Day 4 slipped | Optional |
| 8 | Sat 12 | Record the video (script below). Screenshots. Devpost text | Video under 3:00 on YouTube (public) |
| 9 | Sun 13 | Codelab "Hot-swap a running QNX process" (bonus prize). README polish | Codelab URL |
| 10 | Mon 14 | **Submit.** Final check against the rules list | Submitted |

## Video script (2:50)

1. **0:00–0:15, hook.** A ventilator, a factory robot and a car can't be rebooted to install an update. Show the robot balancing on the dashboard with the QNX console visible.
2. **0:15–0:45, upgrade.** Type `echo deploy balance_v2 > /dev/pitstop` in the QNX shell. A ghost robot appears, survives two scripted kicks, then the sync and promote steps run. The "0 missed deadlines" counter stays at 0. Turn on wind: v1 drifted off centre, v2 holds centre.
3. **0:45–1:25, bad releases.** Sign-flip: the ghost falls and the real robot never notices. Slow build: rejected for deadline misses (budget 300 µs, worst 3 ms). Time bomb: promoted, misbehaves 4 s later, rolled back within 1 ms of leaving the envelope.
4. **1:25–1:45, chaos.** `kill -9` the active controller: the standby takes over in the same tick. Turn on the CPU storm (4 spinning threads on every core): jitter and p99 stay flat.
5. **1:45–2:10, baseline.** The same upgrade done the usual way (stop, start): 1.5 s without control, and the robot falls.
6. **2:10–2:40, how it works.** Show a 10-second diagram: message passing, priority inheritance (one binary, two priorities), resource managers, timer pulses. Show the `cat /dev/pitstop` output.
7. **2:40–2:50, close.** Repository URL. "Writing a hot-swappable controller takes about 20 lines with libpitctl."

## Submission checklist (from the official rules)

- [ ] New public GitHub repository, created during the submission period, MIT `LICENSE` detected in the About section
- [ ] Build and run instructions naming **QNX SDP 8.0**, **QEMU x86_64 target**, **qcc (GCC) toolchain**
- [ ] The repo shows it really builds and runs: Makefile using qcc, boot/run logs, `cat /dev/pitstop` transcript, smoke test output against QNX
- [ ] Text description listing the QNX-specific files and functions (see README "Where QNX is used")
- [ ] Video under 3 minutes, public on YouTube, no copyrighted music, no third-party trademarks
- [ ] Category: Robotics & Medical
- [ ] Optional: codelab URL for the bonus prize
- [ ] Nothing from the UI mock appears in the video or the evidence

## Risks and fallbacks

| Risk | Fallback |
|---|---|
| `qcc` compile errors in code written before the SDK was available | Day 2 is reserved for this. The code follows QNX docs patterns and has a small API surface |
| QEMU timing jitter makes 300 µs budgets flaky | Use KVM in WSL2. Budget is one `#define`. Report the measured numbers honestly; QEMU is not hardware |
| `mkqnximage --run` networking inside WSL2 | Fallback: plain `qemu-system-x86_64` with `-netdev user,hostfwd=...` |
| No KVM in WSL2 | TCG still works. Widen budgets and say so in RESULTS.md |
