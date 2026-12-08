/*
 * telemd - low-priority web front end for PitStop, running on QNX.
 *
 *   GET  /            dashboard (static file from the www directory)
 *   GET  /events      Server-Sent Events, 30 frames/s, JSON telemetry from shared memory
 *   GET  /api/status  plain-text status (same as: cat /dev/pitstop)
 *   POST /api/cmd     body is one command line, written to /dev/pitstop
 *
 * It runs at priority 25, below the live loop (60) and the shadow pipeline (30), and only
 * reads shared memory, so a browser can never disturb the robot.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <grp.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>

#include "../common/pitstop_proto.h"
#include "../common/pitstop_telem.h"
#include "../common/rtutil.h"

#define MAXCLI 16
#define TELEMD_PRIO 25

typedef struct {
    int fd;
    int sse;
    int local;          /* connected from the target itself: may read, never command */
    uint64_t ev_seen;
    size_t rlen;
    char rbuf[12288];
} client_t;

static client_t cli[MAXCLI];
static const pit_telem_t *T;
static char wwwdir[256] = "/data/pitstop/www";
static int demo_mode;
static unsigned local_refused;   /* commands refused from processes on the target */

/* put a refused local command in the flight recorder (at most once a second) */
static void report_local(const char *path)
{
    static uint64_t last_ns;
    uint64_t now = rt_now_ns();
    if (now - last_ns < 1000000000ULL) {
        return;
    }
    last_ns = now;
    char line[96];
    int n = snprintf(line, sizeof(line), "secnote a process on the target tried POST %.24s; refused (%u so far)",
                     path, local_refused);
    int d = open(PITSTOP_DEV, O_WRONLY);
    if (d >= 0) {
        if (write(d, line, (size_t)n) < 0) {
            /* nothing more to do: the HTTP client already got its 403 */
        }
        close(d);
    }
}          /* -d: allow the demo's fault-injection commands over HTTP */

/* Fault injection exists for the demo (kill a controller, disarm the safety net, the naive
 * restart baseline, the CPU storm). A deployment runs telemd without -d, and then these are
 * refused here, before they reach /dev/pitstop. */
static int demo_only(const char *line)
{
    static const char *const cmds[] = { "kill", "safety", "naive", "load", "crash" };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        size_t n = strlen(cmds[i]);
        if (strncmp(line, cmds[i], n) == 0 && (line[n] == ' ' || line[n] == '\0')) {
            return 1;
        }
    }
    return 0;
}

/*
 * AI pit crew mailbox. The language model and the QNX compiler run on the development host
 * (build server); QNX stays the hub. The dashboard queues a goal here, the host tool polls for
 * it, reports progress back, and posts the code it generates so the dashboard can show it.
 */
#define AI_Q      4
#define AI_GOAL   200
#define AI_CODE   8192
static struct {
    char q[AI_Q][AI_GOAL];
    unsigned qh, qt;
    char state[16], goal[AI_GOAL], model[40], msg[200], name[24], result[200];
    int attempt, max;
    unsigned seq;
    uint64_t host_seen_ns;
    char code[AI_CODE];
    size_t code_len;
    unsigned code_seq;
} ai = { .state = "idle" };

/* copy printable ASCII (plus \n and \t when multiline) into dst; -1 if anything else */
static int copy_clean(char *dst, size_t cap, const char *src, size_t len, int multiline)
{
    if (len >= cap) {
        return -1;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)src[i];
        int ok = (ch >= 0x20 && ch <= 0x7e) || (multiline && (ch == '\n' || ch == '\t' || ch == '\r'));
        if (!ok) {
            return -1;
        }
        dst[i] = (char)ch;
    }
    dst[len] = '\0';
    return 0;
}

static void cli_close(client_t *c)
{
    if (c->fd >= 0) {
        close(c->fd);
    }
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

static int write_all(int fd, const char *p, size_t n)
{
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static void reply(int fd, const char *status, const char *ctype, const char *body, size_t blen)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-cache\r\nConnection: close\r\n\r\n",
                     status, ctype, blen);
    write_all(fd, hdr, (size_t)n);
    if (blen) {
        write_all(fd, body, blen);
    }
}

