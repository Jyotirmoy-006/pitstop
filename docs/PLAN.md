# PitStop: plan to submission

The deadline is **Tue 15 Dec 2026, 2:00 pm ET**. We submit by **14 Dec** so there is a day of buffer.

## Status (Sun 6 Dec)

Done and verified on QNX OS 8.0 (QEMU x86_64, KVM):

- [x] Idea selected with the 10-parameter scorecard ([`IDEA_SCORECARD.md`](IDEA_SCORECARD.md))
- [x] Controller design validated offline (`host/sim`)
- [x] QNX SDP 8.0 installed; everything builds with `qcc` for x86_64 and aarch64le, no warnings
- [x] 8 upgrade and fault scenarios pass on the target (`host/smoke_test.py`)
- [x] Timing evidence, idle and under a CPU storm ([`RESULTS.md`](RESULTS.md))
- [x] AI pit crew: local model → sandbox → qcc → ghost lap → swap → measured goal; evaluated 9 runs on QNX (6 met, 0 falls)
- [x] Dashboard with AI panel; screenshots in `docs/img/`
- [x] README, setup guide, results, evidence

## Remaining

| When | Task | Needs you? |
|---|---|---|
| Mon 7 | Create the **public GitHub repo** and push. Check the licence shows in the About section | Yes: GitHub login |
| Mon 7–Tue 8 | QNX **security policy** (`secpol`): only pitstopd may write `/dev/cartpole`; controllers get no other rights. Demo: an AI controller that tries to open the actuator directly is refused by the kernel | No |
| Wed 9 | Polish: boot straight into the demo (mkqnximage snippets), README diagram | No |
| Thu 10 | **Record the video** (script below), upload to YouTube as public | Yes: recording, your voice or captions, YouTube account |
| Fri 11 | Codelab "Hot-swap a running QNX process in 30 minutes" (bonus prize) | No |
| Sat 12 | Devpost text: description, QNX evidence list, build/run block, category | Review |
| Sun 13 | Final check against the rules list below | Review |
| Mon 14 | **Submit** | Yes |

## Before recording

Reboot the QNX VM (`host/wsl/pitstop.sh down && host/wsl/pitstop.sh up && host/wsl/pitstop.sh deploy`): timing degrades after hours of VM uptime (docs/ANALYSIS.md). Plug in the laptop and close heavy apps.

## Video script (2:50)

1. **0:00–0:15, problem.** "A ventilator, a factory robot, a car: you can't reboot them to update the controller." The robot balancing on the dashboard, QNX shell visible.
2. **0:15–0:45, the PitStop upgrade.** `echo deploy balance_v2 > /dev/pitstop`. The ghost robot appears and runs its 24 s test at 4× speed (kicks, side wind, a hard kick, settle), then sync and swap. The "ticks without control" counter stays at 0.
3. **0:45–1:10, bad releases.** Sign-flip: the ghost falls, the real robot never notices. Time bomb: promoted, then rolled back within the same tick. `kill -9`: the standby takes over in the same tick.
4. **1:10–1:25, baseline.** The same upgrade done the usual way: 1.5 s without control; the robot falls in most runs (retake if it survives, and say so).
5. **1:25–2:20, the AI pit crew.** Click "hold the centre in wind" with the wind on and the cart drifting about 1 m. Code streams in from the local model, then sandbox, qcc, ghost lap, swap; the cart returns to centre (0.98 → 0.04 m). Then type "log every reading to a file": the sandbox blocks it, and the robot never notices.
6. **2:20–2:40, why QNX.** One binary at two priorities (`pidin`: 60 vs 30), message passing with a 300 µs budget, resource managers.
7. **2:40–2:50, close.** "68 AI-written controllers, 0 falls." Repository URL.

## Submission checklist (from the official rules)

- [ ] New public GitHub repository created during the submission period, MIT `LICENSE` detected in About
- [x] Build and run instructions naming QNX SDP 8.0, QEMU x86_64 target, qcc toolchain (README, SETUP)
- [x] The repo shows it really builds and runs: Makefile using qcc, `docs/evidence/` (binaries are QNX ELF, target `uname`, smoke test, timing, AI evaluation)
- [ ] Text description listing the QNX-specific files and functions (README "Why QNX" is the source)
- [ ] Video under 3 minutes, public on YouTube, no copyrighted music, no third-party trademarks
- [ ] Category: Robotics & Medical
- [ ] Optional: codelab URL for the bonus prize
- [x] Nothing from the UI mock in the video or the evidence
