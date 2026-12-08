# Why PitStop matters: the problem, the market, why QNX, and the limits

## The problem

Machines that run a real-time control loop are updated rarely, because every update today means stopping the machine:

- a **cobot cell or an autonomous mobile robot** stops its line or its route;
- an **infusion pump or ventilator** is taken out of service;
- an **ECU in a vehicle** is updated while parked, under a managed process.

Stopping costs money. Siemens' *True Cost of Downtime 2024* puts an idle hour at about **$39,000** in consumer goods and **$2.3 million** in a large automotive plant ([Siemens](https://blog.siemens.com/2024/07/the-true-cost-of-an-hours-downtime-an-industry-analysis/)). Those figures are for unplanned stops, which is what a bad update causes. A controller that misbehaves is usually only found once it is already in control.

Restarting the controller in place is no answer for machines that need active control. Our test robot needs its controller every millisecond. With a 1.5 s restart it fell in 15 of 20 simulated runs, and in 2 of the last 4 runs on QNX; it always left any safe envelope ([`ANALYSIS.md`](ANALYSIS.md)).

Regulators don't ask for fewer updates. They ask for updates under a **controlled, documented process**, with validation and the ability to recover:

| Rule | What it asks for, briefly | Where PitStop fits |
|---|---|---|
| UN Regulation No. 156 (vehicles), with ISO 24089:2023 *Software update engineering* ([UNECE](https://unece.org/sites/default/files/2024-03/R156e%20(2).pdf)) | A certified software update management system, and updates that are carried out safely | The on-target part: a controller update is tested on a twin, swapped between two ticks and can be rolled back |
| FDA final guidance on Predetermined Change Control Plans for AI-enabled device software, 4 Dec 2024 ([FDA](https://www.fda.gov/regulatory-information/search-fda-guidance-documents/marketing-submission-recommendations-predetermined-change-control-plan-artificial-intelligence)) | Planned modifications, plus the methodology to validate and implement them, described in advance | Every AI-written change goes through the same fixed gates, and its goal is measured on the device, with a log of each decision |
| IEC 62304 (medical software life cycle) and ISO 14971 (risk management) | Risk control measures for software, verified | The watch, the 12° guard, the safety net and the access control are separate, testable risk controls |
| IEC 61508 / ISO 26262 (functional safety) | A safety argument for the system | PitStop is a *pattern* to argue with (runtime assurance, below). It is not certified |

Content from the sources above was summarised, not quoted.

## A worked example: retuning a joint controller on a running cobot cell

A cobot cell's integrator wants to ship a retuned joint controller, for example one that is gentler on a worn gearbox. That is a parameter change of the kind PitStop's "gentler on the motor" goal makes.

| | Today | With PitStop |
|---|---|---|
| When | In a maintenance window: the line stops | During production |
| Test before it drives | Offline simulation, then hope | A ghost lap on a twin forked from the robot's current state, on the target, while the old controller keeps working |
| The swap | Stop, flash, restart, re-home | Between two 1 kHz ticks, with the old version's state handed over |
| If it's wrong | Found in production; another stop to roll back | A ±6° watch rolls back in the same tick to the warm previous version. A permanent guard catches a slow fade later (`v3_wear`) |
| If the supervisor dies | — | QNX SLM restarts it; its safety net holds the robot in the meantime |
| Record | Change ticket | A logged verdict per version: ghost-lap result, sync gap, promotion, rollback (`slog2` and `/dev/pitstop`) |

The same flow applies to a medical device whose control law is updated under a predetermined change control plan. The table below maps PitStop's mechanisms to the risk controls that ISO 14971 and IEC 62304 ask a manufacturer to identify and verify:

| Hazard during a software change | PitStop risk control | Verified by |
|---|---|---|
| New version computes wrong outputs | Ghost lap on a twin before it drives | `v3_signflip`, `v3_drift` rejected (smoke test) |
| New version crashes or hangs | Process isolation, per-call time budget, warm standby | `v3_crash`, `v3_slow`, `kill -9` failover |
| Fault that only appears in service | 5 s watch with rollback; permanent 12° guard; miss-rate failover | `v3_timebomb`, `v3_wear`, `v3_lag` |
| Update tampers with the actuator or the supervisor | Unprivileged controllers, root-only actuator, commands refused from the target | `v3_rogue` (both attacks refused) |
| Supervisor or driver fails during operation | SLM restart, safety net, reconnect | `kill -9` on `pitstopd` and on `plantd` |
| No record of what ran | An event log for every decision | `docs/evidence/pitstopd_events.log` |

This is a mapping to help an engineer argue a case. It is not a certified safety case.

## What PitStop changes

It replaces "stop, update, restart, hope" with a pipeline that runs on the target while the machine works:

1. ghost lap on a digital twin;
2. state hand-over and a short run on live data;
3. a swap between two 1 kHz ticks;
4. a 5 s watch with rollback to a warm standby;
5. a permanent hard limit.

The same gates apply to code written by people and by a language model. This is the **Simplex architecture** idea, a verified simple controller guarding an unverified advanced one (Sha, 2001, and later work such as [Black-Box Simplex](https://arxiv.org/abs/2102.12981)). PitStop applies it to *changing* the advanced controller while it is in control.

## Why QNX, specifically

Each of these is used in the code and shown in the evidence. File and function references are in the README:

- **Processes are the unit of isolation (microkernel).** Each controller, including AI-written ones, is a separate process. A crash, a hang or a time bomb in it can't corrupt the control loop's memory.
- **Synchronous message passing with priority inheritance.** The candidate on probation runs at priority 30 because the shadow thread calls it. The same binary runs at 60 once the live thread calls it. No configuration does this, and `pidin` shows it.
- **Bounded calls.** `TimerTimeout` on every send to a controller (300 µs) and to the robot (500 µs). QNX 8.0 fires it at the next 1 ms clock tick, so a hung call is cut off after about 1.2 ms in the ghost lap and in the [codelab](CODELAB.md). In the live loop we measured up to 3 ms, and the cause is not yet isolated (see `ANALYSIS.md`). Channels have no `_NTO_CHF_UNBLOCK`, so a slow controller can't hold the caller.
- **Resource managers and kernel-checked identity.**
  - `/dev/cartpole` (the actuator) is root-only.
  - Controllers are spawned unprivileged and lock away their process-manager abilities (`procmgr_ability`).
  - A controller that tries to open the actuator directly is refused by QNX, reported by `plantd` and rejected by PitStop ([`SECURITY.md`](SECURITY.md)).
- **SLM restarts the supervisor.** QNX's System Launch and Monitor starts `plantd`, `pitstopd` and `telemd` and restarts any that dies. A restarted `pitstopd` holds the robot with its safety net and redeploys the last good controller. After a `plantd` restart, the live loop reconnects by itself. Both are tested 6 times each in [`evidence/restarts.txt`](evidence/restarts.txt).
- **A path to certification.** QNX OS for Safety 8.0 is assessed to IEC 61508 SIL 3, ISO 26262 ASIL D and IEC 62304 Class C ([QNX certifications](https://www.qnx.com/content/qnx/en/company/certifications.html)). A product built on PitStop's pattern would run on that, not on the non-commercial SDP used here.

**What we did not do:** we did not run the same loop on Linux PREEMPT_RT for a side-by-side comparison. The QNX advantages above are architectural, shown in the code and in `pidin`, not benchmarked against Linux.

## Who would use it

- **Robot makers (cobots, AMRs, surgical-robot subsystems):** update motion controllers in the field without taking the cell down. Try a new controller on the twin first, and roll back automatically.
- **Medical device makers:** a concrete, on-device implementation of a predetermined change process, where each change has a recorded verdict.
- **Automotive and industrial suppliers:** the on-target half of a managed update: test, swap and roll back inside the control loop.

## Limits, stated plainly

- **The robot is simulated.** It is a cart-pole physics model behind a QNX resource manager, not a motor driver. No hardware was used.
- **Timing comes from QEMU on a Windows laptop**, not real-time hardware. It shows stalls of several milliseconds that we attribute to the host (see [`RESULTS.md`](RESULTS.md)).
- **The twin is the same model as the plant.** An offline test on 11 plants that differ from it (mass, length, friction, delay, actuator authority, noise; [`RESULTS.md`](RESULTS.md)) found no accepted candidate that failed, in 0 of 110 runs. A real machine can differ in ways no model covers. There, the watch and the guard are the backstop, and the guard currently watches tilt only, not cart position.
- **Not certified, not a product.** PitStop runs on the non-commercial QNX SDP 8.0. Its safety mechanisms are tested scenarios, not a certified safety case.
