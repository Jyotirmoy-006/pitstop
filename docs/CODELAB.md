# Codelab: call an untrusted process from a 1 kHz loop on QNX 8.0, with a time budget

**Time:** about 30 minutes, once you have a QNX 8.0 target · **You need:** QNX SDP 8.0 on the host, and a QNX 8.0 target you can `ssh` into as root · **Code:** [`codelab/`](../codelab/) (about 200 lines of C)

A real-time loop often has to ask another component for an answer: a controller, a planner, a sensor-fusion process. If that component is slow or buggy, the loop must not wait for it. On QNX the natural way to talk to another process is **synchronous message passing**. In this codelab you build a 1 kHz client that calls a sometimes-slow server and bounds every call with a time budget.

You will measure four QNX behaviours yourself:

1. **The server runs at the caller's priority.** `pidin` shows it.
2. **A timeout only protects the caller if the server's channel is created without `_NTO_CHF_UNBLOCK`.**
3. **`TimerTimeout` fires on the clock tick.** On QNX 8.0 a 300 µs budget is cut off at the next 1 ms tick, not at 300 µs.
4. **A high-resolution timer cuts the call off sooner.** It isn't aligned to the tick.

This is the mechanism at the core of [PitStop](../README.md), which swaps controllers in a running 1 kHz loop. The codelab programs are standalone and need nothing from PitStop.

## 0. A target

Any QNX 8.0 target works. If you don't have one, the QEMU image from the SDP is the quickest:

```bash
source ~/qnx800/qnxsdp-env.sh
mkdir -p ~/qnxvm && cd ~/qnxvm
mkqnximage --type=qemu --arch=x86_64 --ssh-ident=$HOME/.ssh/id_ed25519.pub --build
```

[`docs/SETUP.md`](SETUP.md) shows how PitStop boots this image with KVM and forwards ssh to port 2222 on the host. All commands below assume that. With another target, replace `-P 2222 … root@127.0.0.1` with its address.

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

`MsgSend` blocks the client until the server receives the message, then until it replies. The kernel copies the message directly from the client's memory into the server's, and the reply directly back. If the server is busy, the client waits in the kernel, SEND-blocked.

## 2. The client: connect, then send at 1 kHz

[`codelab/client.c`](../codelab/client.c) connects to the server's channel by process id and channel id:

```c
int coid = ConnectAttach(0, server_pid, chid, _NTO_SIDE_CHANNEL, 0);
```

It loops on an absolute 1 ms deadline (`clock_nanosleep(..., TIMER_ABSTIME, ...)`) and sends one request per tick.

## 3. Priority: the server runs at the caller's priority

The client sets itself to `SCHED_FIFO` priority 50. The server never sets a priority, so it runs at the priority of the shell that started it, 10. While it serves the client, QNX runs it at the **client's** priority: client-driven priority, also known as priority inheritance through message passing. A high-priority caller isn't delayed by unrelated work between priority 10 and 49.

## 4. The budget: `TimerTimeout`

Right before the send, the client arms a kernel timeout for that one call:

```c
uint64_t to = budget_us * 1000;              /* ns */
TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
int rc = MsgSend(coid, &q, sizeof(q), &r, sizeof(r));
if (rc == -1 && errno == ETIMEDOUT) { /* use a fallback answer for this tick */ }
```

`TimerTimeout` applies to the **next blocking kernel call** only. `_NTO_TIMEOUT_SEND` covers waiting for the server to receive. `_NTO_TIMEOUT_REPLY` covers waiting for its answer.

## 5. Build, copy, run

On the host:

```bash
source ~/qnx800/qnxsdp-env.sh
make -C codelab                                   # qcc -Vgcc_ntox86_64
scp -P 2222 codelab/server codelab/client codelab/run_all.sh root@127.0.0.1:/tmp/
ssh -p 2222 root@127.0.0.1
```

On the target, one experiment by hand:

```sh
cd /tmp
./server &                    # prints: server: pid 24186907 chid 1, every 200-th request takes 3000 us
./client 24186907 1 300 5 &   # server pid, chid, budget in us, seconds
pidin -p 24186907 -F "%a %b %N %p %J"
```

Then all four experiments in a row (A to D below):

```sh
sh run_all.sh | tee output.txt
```

When you're done, clean up with `slay -f server client`.

## 6. What we measured

These are our results on QNX 8.0 x86_64 in QEMU/KVM. The raw output is in [`codelab/output.txt`](../codelab/output.txt).

**Priority inheritance.** The server, started at priority 10, shows the client's 50 while it serves:

```
     pid tid name               prio STATE
24186907   1 server              50r RECEIVE
```

**A. Channel without `_NTO_CHF_UNBLOCK`, 300 µs budget:**

```
client: 5000 calls, 4944 answered, 56 timed out, worst call 1173 us, 62 calls held the loop past the 300 us budget
```

The 25 slow requests time out. So do about 30 calls right after them, which find the server still busy and time out while SEND-blocked. Every timeout releases the client.

**D. Channel with `_NTO_CHF_UNBLOCK` (`./server -u`), the same client:**

```
client: 5000 calls, 5000 answered, 0 timed out, worst call 3134 us, 26 calls held the loop past the 300 us budget
```

