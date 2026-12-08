# PitStop: status and submission checklist

The deadline is **Tue 15 Dec 2026, 2:00 pm ET**. We aim to submit on **14 Dec**, which leaves a day of buffer.

## Done (verified on QNX OS 8.0, QEMU x86_64 with KVM)

- [x] Idea chosen with a 10-parameter scorecard ([`IDEA_SCORECARD.md`](IDEA_SCORECARD.md))
- [x] Controllers designed and checked offline (`host/sim`)
- [x] Builds with `qcc` for x86_64 and aarch64le
- [x] **16 upgrade, fault, security and recovery scenarios** pass on the target ([`host/smoke_test.py`](../host/smoke_test.py), [`evidence/smoke_test.txt`](evidence/smoke_test.txt))
- [x] Least privilege, with the gaps listed:
  - controllers run unprivileged and lock their abilities;
  - the actuator is root-only;
  - commands from processes on the target are refused;
  - see [`SECURITY.md`](SECURITY.md)
- [x] QNX SLM restarts `plantd` and `pitstopd`, and both recoveries are tested
- [x] Timing evidence, idle and under a CPU storm ([`RESULTS.md`](RESULTS.md))
- [x] AI pit crew evaluated on QNX: 7 of 9 goals met, 0 falls
- [x] Audit of every claim ([`ANALYSIS.md`](ANALYSIS.md)), impact case ([`IMPACT.md`](IMPACT.md))
- [x] Public repo: <https://github.com/Jyotirmoy-006/pitstop> (MIT)
- [x] Project page with the video, a dashboard replay and the codelab: <https://pitstop-iota-sepia.vercel.app>
- [x] Codelab, measured on QNX ([`CODELAB.md`](CODELAB.md))
- [x] Devpost text drafted ([`DEVPOST.md`](DEVPOST.md))

## Not done (stated in the docs)

- A QNX security policy (`secpol`). Least privilege uses uids and abilities instead.
- Real hardware, and a side-by-side run on Linux PREEMPT_RT.
- A twin that differs from the plant.
- A high-resolution call budget inside `pitstopd`. It works in the codelab, but not yet reliably in the supervisor.

## Before recording or measuring

Reboot the QNX VM (`host/wsl/pitstop.sh down && host/wsl/pitstop.sh up && host/wsl/pitstop.sh deploy`). Timing degrades after hours of VM uptime ([`ANALYSIS.md`](ANALYSIS.md)). Plug in the laptop and close heavy apps: a game running on the laptop caused stalls over 100 ms.

## Submission checklist (from the official rules)

- [x] Public GitHub repository created during the submission period, with an MIT `LICENSE`
- [x] Build and run instructions naming QNX SDP 8.0, the QEMU x86_64 target and the qcc toolchain ([`SETUP.md`](SETUP.md))
- [x] Evidence that it builds and runs on QNX: Makefile using qcc, and [`docs/evidence/`](evidence/) (QNX ELF binaries, target `uname`, smoke test, timing, AI evaluation)
- [x] Text description listing the QNX-specific files and functions ([`DEVPOST.md`](DEVPOST.md), README)
- [ ] Video under 3 minutes, public on YouTube, no copyrighted music, no third-party trademarks (**you**: upload, check the duration shows under 3:00)
- [ ] Devpost form filled in from [`DEVPOST.md`](DEVPOST.md), with the YouTube link (**you**)
- [ ] Category: Robotics & Medical; bonus fields: codelab URL <https://pitstop-iota-sepia.vercel.app/codelab> (**you**)
- [x] Nothing from the UI mock in the video or the evidence
