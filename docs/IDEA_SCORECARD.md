# Idea selection: 10-parameter scorecard

Date: 5 Dec 2026. Deadline: **15 Dec 2026, 2:00 pm ET** (10 days left).

## The 10 parameters

Each idea is scored 1-10 on each parameter (max 100).

**Gates:** an idea is dropped if it scores below 6 on any of P1, P7 or P8, whatever its total. It also needs a total of **75 or more** before we build it.

| # | Parameter | What a 10 looks like | Maps to judging criterion |
|---|---|---|---|
| P1 | **Novelty vs. entries already on Devpost** (gate) | No existing submission does the same thing | Innovation |
| P2 | **Depth of QNX-specific technology** | Can't be built the same way on Linux: message passing, priority inheritance, resource managers, pulses | Tech. implementation + "Best use of QNX-specific tech" bonus |
| P3 | **Real-time justification** | Timing is the point, and it is measured in µs on QNX | Potential impact ("why a real-time foundation") |
| P4 | **Wow in a 3-minute video** | A viewer understands it in 10 s and sees something surprising | Design + community vote |
| P5 | **AI / creative angle** | A fresh, defensible angle; not "LLM proposes, QNX disposes" again | Innovation & AI creativity |
| P6 | **Credible impact in a QNX market** | A named problem with a real cost in automotive, medical or robotics | Potential impact |
| P7 | **Free, on this laptop, no extra hardware** (gate) | Ryzen 7 7435HS, 16 GB, Win 11 + WSL2, free QNX Everywhere licence | Eligibility |
| P8 | **Buildable in 10 days with a buffer** (gate) | Core done in 5 days, 4 days for polish and video | Risk |
| P9 | **Judge-verifiable** | Reproducible build, scripted scenarios, numbers a judge can rerun | Tech. implementation (Stage 1 pass/fail) |
| P10 | **Complete product experience** | One command to run, a real UI, docs, an SDK for others | Design |

## What the gallery already has (searched 5 Dec 2026)

There are 3,773 participants. These spaces are crowded:

- **AI safety supervisors / "AI proposes, QNX gates" robots:** at least 10 entries, for example NeuroGuard-RT, qsentry, Interlock RT, CortexCage, GUARD, Split Loop, SafeCage, relmw-qnx, AeroGuard-RT and Pulsekeeper.
- **Trace and latency tooling:** QNX Trace Studio, qtrace, Latency Lens, Critical Instant, ChronoQNX, DeltaX, RT-Probe and ipcbench.
- **Build and boot tooling:** forge8, QNX Bootlab, QNX Copilot, qnxrun, Flight-Deck, qnx-host-kit and more.
- **Porting helpers:** qnx-porter, PortPilot, qport, qnx-port-check and qnx-portcheck.
- **Crash-restart recovery:** Phoenix Driver, cellguard, DoseKeeper, CANopy, Kickgate and Cold-Chain Guard. These restart a component after a crash.
- **Shadow testing:** Shadow Lap tests a brake update in shadow mode, with no path to the brakes, and never promotes it.
- **Ports:** llama.cpp is already in the official `qnx-ports` org, and whisper.cpp was used by FirstHour.

**Nobody found yet:** a *planned* live upgrade of a running real-time controller that runs a ghost lap on a digital twin, hands over at a tick boundary, warm-imports state, and rolls back automatically. Crash recovery and shadow-only testing are adjacent. Neither swaps a controller while it is in control.

## Candidates

| Idea | P1 | P2 | P3 | P4 | P5 | P6 | P7 | P8 | P9 | P10 | Total | Verdict |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| A. AI safety cage for a robot or surgery | 2 | 7 | 8 | 7 | 6 | 8 | 9 | 8 | 7 | 7 | 69 | **Dropped**: P1 gate |
| B. Kernel-trace analyzer / latency tool | 2 | 8 | 7 | 4 | 4 | 6 | 9 | 8 | 8 | 6 | 62 | **Dropped**: P1 gate |
| C. Port llama.cpp / whisper.cpp + car copilot | 3 | 4 | 4 | 7 | 8 | 6 | 7 | 7 | 7 | 6 | 59 | **Dropped**: P1 gate (already in qnx-ports) |
| D. SOEM EtherCAT master port + simulated slave | 8 | 6 | 8 | 4 | 2 | 8 | 5 | 5 | 6 | 5 | 57 | **Dropped**: P7/P8 gates (raw frames in io-sock, slave sim from scratch) |
| E. Triple-redundant controller over 3 QNX VMs | 7 | 7 | 5 | 7 | 3 | 6 | 6 | 6 | 6 | 6 | 59 | **Dropped**: QEMU user networking adds ms of latency, which breaks the RT story |
| **F. PitStop: live controller swap with ghost lap + rollback** | **8** | **10** | **9** | **9** | **7** | **9** | **8** | **7** | **9** | **8** | **84** | **Build it** |

### Why PitStop scores where it does

- **P2 = 10.** The design depends on QNX behaviour:
  - Synchronous `MsgSend`/`MsgReply` with `TimerTimeout` gives a hard per-call budget.
  - **Server priority inheritance** means the same controller binary runs at live priority 60 when it is in control and at shadow priority 30 while on probation, with no configuration. On Linux you would need two processes or manual priority juggling.
  - Channels created *without* `_NTO_CHF_UNBLOCK` mean a hung controller can never hold the caller.
  - Two resource managers: `/dev/cartpole` and `/dev/pitstop`, which you can drive with `echo` and `cat`.
  - Timer pulses, `ThreadCtl` run masks, `slog2`, and `posix_spawn` with scheduling attributes.
  - Kernel-enforced identity: `ctp->info.pid` must match the registering pid.
- **P3 = 9.** The hand-off happens between two 1 ms ticks. The demo shows 0 ticks without a motor command across an upgrade, under a CPU storm. (Later measurement: individual periods can still stall by several milliseconds in QEMU; see ANALYSIS.md.)
- **P4 = 9.** A translucent *ghost robot* drives a scripted test next to the real one. A broken release topples the ghost while the real robot stays upright. Then the naive restart baseline drops the real robot on camera.
- **P5 = 7.** The digital-twin ghost lap is the creative angle. A stretch goal (Day 7) adds an "AI pit crew": a local LLM writes a candidate controller, and PitStop is what makes it safe to try on a live robot. That treats AI as a source of *software updates*, which is different from the crowded "AI sends commands" pattern.
- **P6 = 9.** These systems cannot simply stop:
  - Ventilators and infusion pumps cannot be rebooted while connected to a patient.
  - Factory lines lose money every minute they are down.
  - Software-defined vehicles need updates without a workshop visit.
  - Robot fleets need canary roll-outs.
- **P7 = 8.** Free licence, QEMU x86_64 in WSL2 with KVM, no hardware. Minus 2 because the QNX SDP install needs your myQNX login.
- **P8 = 7.** The core code (about 2,000 lines of C, plus the UI) is already drafted. Remaining risks are the first compile with `qcc` and QEMU timing.
- **P1 = 8, not 10,** because Phoenix Driver and Shadow Lap are adjacent. The README says exactly how PitStop differs.

**Decision: PitStop clears every gate and scores 84/100. We build it.**

Category: **Robotics & Medical**. Also target the **Best Use of QNX-specific Technologies** bonus, and optionally the **Best Codelab** bonus ("Hot-swap a running QNX process in 30 minutes").