static void serve_file(int fd, const char *name, const char *ctype)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", wwwdir, name);
    int f = open(path, O_RDONLY);
    struct stat sb;
    if (f < 0 || fstat(f, &sb) != 0 || sb.st_size > 4 * 1024 * 1024) {
        if (f >= 0) {
            close(f);
        }
        reply(fd, "404 Not Found", "text/plain", "not found\n", 10);
        return;
    }
    char *buf = malloc((size_t)sb.st_size + 1);
    ssize_t r = buf ? read(f, buf, (size_t)sb.st_size) : -1;
    close(f);
    if (r < 0) {
        free(buf);
        reply(fd, "500 Internal Server Error", "text/plain", "read error\n", 11);
        return;
    }
    reply(fd, "200 OK", ctype, buf, (size_t)r);
    free(buf);
}

static void do_cmd(int fd, const char *body, size_t len)
{
    char line[96];
    if (len == 0 || len >= sizeof(line)) {
        reply(fd, "400 Bad Request", "text/plain", "bad command\n", 12);
        return;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)body[i];
        if (ch < 0x20 || ch > 0x7e) {      /* printable ASCII only */
            reply(fd, "400 Bad Request", "text/plain", "bad command\n", 12);
            return;
        }
        line[i] = (char)ch;
    }
    line[len] = '\0';
    if (strncmp(line, "register", 8) == 0 || strncmp(line, "secnote", 7) == 0) {
        /* only controllers register; only telemd itself writes security notes */
        reply(fd, "403 Forbidden", "text/plain", "forbidden\n", 10);
        return;
    }
    if (!demo_mode && demo_only(line)) {
        static const char msg[] = "fault injection is only enabled in demo mode (telemd -d)\n";
        reply(fd, "403 Forbidden", "text/plain", msg, sizeof(msg) - 1);
        return;
    }
    int d = open(PITSTOP_DEV, O_WRONLY);
    if (d < 0 || write(d, line, len) != (ssize_t)len) {
        const char *e = strerror(errno);
        if (d >= 0) {
            close(d);
        }
        reply(fd, "409 Conflict", "text/plain", e, strlen(e));
        return;
    }
    close(d);
    reply(fd, "200 OK", "text/plain", "ok\n", 3);
}

static void do_status(int fd)
{
    char buf[1100];
    int d = open(PITSTOP_DEV, O_RDONLY);
    ssize_t n = d >= 0 ? read(d, buf, sizeof(buf)) : -1;
    if (d >= 0) {
        close(d);
    }
    if (n < 0) {
        reply(fd, "503 Service Unavailable", "text/plain", "pitstopd not running\n", 21);
        return;
    }
    reply(fd, "200 OK", "text/plain", buf, (size_t)n);
}

/* ---------------------------------------------------------------- AI pit crew mailbox */
static size_t json_str(char *o, size_t cap, const char *s, size_t maxlen);
static void ai_goal(int fd, const char *body, size_t len)
{
    char g[AI_GOAL];
    if (len == 0 || copy_clean(g, sizeof(g), body, len, 0) != 0) {
        reply(fd, "400 Bad Request", "text/plain", "goal: 1-199 printable characters\n", 33);
        return;
    }
    if (ai.qh - ai.qt >= AI_Q) {
        reply(fd, "409 Conflict", "text/plain", "pit crew queue full\n", 20);
        return;
    }
    memcpy(ai.q[ai.qh % AI_Q], g, sizeof(g));
    ai.qh++;
    reply(fd, "200 OK", "text/plain", "queued\n", 7);
}

static void ai_next(int fd)
{
    ai.host_seen_ns = rt_now_ns();
    if (ai.qh == ai.qt) {
        reply(fd, "204 No Content", "text/plain", "", 0);
        return;
    }
    char *g = ai.q[ai.qt % AI_Q];
    ai.qt++;
    reply(fd, "200 OK", "text/plain", g, strlen(g));
}

