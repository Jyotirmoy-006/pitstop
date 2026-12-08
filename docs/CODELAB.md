# Codelab: call an untrusted process from a 1 kHz loop on QNX 8.0, with a time budget

**Time:** about 30 minutes · **You need:** QNX SDP 8.0 and a QNX 8.0 target (the QEMU x86_64 image from `mkqnximage` works) · **Code:** [`codelab/`](../codelab/)

A real-time loop often has to ask another component for an answer: a controller, a planner, a sensor-fusion process. If that component is slow, or has a bug, the loop must not wait for it. On QNX the natural way to talk to another process is **synchronous message passing**. In this codelab you build a 1 kHz client that calls a sometimes-slow server and bounds every call with a kernel timeout.

On the way you will see three QNX behaviours in your own measurements:

1. **The server inherits the caller's priority.** `pidin` shows it.
2. **A timeout only protects you if the server's channel is created without `_NTO_CHF_UNBLOCK`.**
3. **Timeouts fire on the clock tick.** On QNX 8.0 a 300 µs budget is cut off at the next 1 ms tick, not at 300 µs.

This is the core mechanism of [PitStop](../README.md), which swaps controllers in a running 1 kHz loop. The codelab programs are standalone: about 150 lines of C, no PitStop needed.

## 1. The server: a channel and a receive loop

[`codelab/server.c`](../codelab/server.c) creates a channel, prints its process id and channel id, and answers every request. Every 200th request it spins for 3 ms first: that's the bug.

```c
int chid = ChannelCreate(flags);              /* flags = 0, or _NTO_CHF_UNBLOCK with -u */
printf("server: pid %d chid %d\n", getpid(), chid);
for (;;) {
    int rcvid = MsgReceive(chid, &msg, sizeof(msg), NULL);
    if (rcvid == 0) continue;                 /* a pulse, not a request */
    if (++count % every == 0) spin_us(3000);  /* the occasional slow answer */
    rep_t r = { msg.req.n };
    MsgReply(rcvid, 0, &r, sizeof(r));
}
```

`MsgReceive` blocks until a client sends. The client then stays blocked until `MsgReply`. There is no queue and no copy to a buffer in between: the kernel copies the message straight from the client into the server, and the reply straight back.

## 2. The client: connect, then send at 1 kHz

[`codelab/client.c`](../codelab/client.c) connects to the server's channel:

```c
int coid = ConnectAttach(0, server_pid, chid, _NTO_SIDE_CHANNEL, 0);
```

Then it loops on an absolute 1 ms deadline (`clock_nanosleep(..., TIMER_ABSTIME, ...)`) and sends one request per tick with `MsgSend(coid, &q, sizeof(q), &r, sizeof(r))`.

## 3. Priority: the server runs at the caller's priority

The client sets itself to `SCHED_FIFO` priority 50. The server never sets a priority: it starts at the default, 10. While a client is talking to it, the server runs at the **client's** priority. That's QNX's client-driven priority (priority inheritance through message passing). A low-priority client gets a low-priority answer, and a high-priority one isn't delayed by unrelated work at priority 10–49.

## 4. The budget: `TimerTimeout`

Right before the send, the client arms a kernel timeout for that one call:

```c
uint64_t to = budget_us * 1000;              /* ns */
TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
int rc = MsgSend(coid, &q, sizeof(q), &r, sizeof(r));
if (rc == -1 && errno == ETIMEDOUT) { /* use a fallback answer for this tick */ }
```

`TimerTimeout` applies to the **next blocking kernel call** only. `_NTO_TIMEOUT_SEND` covers waiting for the server to receive. `_NTO_TIMEOUT_REPLY` covers waiting for its answer.

## 5. Build and run

On the host:

```bash
source ~/qnx800/qnxsdp-env.sh
make -C codelab                     # qcc -Vgcc_ntox86_64
scp codelab/server codelab/client root@<target>:/tmp/
```

On the target:

