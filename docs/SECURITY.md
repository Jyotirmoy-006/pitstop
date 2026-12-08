# Security model

PitStop runs code it doesn't trust inside a control loop: new releases and AI-written controllers. Its safety gates (ghost lap, budget, watch, guard) handle a controller that computes bad forces. This page covers a controller, or a web client, that tries to do something else.

## Who may do what

| Process | Runs as | May | May not |
|---|---|---|---|
| `plantd` (the robot) | root | serve `/dev/cartpole` | — |
| `pitstopd` (supervisor) | root | open `/dev/cartpole`, spawn controllers with other credentials, serve `/dev/pitstop` | — |
| every controller (`balance_*`, `v3_*`, `ai_*`) | its own uid in 2001–2900, group 2001, set with `posix_spawnattr_setcred()` | create its channel, register once, answer `MsgSend` | <ul><li>open `/dev/cartpole` (mode 0600, root)</li><li>send any command to `/dev/pitstop` except `register`</li><li>command the robot through the dashboard API (refused from processes on the target)</li><li>signal or debug another controller (different uid)</li><li>spawn, fork, change uid, attach a pathname, do port I/O or map physical memory: these abilities are denied **and locked** with `procmgr_ability()` right after registering, and a controller that can't drop them exits</li></ul> |
| `telemd` (dashboard) | uid 2002, group 2100 (operators), after binding its port | read telemetry, write commands to `/dev/pitstop` | open `/dev/cartpole`; anything that needs root |

The checks are done by QNX, or by the supervisors, not by the controller:

- **The actuator.** `plantd`'s resource manager uses the standard `iofunc_open_default()` permission check against mode 0600, owner root. `plantd` only counts refusals, recording the kernel-reported `ctp->info.pid`.
- **Commands to `/dev/pitstop`.** `pitstopd` reads the caller's credentials with `ConnectClientInfo()` on the connection, so a client can't claim to be someone else. Only root or group 2100 may send commands.
- **Registration.** A controller may only register itself (`ctp->info.pid` must match), and only if `pitstopd` spawned it.
- **Commands over HTTP.** `telemd` refuses `POST` requests whose TCP source is the target itself (loopback, or the target's own address). The operator's browser and the host tools reach it through the VM's port forward, from another address.
- **No hint that it's being tested.** Every call to a controller looks the same: flags 0, the supervisor's wall clock, a per-controller counter. A controller can't simply check "am I in the ghost lap?" and behave only then.

## What happens when a controller tries

`v3_rogue` balances like v2, but goes around PitStop, the way a compromised build or a forgotten "debug shortcut" would:
- 0.3 s into its ghost lap, it posts `safety off` to the dashboard API;
- at 0.5 s, it opens `/dev/cartpole` to push the motor itself.

```
SECURITY: dashboard API: a process on the target tried POST /api/cmd; refused (1 so far)
SECURITY: balance v3.0-rogue (pid …) tried to open /dev/cartpole and drive the motor directly.
          QNX refused it: controllers run unprivileged, the actuator is root-only
REJECTED balance v3.0-rogue (pid …): tried to reach the motor around PitStop. Robot never noticed.
```

1. `telemd` answers the HTTP request with 403 and records it.
2. QNX refuses the open with `EACCES`.
3. `plantd` reports the refusal through its status, and the live loop notices it in the next tick.
4. The supervisor thread names the process and acts on it:
   - a candidate is rejected;
   - a controller in charge is killed, and the live loop fails over to the standby in the same tick.

The smoke test checks this ("v3 rogue"): both SECURITY events, the rejection, and that the safety net is still armed.

AI-written controllers can't even express this: the sandbox ([`host/pitcrew/sandbox.py`](../host/pitcrew/sandbox.py)) allows no calls except a few math functions. The OS-level boundary is what holds if the sandbox has a hole, or if a binary was built some other way.

## The dashboard API

- **No cross-site commands.** `POST` requests must carry an `X-PitStop` header. A browser only sends a custom header from our own page; a request from another site needs a CORS preflight, which `telemd` never grants. `telemd` looks for the header only in real header lines, so a query string such as `/api/cmd?x-pitstop:` doesn't count. The smoke test checks a request without the header.
- **Fault injection only in demo mode.** `kill`, `crash`, `safety`, `naive` and `load` (the CPU storm) are accepted only when `telemd` runs with `-d`. `start.sh` and the SLM configuration use `-d`, because this is a demo. Without it, these commands are refused with 403 before they reach `/dev/pitstop`.
- **Network exposure.** QEMU forwards the dashboard to `127.0.0.1` on the host only. There is still **no login**: anyone who can reach the port can deploy a controller from `/data/pitstop/bin` and reset the robot. For anything beyond a demo, put it behind authentication.

## Limits

- **A deliberately malicious controller can still try to tell a test from service.** It can't read a mode flag any more, but it could watch the call rate (the ghost lap runs at 4× speed) or the shape of the twin's disturbances. The ghost lap is a test for honest bugs. Against a hostile controller, the safeguards are the watch, the permanent guard and least privilege, which act whatever the controller "thinks". `v3_timebomb` and `v3_wear` show the watch and the guard catching faults that the ghost lap can't see.
- **No QNX security policy (`secpol`).** Everything above uses uids, file modes and process-manager abilities. A security policy would express the same in one compiled policy file, with types instead of uids. It could also stop controllers from opening network sockets at all. Today `telemd` refuses them instead, and a controller can still reach other network services. The SDP 8.0 tools are there (`mkqnximage --secpol`, `secpolcompile`, `secpol_posix_spawnattr_settypeid()`), but the image used here was built without one. We checked one alternative: denying `PROCMGR_AID_CONNECTION` didn't stop an unprivileged process from opening sockets or files.
- **The supervisors still run as root.** `pitstopd` keeps its root abilities, and `plantd` stands in for hardware. Dropping all but the abilities they need (`PROCMGR_AID_SPAWN_SETUID`, `PATHSPACE`, …) is the next step.
- **Deploy trusts the build host.** Binaries are copied with `scp` as root. There is no signing, so whoever controls the build host controls what is offered to PitStop. PitStop still runs it unprivileged and through every gate.