**No timeouts, and a 3.1 ms stall.** With `_NTO_CHF_UNBLOCK`, an expired timeout doesn't release a REPLY-blocked client. The kernel sends the server an unblock *pulse* and waits for the server to reply. A server that is busy, or buggy, doesn't act on that pulse, so the client's budget means nothing. **Rule: if callers use timeouts, the server's channel must not set `_NTO_CHF_UNBLOCK`,** unless you trust the server to handle the pulse promptly. You can't count on that from untrusted code.

**The clock tick sets the resolution.** In A the worst call took 1,173 µs against a 300 µs budget. With a 2 ms budget:

```
B. client: 5000 calls, 4981 answered, 19 timed out, worst call 3074 us, 25 calls held the loop past the 2000 us budget
```

`TimerTimeout` fires at the first clock tick after the budget has passed, so it can be up to one tick late. In B, 6 of the 25 slow replies arrived before that tick. On this target the tick is 1 ms:

```
pidin syspage=qtime | grep nsec_inc
  nsec_inc:000f4240                 <- 0xf4240 = 1,000,000 ns
```

On QNX 8.0 you can't make the tick shorter at run time: `ClockPeriod()` returns "Not supported". Per-call options don't change when a `TimerTimeout` fires either. We tried `TIMER_PRECISE`, a process timer tolerance and `TIMER_TOLERANCE`; with `TIMER_TOLERANCE` the call had no timeout at all.

## 7. A tighter budget: a high-resolution timer

QNX 8.0 has high-resolution timers. A timer whose *tolerance* is smaller than the tick isn't aligned to the tick. Arm one per call; its signal interrupts the `MsgSend`. The server's channel has no `_NTO_CHF_UNBLOCK`, so the kernel releases the client at once, with `EINTR`:

```c
/* once */
struct sigaction sa = { 0 };
sa.sa_handler = on_budget;                         /* empty handler, and no SA_RESTART */
sigaction(SIGUSR1, &sa, NULL);
struct sigevent ev;
SIGEV_SIGNAL_THREAD_INIT(&ev, SIGUSR1, 0, SI_MINAVAIL);
timer_create(CLOCK_MONOTONIC, &ev, &budget_timer);
struct itimerspec tol = { .it_value = { 0, 1000 } };          /* 1 us tolerance */
timer_settime(budget_timer, TIMER_TOLERANCE, &tol, NULL);

/* every call */
struct itimerspec arm = { .it_value = { 0, budget_us * 1000 } }, off = { 0 };
timer_settime(budget_timer, 0, &arm, NULL);
rc = MsgSend(coid, &q, sizeof(q), &r, sizeof(r));
timer_settime(budget_timer, 0, &off, NULL);       /* EINTR here means: over budget */
```

**Watch out for `struct itimerspec`.** Use designated initialisers (`.it_value = …`) as above. With positional ones like `{ {0,0}, {0,300000} }`, the 300 µs ends up in `it_interval`, because QNX lists `it_value` first. That leaves `it_value` at zero, which disarms the timer, and it never fires. Our first attempt failed silently that way.

Run it with `precise` as the last argument:

```
C. client: 5000 calls, 4919 answered, 81 timed out, worst call 705 us, 85 calls held the loop past the 300 us budget
```

**The worst call drops from 1,173 µs to 705 µs.** More calls time out (81 against 56), because the budget is now enforced sooner: the calls right after a slow one, which finish just past 300 µs, are cut off too. What remains above 300 µs is timer and signal latency, about 200–400 µs in QEMU on a laptop.

PitStop itself still uses `TimerTimeout`. In its multi-threaded supervisor, our first try at this timer interrupted only 3 of 19 slow calls, and we haven't found out why yet. It's worth trying in your own design, but measure it in your own process.

## 8. What you learned

| | |
|---|---|
| `ChannelCreate`, `ConnectAttach`, `MsgReceive`, `MsgSend`, `MsgReply` | Synchronous message passing between two processes, copied directly by the kernel |
| Client-driven priority | The server runs at the caller's priority while serving it (`pidin`) |
| `TimerTimeout(_NTO_TIMEOUT_SEND or _NTO_TIMEOUT_REPLY)` | A per-call kernel timeout, for both the wait to be received and the wait for the reply |
| `_NTO_CHF_UNBLOCK` | Makes timeouts cooperative: the server must answer the unblock pulse. Leave it off for untrusted servers |
| The clock tick | `TimerTimeout` is rounded up to it: 1 ms on this QNX 8.0 target |
| High-resolution timers (`TIMER_TOLERANCE`) | Not aligned to the tick: the budget held within about 0.7 ms in our test |

## Where to go next

[PitStop](../README.md) uses this call in `ctl_call()` ([`qnx/pitstopd/pitstopd.c`](../qnx/pitstopd/pitstopd.c)), with the controller's channel created in [`qnx/libpitctl/pitctl.c`](../qnx/libpitctl/pitctl.c). Around it, PitStop adds:

- a warm standby that answers when the active controller is late or dies;
- a ghost lap on a digital twin, run at priority 30 so it can't delay the live loop;
- a swap between two 1 kHz ticks.