```sh
cd /tmp
./server &                          # prints: server: pid 10620954 chid 1, ...
./client 10620954 1 300 5 &         # pid, chid, budget in us, seconds
pidin -p 10620954 -F "%a %b %N %p %J"
```

## 6. What we measured

These are the results on QNX 8.0 x86_64 in QEMU/KVM ([`codelab/output.txt`](../codelab/output.txt)).

**Priority inheritance.** The server, started at priority 10, shows the client's 50 while it serves:

```
     pid tid name               prio STATE
10620954   1 server              50r RECEIVE
```

**Channel without `_NTO_CHF_UNBLOCK`** (`./server`), 300 µs budget:

```
client: 5000 calls, 4933 answered, 67 timed out, worst call 1194 us, 72 calls held the loop past the 300 us budget
```

The 25 slow requests time out. So do about 40 requests right after them, because the server is still busy and the client times out while SEND-blocked. Every one of them releases the client.

**Channel with `_NTO_CHF_UNBLOCK`** (`./server -u`), the same client:

```
client: 5000 calls, 5000 answered, 0 timed out, worst call 3122 us, 26 calls held the loop past the 300 us budget
```

**No timeouts, and a 3.1 ms stall.** With `_NTO_CHF_UNBLOCK`, an expiring timeout doesn't release a REPLY-blocked client. The kernel only sends the server an unblock *pulse* and waits for the server to reply. A server that is busy (or buggy) never reads that pulse, so the client's budget means nothing. **Rule: a channel that real-time callers use with timeouts must not set `_NTO_CHF_UNBLOCK`.** The other option is a server that handles the pulse promptly, which you can't count on from untrusted code.

**The clock tick sets the resolution.** The worst call above took 1,194 µs against a 300 µs budget. With a 2 ms budget:

```
client: 5000 calls, 4979 answered, 21 timed out, worst call 3085 us, 25 calls held the loop past the 2000 us budget
```

The timeout fires at the first **clock tick** after the budget has passed, so it can run up to one tick late. On this target the tick is 1 ms:

```
pidin syspage=qtime | grep nsec_inc
  nsec_inc:000f4240                 <- 0xf4240 = 1,000,000 ns
```

What we tried, and what we found:
- **`ClockPeriod()`** to shorten the tick returns "Not supported" on QNX 8.0.
- **`TIMER_PRECISE`** on the timeout, a fine process timer tolerance (`procmgr_timer_tolerance`), and **`TIMER_TOLERANCE`** with `TimerTimeout` didn't make the timeout fire earlier in our tests. With `TIMER_TOLERANCE`, the call had no timeout at all.
- **A high-resolution timer** from `timer_create` that signals the waiting thread didn't cut the call short either. We haven't found out why.

**Design accordingly.** Treat a `TimerTimeout` budget as "at most budget + one tick". Size the loop so that fits. Answer from a fallback once the call returns `ETIMEDOUT`.

## 7. What you learned

| | |
|---|---|
| `ChannelCreate`, `ConnectAttach`, `MsgReceive`, `MsgSend`, `MsgReply` | Synchronous message passing between two processes, with no buffer in between |
| Client-driven priority | The server runs at the caller's priority while serving it (`pidin`) |
| `TimerTimeout(_NTO_TIMEOUT_SEND \| _NTO_TIMEOUT_REPLY)` | A per-call kernel timeout, for both waiting to be received and waiting for the reply |
| `_NTO_CHF_UNBLOCK` | Makes timeouts cooperative: the server must reply to the unblock pulse. Leave it off for untrusted servers |
| The clock tick | Timeouts are rounded up to it: 1 ms on this QNX 8.0 target |

## Where to go next

[PitStop](../README.md) uses exactly this call: `ctl_call()` in [`qnx/pitstopd/pitstopd.c`](../qnx/pitstopd/pitstopd.c), with the channel created in [`qnx/libpitctl/pitctl.c`](../qnx/libpitctl/pitctl.c). It adds:
- a warm standby that answers when the active controller times out or dies;
- a ghost lap on a digital twin, run at priority 30 so it can't delay the live loop;
- a swap between two 1 kHz ticks.