/* body: key=value lines; unknown keys ignored */
static void ai_status(int fd, const char *body, size_t len)
{
    char buf[1024];
    if (copy_clean(buf, sizeof(buf), body, len, 1) != 0) {
        reply(fd, "400 Bad Request", "text/plain", "bad status\n", 11);
        return;
    }
    ai.host_seen_ns = rt_now_ns();
    for (char *line = strtok(buf, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char *eq = strchr(line, '=');
        if (eq == NULL) {
            continue;
        }
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (strcmp(k, "state") == 0) snprintf(ai.state, sizeof(ai.state), "%s", v);
        else if (strcmp(k, "goal") == 0) snprintf(ai.goal, sizeof(ai.goal), "%s", v);
        else if (strcmp(k, "model") == 0) snprintf(ai.model, sizeof(ai.model), "%s", v);
        else if (strcmp(k, "msg") == 0) snprintf(ai.msg, sizeof(ai.msg), "%s", v);
        else if (strcmp(k, "name") == 0) snprintf(ai.name, sizeof(ai.name), "%s", v);
        else if (strcmp(k, "result") == 0) snprintf(ai.result, sizeof(ai.result), "%s", v);
        else if (strcmp(k, "attempt") == 0) ai.attempt = atoi(v);
        else if (strcmp(k, "max") == 0) ai.max = atoi(v);
    }
    ai.seq++;
    reply(fd, "200 OK", "text/plain", "ok\n", 3);
}

static void ai_code_post(int fd, const char *body, size_t len)
{
    if (copy_clean(ai.code, sizeof(ai.code), body, len, 1) != 0) {
        ai.code[0] = '\0';
        ai.code_len = 0;
        reply(fd, "400 Bad Request", "text/plain", "code: printable text up to 8 KB\n", 32);
        return;
    }
    ai.code_len = len;
    ai.code_seq++;
    reply(fd, "200 OK", "text/plain", "ok\n", 3);
}

static size_t json_ai(char *o, size_t cap)
{
    uint64_t now = rt_now_ns();
    long host_age = ai.host_seen_ns ? (long)((now - ai.host_seen_ns) / 1000000ULL) : -1;
    size_t n = (size_t)snprintf(o, cap, ",\"ai\":{\"st\":");
    n += json_str(o + n, cap - n, ai.state, sizeof(ai.state));
    n += (size_t)snprintf(o + n, cap - n, ",\"goal\":");
    n += json_str(o + n, cap - n, ai.goal, sizeof(ai.goal));
    n += (size_t)snprintf(o + n, cap - n, ",\"model\":");
    n += json_str(o + n, cap - n, ai.model, sizeof(ai.model));
    n += (size_t)snprintf(o + n, cap - n, ",\"msg\":");
    n += json_str(o + n, cap - n, ai.msg, sizeof(ai.msg));
    n += (size_t)snprintf(o + n, cap - n, ",\"name\":");
    n += json_str(o + n, cap - n, ai.name, sizeof(ai.name));
    n += (size_t)snprintf(o + n, cap - n, ",\"res\":");
    n += json_str(o + n, cap - n, ai.result, sizeof(ai.result));
    n += (size_t)snprintf(o + n, cap - n,
                          ",\"at\":%d,\"mx\":%d,\"seq\":%u,\"cseq\":%u,\"host\":%ld,\"q\":%u}",
                          ai.attempt, ai.max, ai.seq, ai.code_seq, host_age, ai.qh - ai.qt);
    return n;
}

/* case-insensitive header lookup in [buf, end); returns a pointer to the value. Only real
 * header lines count: the name must start a line after the request line, so a query string
 * like "/api/cmd?x-pitstop:" can't fake a header. */
static const char *find_header(const char *buf, const char *end, const char *name)
{
    size_t nl = strlen(name);
    const char *p = strstr(buf, "\r\n");          /* end of the request line */
    while (p != NULL && p + 2 + nl <= end) {
        p += 2;                                   /* start of a header line */
        size_t i = 0;
        while (i < nl) {
            char a = p[i];
            if (a >= 'A' && a <= 'Z') {
                a = (char)(a - 'A' + 'a');
            }
            if (a != name[i]) {
                break;
            }
            i++;
        }
        if (i == nl) {
            return p + nl;
        }
        p = strstr(p, "\r\n");
    }
    return NULL;
}

/* returns 1 if the connection stays open as an SSE stream */
static int handle_request(client_t *c)
{
    char *end = strstr(c->rbuf, "\r\n\r\n");
    if (end == NULL) {
        return 2;   /* need more data */
    }
    char method[8] = "", path[128] = "";
    sscanf(c->rbuf, "%7s %127s", method, path);
    char *query = strchr(path, '?');      /* route on the path only: "/?cell" serves "/" */
    if (query) {
        *query = '\0';
    }
    size_t hlen = (size_t)(end + 4 - c->rbuf);

    if (strcmp(method, "GET") == 0) {
        if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
            serve_file(c->fd, "index.html", "text/html; charset=utf-8");
        } else if (strcmp(path, "/events") == 0) {
            const char *h = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                            "Cache-Control: no-cache\r\nConnection: keep-alive\r\n\r\n";
            write_all(c->fd, h, strlen(h));
            c->sse = 1;
            c->ev_seen = T->ev_head > 20 ? T->ev_head - 20 : 0;
            fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL) | O_NONBLOCK);
            return 1;
        } else if (strcmp(path, "/api/status") == 0) {
            do_status(c->fd);
        } else if (strcmp(path, "/api/ai/next") == 0) {
            ai_next(c->fd);
        } else if (strcmp(path, "/api/ai/code") == 0) {
            reply(c->fd, "200 OK", "text/plain; charset=utf-8", ai.code, ai.code_len);
        } else {
            reply(c->fd, "404 Not Found", "text/plain", "not found\n", 10);
        }
        return 0;
    }
    if (strcmp(method, "POST") == 0 &&
        (strcmp(path, "/api/cmd") == 0 || strncmp(path, "/api/ai/", 8) == 0)) {
        size_t clen = 0;
        const char *cl = find_header(c->rbuf, end, "content-length:");
        if (cl) {
            clen = (size_t)strtoul(cl, NULL, 10);
        }
        if (clen > sizeof(c->rbuf) - hlen - 1) {
            reply(c->fd, "413 Payload Too Large", "text/plain", "too large\n", 10);
            return 0;
        }
        if (c->rlen < hlen + clen) {
            return 2;
        }
        /* A browser only sends a custom header from our own page (cross-site requests with one
         * need a CORS preflight, which telemd never grants), so another web site open in the
         * same browser can't post commands to the robot. */
        if (c->local) {
            /* a process on the target (a controller, or anything that got code execution) must
             * not be able to command the robot through the dashboard */
            static const char msg[] = "commands are not accepted from processes on the target\n";
            reply(c->fd, "403 Forbidden", "text/plain", msg, sizeof(msg) - 1);
            local_refused++;
            report_local(path);
            return 0;
        }
        if (find_header(c->rbuf, end, "x-pitstop:") == NULL) {
            static const char msg[] = "missing X-PitStop header\n";
            reply(c->fd, "403 Forbidden", "text/plain", msg, sizeof(msg) - 1);
            return 0;
        }
        const char *body = c->rbuf + hlen;
        if (strcmp(path, "/api/cmd") == 0) {
            do_cmd(c->fd, body, clen);
        } else if (strcmp(path, "/api/ai/goal") == 0) {
            ai_goal(c->fd, body, clen);
        } else if (strcmp(path, "/api/ai/status") == 0) {
            ai_status(c->fd, body, clen);
        } else if (strcmp(path, "/api/ai/code") == 0) {
            ai_code_post(c->fd, body, clen);
        } else {
            reply(c->fd, "404 Not Found", "text/plain", "not found\n", 10);
        }
        return 0;
    }
    reply(c->fd, "405 Method Not Allowed", "text/plain", "no\n", 3);
    return 0;
}

