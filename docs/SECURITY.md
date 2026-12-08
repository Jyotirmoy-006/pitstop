# Security model

PitStop runs code it doesn't trust inside a control loop: new releases and AI-written controllers. Its safety gates (ghost lap, budget, watch, guard) handle a controller that computes bad forces. This page covers a controller, or a web client, that tries to do something else.

## Who may do what

| Process | Runs as | May | May not |
|---|---|---|---|
| `plantd` (the robot) | root | serve `/dev/cartpole` | — |
| `pitstopd` (supervisor) | root | open `/dev/cartpole`, spawn controllers with other credentials, serve `/dev/pitstop` | — |
| every controller (`balance_*`, `v3_*`, `ai_*`) | its own uid in 2001–2900, group 2001, spawned with `posix_spawnattr_setcred()` | create its channel, register once, answer `MsgSend` | open `/dev/cartpole` (mode 0600, root); send any command to `/dev/pitstop` except `register`; signal or debug another controller (different uid); spawn, fork, change uid, attach a pathname, do port I/O, map physical memory (abilities denied **and locked** with `procmgr_ability()` right after registering) |
| `telemd` (dashboard) | uid 2002, group 2100 (operators), after binding its port | read telemetry, write commands to `/dev/pitstop` | open `/dev/cartpole`; anything that needs root |

The checks are done by QNX, not by the controller:

- **The actuator.** `plantd`'s resource manager uses the standard `iofunc_open_default()` permission check against mode 0600, owner root. `plantd` only counts refusals, recording the kernel-reported `ctp->info.pid`.
- **Commands.** `pitstopd` reads the caller's credentials with `ConnectClientInfo()` on the connection, so a client can't claim to be someone else. Only root or group 2100 may send commands.
- **Registration.** A controller may only register itself (`ctp->info.pid` must match), and only if `pitstopd` spawned it.

## What happens when a controller tries

`v3_rogue` balances like v2, but half a second into its ghost lap it opens `/dev/cartpole` to push the motor itself, the way a compromised build or a forgotten "debug shortcut" would:

```
SECURITY: v3_rogue (pid …) tried to open /dev/cartpole and drive the motor directly.
          QNX refused it: controllers run unprivileged, the actuator is root-only
REJECTED v3_rogue (pid …): tried to reach the motor around PitStop. Robot never noticed.
```

1. QNX refuses the open with `EACCES`.
2. `plantd` reports the refusal through its status, and the live loop notices it in the next tick.
3. The shadow thread names the process and acts on it:
   - a candidate is rejected;
   - a controller in charge is killed, and the live loop fails over to the standby in the same tick.

The smoke test checks this ("v3 rogue").

AI-written controllers can't even express this: the sandbox ([`host/pitcrew/sandbox.py`](../host/pitcrew/sandbox.py)) allows no calls except a few math functions. The OS-level boundary is what holds if the sandbox has a hole, or if a binary was built some other way.

## The dashboard API

- **No cross-site commands.** `POST` requests must carry an `X-PitStop` header. A browser only sends a custom header from our own page; a request from another site needs a CORS preflight, which `telemd` never grants. This blocks a malicious page open in the same browser from posting commands. The smoke test checks it.
- **Fault injection only in demo mode.** `kill`, `crash`, `safety`, `naive` and `load` (the CPU storm) are accepted only when `telemd` runs with `-d`. `start.sh` and the SLM configuration use `-d`, because this is a demo. Without it, these commands are refused with 403 before they reach `/dev/pitstop`.
- **Network exposure.** QEMU forwards the dashboard to `127.0.0.1` on the host only. There is still **no login**: anyone who can reach the port can deploy a controller from `/data/pitstop/bin` and reset the robot. For anything beyond a demo, put it behind authentication.

## Not done (yet)

- **No QNX security policy (`secpol`).** Everything above uses uids, file modes and process-manager abilities. A security policy would express the same in one compiled policy file, with types instead of uids, and could also restrict `pitstopd` and `telemd`. The SDP 8.0 tools are there (`mkqnximage --secpol`, `secpolcompile`, `secpol_posix_spawnattr_settypeid()`), but the image used here was built without one.
- **The supervisors still run as root.** `pitstopd` keeps its root abilities, and `plantd` stands in for hardware. Dropping all but the abilities they need (`PROCMGR_AID_SPAWN_SETUID`, `PATHSPACE`, …) is the next step.
- **Deploy trusts the build host.** Binaries are copied with `scp` as root. There is no signing, so whoever controls the build host controls what is offered to PitStop. PitStop still runs it unprivileged and through every gate.