/* ---------------------------------------------------------------- telemetry -> JSON */
static void read_live(telem_live_t *o)
{
    for (int i = 0; i < 100; i++) {
        uint32_t s1 = T->live.seq;
        if (s1 & 1) {
            continue;
        }
        __sync_synchronize();
        memcpy(o, (const void *)&T->live, sizeof(*o));
        __sync_synchronize();
        if (T->live.seq == s1) {
            return;
        }
    }
}

static void read_sh(telem_shadow_t *o)
{
    for (int i = 0; i < 100; i++) {
        uint32_t s1 = T->sh.seq;
        if (s1 & 1) {
            continue;
        }
        __sync_synchronize();
        memcpy(o, (const void *)&T->sh, sizeof(*o));
        __sync_synchronize();
        if (T->sh.seq == s1) {
            return;
        }
    }
}

static size_t json_str(char *o, size_t cap, const char *s, size_t maxlen)
{
    size_t n = 0;
    if (cap < 3) {
        return 0;
    }
    o[n++] = '"';
    for (size_t i = 0; i < maxlen && s[i] && n + 7 < cap; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '"' || ch == '\\') {
            o[n++] = '\\';
            o[n++] = (char)ch;
        } else if (ch < 0x20) {
            n += (size_t)snprintf(o + n, cap - n, "\\u%04x", ch);
        } else {
            o[n++] = (char)ch;
        }
    }
    o[n++] = '"';
    o[n] = '\0';
    return n;
}

static size_t json_ctl(char *o, size_t cap, int has, const telem_ctl_t *c)
{
    if (!has) {
        return (size_t)snprintf(o, cap, "null");
    }
    size_t n = (size_t)snprintf(o, cap, "{\"n\":");
    n += json_str(o + n, cap - n, c->name, sizeof(c->name));
    n += (size_t)snprintf(o + n, cap - n, ",\"v\":");
    n += json_str(o + n, cap - n, c->version, sizeof(c->version));
    n += (size_t)snprintf(o + n, cap - n,
                          ",\"pid\":%d,\"calls\":%u,\"miss\":%u,\"lat\":%.1f,\"latmax\":%.1f}",
                          (int)c->pid, c->calls, c->misses, c->lat_last_us, c->lat_max_us);
    return n;
}

static size_t build_frame(char *o, size_t cap, uint64_t *ev_seen)
{
    telem_live_t L;
    telem_shadow_t S;
    read_live(&L);
    read_sh(&S);
    size_t n = (size_t)snprintf(o, cap,
        "data: {\"tick\":%llu,\"t\":%.3f,\"x\":%.4f,\"xd\":%.4f,\"th\":%.5f,\"thd\":%.4f,"
        "\"f\":%.3f,\"fallen\":%u,\"src\":%d,\"jit\":%.1f,\"jitmax\":%.1f,\"lat\":%.1f,"
        "\"p99\":%.1f,\"latmax\":%.1f,\"miss\":%u,\"fo\":%u,\"rb\":%u,\"safety\":%u,"
        "\"watch\":%u,\"wp\":%.3f,\"unc\":%u,"
        "\"jp50\":%.0f,\"jp99\":%.0f,\"jp999\":%.0f,\"jall\":%.0f,\"stalls\":%u,"
        "\"gd\":%u,\"pstale\":%llu,\"pcut\":%llu,\"pcutall\":%llu,\"fpk\":%.2f,\"lp99\":%.0f,\"lmax\":%.0f,\"act\":",
        (unsigned long long)L.tick, L.t, L.s.x, L.s.xd, L.s.th, L.s.thd, L.force, L.fallen,
        L.source, L.jitter_us, L.jitter_max_us, L.lat_us, L.lat_p99_us, L.lat_max_us,
        L.misses_total, L.failovers, L.rollbacks, L.safety_on, L.watch, L.watch_progress,
        L.uncontrolled_ticks, L.jit_p50_us, L.jit_p99_us, L.jit_p999_us, L.jit_all_max_us,
        L.stalls, L.guards, (unsigned long long)L.plant_stale, (unsigned long long)L.plant_cut,
        (unsigned long long)L.plant_cut_total,
        L.force_peak, L.loop_p99_us, L.loop_max_us);
    n += json_ctl(o + n, cap - n, (int)L.has_active, &L.active);
    n += (size_t)snprintf(o + n, cap - n, ",\"sb\":");
    n += json_ctl(o + n, cap - n, (int)L.has_standby, &L.standby);
    n += (size_t)snprintf(o + n, cap - n, ",\"ph\":%d,\"pp\":%.3f,\"cand\":", S.phase, S.progress);
    n += json_ctl(o + n, cap - n, (int)S.has_cand, &S.cand);
    n += (size_t)snprintf(o + n, cap - n,
        ",\"ghost\":{\"on\":%u,\"t\":%.3f,\"x\":%.4f,\"th\":%.5f,\"f\":%.3f,\"max\":%.2f,\"len\":%.0f,\"spd\":%u,\"stg\":%u},"
        "\"prom\":%u,\"rej\":%u,\"load\":%u,\"gap\":%.0f",
        S.ghost_on, S.ghost_t, S.ghost.x, S.ghost.th, S.ghost_force, S.ghost_max_tilt_deg,
        S.ghost_len, S.ghost_speed, S.ghost_stage,
        S.promotions, S.rejects, S.load_on, S.naive_gap_ms);
    n += json_ai(o + n, cap - n);
    n += (size_t)snprintf(o + n, cap - n, ",\"ev\":[");

    uint64_t head = T->ev_head;
    uint64_t from = *ev_seen;
    if (from > head) {
        from = 0;               /* pitstopd was restarted: its event counter started again */
    }
    if (head - from > 16) {
        from = head - 16;
    }
    int first = 1;
    for (uint64_t i = from; i < head && n + 300 < cap; i++) {
        telem_event_t e;
        memcpy(&e, (const void *)&T->ev[i % TELEM_EVENTS], sizeof(e));
        if (e.seq != i + 1) {
            continue;
        }
        n += (size_t)snprintf(o + n, cap - n, "%s{\"s\":%llu,\"t\":%.3f,\"l\":%d,\"m\":",
                              first ? "" : ",", (unsigned long long)e.seq, e.t, e.level);
        n += json_str(o + n, cap - n, e.text, sizeof(e.text));
        n += (size_t)snprintf(o + n, cap - n, "}");
        first = 0;
    }
    *ev_seen = head;
    n += (size_t)snprintf(o + n, cap - n, "]}\n\n");
    return n;
}

int main(int argc, char **argv)
{
    int port = 8080, opt;
    while ((opt = getopt(argc, argv, "p:w:d")) != -1) {
        if (opt == 'p') port = atoi(optarg);
        if (opt == 'w') snprintf(wwwdir, sizeof(wwwdir), "%s", optarg);
        if (opt == 'd') demo_mode = 1;
    }
    signal(SIGPIPE, SIG_IGN);
    rt_set_prio(TELEMD_PRIO);

    int sfd = -1;
    for (int i = 0; i < 100 && sfd < 0; i++) {
        sfd = shm_open(PITSTOP_SHM, O_RDONLY, 0);
        if (sfd < 0) {
            usleep(100000);
        }
    }
    if (sfd < 0) {
        perror("telemd: shm_open (is pitstopd running?)");
        return EXIT_FAILURE;
    }
    T = mmap(NULL, sizeof(pit_telem_t), PROT_READ, MAP_SHARED, sfd, 0);
    close(sfd);
    if (T == MAP_FAILED || T->magic != TELEM_MAGIC || T->size != sizeof(pit_telem_t)) {
        fprintf(stderr, "telemd: telemetry layout mismatch\n");
        return EXIT_FAILURE;
    }

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (ls < 0 || bind(ls, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(ls, 8) != 0) {
        perror("telemd: listen");
        return EXIT_FAILURE;
    }
    for (int i = 0; i < MAXCLI; i++) {
        cli[i].fd = -1;
    }
    /* Least privilege: everything that needed root is done (shared memory mapped, port bound).
     * From here on telemd is an unprivileged process in the operators' group, which is what
     * lets it write commands to /dev/pitstop. A bug in the HTTP code can't open the actuator. */
    if (getuid() == 0) {
        if (setgroups(0, NULL) != 0 || setgid(PIT_OPS_GID) != 0 || setuid(PIT_WEB_UID) != 0) {
            perror("telemd: dropping root");
            return EXIT_FAILURE;
        }
    }
    printf("telemd: dashboard on port %d (prio %d, uid %d, %s mode)\n", port, TELEMD_PRIO,
           (int)getuid(), demo_mode ? "demo" : "operator");
    fflush(stdout);

    static char frame[16384];
    uint64_t next_ns = rt_now_ns();
    for (;;) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(ls, &rf);
        int maxfd = ls;
        for (int i = 0; i < MAXCLI; i++) {
            if (cli[i].fd >= 0 && !cli[i].sse) {
                FD_SET(cli[i].fd, &rf);
                if (cli[i].fd > maxfd) maxfd = cli[i].fd;
            }
        }
        uint64_t now = rt_now_ns();
        uint64_t wait_ns = next_ns > now ? next_ns - now : 0;
        struct timeval tv = { (time_t)(wait_ns / 1000000000ULL), (long)((wait_ns % 1000000000ULL) / 1000) };
        int nr = select(maxfd + 1, &rf, NULL, NULL, &tv);

        if (nr > 0 && FD_ISSET(ls, &rf)) {
            struct sockaddr_in peer, self;
            socklen_t pl = sizeof(peer), sl = sizeof(self);
            int cfd = accept(ls, (struct sockaddr *)&peer, &pl);
            if (cfd >= 0) {
                /* the operator's browser and host tools come in through the VM's port forward,
                 * from another address. A connection whose source is this machine (loopback, or
                 * our own address) comes from a process on the target, e.g. a controller. */
                int local = getsockname(cfd, (struct sockaddr *)&self, &sl) != 0 ||
                            (ntohl(peer.sin_addr.s_addr) >> 24) == 127 ||
                            peer.sin_addr.s_addr == self.sin_addr.s_addr;
                int placed = 0;
                for (int i = 0; i < MAXCLI && !placed; i++) {
                    if (cli[i].fd < 0) {
                        memset(&cli[i], 0, sizeof(cli[i]));
                        cli[i].fd = cfd;
                        cli[i].local = local;
                        placed = 1;
                    }
                }
                if (!placed) {
                    close(cfd);
                }
            }
        }
        for (int i = 0; nr > 0 && i < MAXCLI; i++) {
            client_t *c = &cli[i];
            if (c->fd < 0 || c->sse || !FD_ISSET(c->fd, &rf)) {
                continue;
            }
            ssize_t r = read(c->fd, c->rbuf + c->rlen, sizeof(c->rbuf) - 1 - c->rlen);
            if (r <= 0) {
                cli_close(c);
                continue;
            }
            c->rlen += (size_t)r;
            c->rbuf[c->rlen] = '\0';
            int res = handle_request(c);
            if (res == 0 || (res == 2 && c->rlen >= sizeof(c->rbuf) - 1)) {
                cli_close(c);
            }
        }

        now = rt_now_ns();
        if (now >= next_ns) {
            next_ns = now + 33000000ULL;    /* ~30 frames per second */
            for (int i = 0; i < MAXCLI; i++) {
                client_t *c = &cli[i];
                if (c->fd < 0 || !c->sse) {
                    continue;
                }
                size_t n = build_frame(frame, sizeof(frame), &c->ev_seen);
                ssize_t w = write(c->fd, frame, n);
                if (w != (ssize_t)n) {       /* slow or gone browser: drop it */
                    cli_close(c);
                }
            }
        }
    }
    return EXIT_SUCCESS;
}
