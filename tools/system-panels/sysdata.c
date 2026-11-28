/*
 * sysdata.c - implementation of sysdata.h (A2). See sysdata.h for the
 * contract. Provenance: parsing rules derived from
 * tools/core-utils/au-system.c (au-system 0.1.0, sha256 453570b5...);
 * function names in "from au-system: X" comments refer to that file.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "sysdata.h"

#ifndef SP_INTERNAL
#define SP_INTERNAL static
#endif

/* ------------------------------------------------------------ basics --- */

static sp_u64 sp_none(void) { sp_u64 r = {0, 0}; return r; }
static sp_u64 sp_val(uint64_t v) { sp_u64 r = {v, 1}; return r; }

/* from au-system: parse_u64 (no sign, ERANGE -> unavailable) */
SP_INTERNAL sp_u64 sp_parse_u64(const char *s, char **endp, int base)
{
    sp_u64 r = {0, 0};
    while (*s == ' ' || *s == '\t') s++;
    if (!(base == 16 ? isxdigit((unsigned char)*s) : isdigit((unsigned char)*s))) {
        if (endp) *endp = (char *)s;
        return r;
    }
    errno = 0;
    char *e;
    unsigned long long v = strtoull(s, &e, base);
    if (endp) *endp = e;
    if (errno == ERANGE) return r;
    r.v = (uint64_t)v; r.ok = 1;
    return r;
}

/* from au-system: mul_u64 */
static sp_u64 sp_mul(sp_u64 a, uint64_t m)
{
    if (!a.ok) return a;
    if (m && a.v > UINT64_MAX / m) return sp_none();
    a.v *= m;
    return a;
}

static sp_u64 sp_add(sp_u64 a, sp_u64 b)
{
    if (!a.ok || !b.ok || a.v > UINT64_MAX - b.v) return sp_none();
    a.v += b.v;
    return a;
}

static void sp_copy(char *dst, size_t n, const char *src)
{
    size_t l = strlen(src);
    if (l >= n) l = n - 1;
    memcpy(dst, src, l);
    dst[l] = 0;
}

static void sp_warn_into(uint32_t *nwarn, uint32_t *dropped, char (*w)[SP_WARN_LEN], const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static void sp_warn_into(uint32_t *nwarn, uint32_t *dropped, char (*w)[SP_WARN_LEN], const char *fmt, ...)
{
    if (*nwarn >= SP_WARN_MAX) { (*dropped)++; return; }
    va_list ap; va_start(ap, fmt);
    vsnprintf(w[*nwarn], SP_WARN_LEN, fmt, ap);
    va_end(ap);
    (*nwarn)++;
}
#define SYS_WARN(S, ...) sp_warn_into(&(S)->nwarn, &(S)->warn_dropped, (S)->warn, __VA_ARGS__)
#define NET_WARN(N, ...) sp_warn_into(&(N)->nwarn, &(N)->warn_dropped, (N)->warn, __VA_ARGS__)

static int sp_src_from_errno(int e)
{
    return (e == EACCES || e == EPERM) ? SP_SRC_DENIED : SP_SRC_MISSING;
}

SYSDATA_API const char *sp_src_name(int src)
{
    switch (src) {
    case SP_SRC_OK: return "ok";
    case SP_SRC_MISSING: return "missing";
    case SP_SRC_DENIED: return "permission denied";
    case SP_SRC_MALFORMED: return "malformed";
    }
    return "?";
}

SYSDATA_API uint64_t sp_monotonic_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)(t.tv_nsec / 1000000);
}

static uint64_t sp_monotonic_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)(t.tv_nsec / 1000);
}

/* ------------------------------------------------------------- files --- */

static int sp_path(const struct sp_sampler *s, char *out, size_t n, const char *rel)
{
    int k = snprintf(out, n, "%s%s", s->root, rel);
    return (k < 0 || (size_t)k >= n) ? -1 : 0;
}

static int sp_open(const struct sp_sampler *s, const char *rel)
{
    char p[SP_PATH_MAX];
    if (sp_path(s, p, sizeof p, rel)) { errno = ENAMETOOLONG; return -1; }
    int fd;
    do fd = open(p, O_RDONLY | O_CLOEXEC | O_NOCTTY); while (fd < 0 && errno == EINTR);
    return fd;
}

/* Read up to n-1 bytes (first read chunks only) of a small file. Returns the
 * byte count, or -1 with errno set. from au-system: read_small */
static int sp_read_small(const struct sp_sampler *s, const char *rel, char *buf, size_t n)
{
    int fd = sp_open(s, rel);
    if (fd < 0) return -1;
    size_t have = 0;
    while (have < n - 1) {
        ssize_t k = read(fd, buf + have, n - 1 - have);
        if (k < 0) { if (errno == EINTR) continue; int e = errno; close(fd); errno = e; return -1; }
        if (k == 0) break;
        have += (size_t)k;
    }
    buf[have] = 0;
    close(fd);
    return (int)have;
}

/* Bounded line reader over an fd. from au-system: read_line (same
 * truncation semantics: an over-long line is cut and the rest discarded). */
struct sp_lr { int fd; size_t have, pos; int eof; unsigned lines; char buf[4096]; };

static int sp_lr_fill(struct sp_lr *r)
{
    if (r->eof) return 0;
    if (r->pos > 0) { memmove(r->buf, r->buf + r->pos, r->have - r->pos); r->have -= r->pos; r->pos = 0; }
    while (r->have < sizeof r->buf) {
        ssize_t k = read(r->fd, r->buf + r->have, sizeof r->buf - r->have);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) { r->eof = 1; break; }
        r->have += (size_t)k;
        break;
    }
    return 1;
}

/* Returns 1 with a line in out, 0 at EOF / line cap. *trunc set if cut. */
static int sp_lr_line(struct sp_lr *r, char *out, size_t n, int *trunc)
{
    *trunc = 0;
    if (r->lines >= SP_FILE_LINES_MAX) return 0;
    size_t used = 0;
    int any = 0;
    for (;;) {
        if (r->pos >= r->have) {
            if (r->eof) break;
            sp_lr_fill(r);
            if (r->pos >= r->have) break;
        }
        char c = r->buf[r->pos++];
        any = 1;
        if (c == '\n') break;
        if (used + 1 < n) out[used++] = c;
        else *trunc = 1;
    }
    out[used] = 0;
    if (!any) return 0;
    r->lines++;
    return 1;
}

static int sp_lr_open(const struct sp_sampler *s, struct sp_lr *r, const char *rel)
{
    r->fd = sp_open(s, rel);
    r->have = r->pos = 0; r->eof = 0; r->lines = 0;
    return r->fd < 0 ? -1 : 0;
}

static void sp_lr_close(struct sp_lr *r) { if (r->fd >= 0) close(r->fd); r->fd = -1; }

/* --------------------------------------------------------- formatting --- */

SYSDATA_API void sp_sanitize(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    if (!n) return;
    for (; *src && i + 1 < n; src++, i++) {
        unsigned char c = (unsigned char)*src;
        dst[i] = (c >= 32 && c < 127) ? (char)c : '?';
    }
    dst[i] = 0;
}

SYSDATA_API const char *sp_fmt_u64(sp_u64 v, char *b, size_t n)
{
    if (v.ok) snprintf(b, n, "%llu", (unsigned long long)v.v); else snprintf(b, n, "n/a");
    return b;
}

/* from au-system: hbytes */
SYSDATA_API const char *sp_fmt_bytes(sp_u64 v, char *b, size_t n)
{
    static const char *u[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    if (!v.ok) { snprintf(b, n, "n/a"); return b; }
    double d = (double)v.v; int i = 0;
    while (d >= 1024.0 && i < 6) { d /= 1024.0; i++; }
    if (i == 0) snprintf(b, n, "%llu B", (unsigned long long)v.v);
    else snprintf(b, n, "%.1f %s", d, u[i]);
    return b;
}

SYSDATA_API const char *sp_fmt_rate(sp_u64 bps, char *b, size_t n)
{
    char t[32];
    if (!bps.ok) { snprintf(b, n, "n/a"); return b; }
    snprintf(b, n, "%s/s", sp_fmt_bytes(bps, t, sizeof t));
    return b;
}

SYSDATA_API const char *sp_fmt_uptime(sp_u64 ms, char *b, size_t n)
{
    if (!ms.ok) { snprintf(b, n, "n/a"); return b; }
    uint64_t t = ms.v / 1000;
    snprintf(b, n, "%llud %02llu:%02llu:%02llu", (unsigned long long)(t / 86400),
             (unsigned long long)(t % 86400 / 3600), (unsigned long long)(t % 3600 / 60),
             (unsigned long long)(t % 60));
    return b;
}

SYSDATA_API const char *sp_fmt_permille(int32_t pm, char *b, size_t n)
{
    if (pm < 0) snprintf(b, n, "n/a");
    else snprintf(b, n, "%d.%d%%", (int)(pm / 10), (int)(pm % 10));
    return b;
}

/* ------------------------------------------------------------ sampler --- */

SYSDATA_API int sp_sampler_init(struct sp_sampler *s, const char *root)
{
    memset(s, 0, sizeof *s);
    int rc = 0;
    if (root && *root) {
        if (strlen(root) >= sizeof s->root - 64) rc = -1;   /* leave room for relative paths */
        else sp_copy(s->root, sizeof s->root, root);
    }
    s->page_size = sysconf(_SC_PAGESIZE);
    if (s->page_size <= 0) s->page_size = 4096;
    s->clk_tck = sysconf(_SC_CLK_TCK);
    if (s->clk_tck <= 0) s->clk_tck = 100;
    return rc;
}

SYSDATA_API void sp_sampler_abort(struct sp_sampler *s)
{
    /* the abandoned pass already advanced the /proc/stat baseline but not
     * prev_pass_ms; drop CPU history so the next delta cannot be mislabelled */
    if (s->pass_active) s->have_cpu = 0;
    if (s->dir) closedir(s->dir);
    s->dir = NULL;
    s->pass_active = 0;
}

SYSDATA_API void sp_sampler_close(struct sp_sampler *s)
{
    sp_sampler_abort(s);
    char root[SP_PATH_MAX];
    sp_copy(root, sizeof root, s->root);
    sp_sampler_init(s, root);
}

/* ------------------------------------------------------------- system --- */

/* from au-system: parse_seconds_ms */
static sp_u64 sp_parse_seconds_ms(const char *s, char **endp)
{
    char *e; sp_u64 whole = sp_parse_u64(s, &e, 10);
    if (!whole.ok) { if (endp) *endp = e; return sp_none(); }
    uint64_t frac = 0; int digits = 0;
    if (*e == '.') { e++; while (isdigit((unsigned char)*e)) { if (digits < 3) { frac = frac * 10 + (uint64_t)(*e - '0'); digits++; } e++; } }
    while (digits < 3) { frac *= 10; digits++; }
    if (endp) *endp = e;
    sp_u64 r = sp_mul(whole, 1000);
    if (r.ok && r.v > UINT64_MAX - frac) return sp_none();
    if (r.ok) r.v += frac;
    return r;
}

/* from au-system: collect_summary */
static void sp_collect_summary(struct sp_sampler *s, struct sp_system *y)
{
    char buf[SP_LINE_MAX];
    if (s->root[0]) {
        if (sp_read_small(s, "/uname", buf, sizeof buf) > 0 &&
            sscanf(buf, "%64s %64s %64s", y->sysname, y->release, y->machine) == 3) y->uname_ok = 1;
        else SYS_WARN(y, "uname: fixture file missing or malformed");
    } else {
        struct utsname u;
        if (uname(&u) == 0) {
            sp_copy(y->sysname, sizeof y->sysname, u.sysname);
            sp_copy(y->release, sizeof y->release, u.release);
            sp_copy(y->machine, sizeof y->machine, u.machine);
            y->uname_ok = 1;
        } else SYS_WARN(y, "uname: %s", strerror(errno));
    }
    if (sp_read_small(s, "/proc/uptime", buf, sizeof buf) > 0) {
        char *e; y->uptime_ms = sp_parse_seconds_ms(buf, &e);
        y->idle_ms = sp_parse_seconds_ms(e, NULL);
        if (!y->uptime_ms.ok) SYS_WARN(y, "uptime: malformed");
    } else SYS_WARN(y, "uptime: unavailable");
    if (sp_read_small(s, "/proc/loadavg", buf, sizeof buf) > 0) {
        char r[32];
        if (sscanf(buf, "%15s %15s %15s %31s", y->load[0], y->load[1], y->load[2], r) == 4) {
            int good = 1;
            for (int i = 0; i < 3; i++) {
                const char *p = y->load[i]; int dots = 0;
                if (!isdigit((unsigned char)p[0]) || !isdigit((unsigned char)p[strlen(p) - 1])) good = 0;
                for (; *p; p++) { if (*p == '.') dots++; else if (!isdigit((unsigned char)*p)) good = 0; }
                if (dots > 1) good = 0;
            }
            y->load_ok = (uint8_t)good;
            char *sl = strchr(r, '/');
            if (sl) { *sl = 0; y->tasks_runnable = sp_parse_u64(r, NULL, 10); y->tasks_total = sp_parse_u64(sl + 1, NULL, 10); }
        }
        if (!y->load_ok) { SYS_WARN(y, "loadavg: malformed"); y->load[0][0] = y->load[1][0] = y->load[2][0] = 0; }
    } else SYS_WARN(y, "loadavg: unavailable");

    struct sp_lr lr;
    if (sp_lr_open(s, &lr, "/proc/meminfo")) { SYS_WARN(y, "meminfo: unavailable"); return; }
    int tr;
    while (sp_lr_line(&lr, buf, sizeof buf, &tr)) {
        if (tr) continue;
        char *c = strchr(buf, ':'); if (!c) continue;
        *c = 0; char *e; sp_u64 v = sp_parse_u64(c + 1, &e, 10);
        while (*e == ' ') e++;
        if (v.ok) v = (strncmp(e, "kB", 2) == 0) ? sp_mul(v, 1024) : (*e ? sp_none() : v);
        struct { const char *k; sp_u64 *d; } m[] = {
            {"MemTotal", &y->mem_total}, {"MemFree", &y->mem_free}, {"MemAvailable", &y->mem_avail},
            {"Buffers", &y->buffers}, {"Cached", &y->cached}, {"SwapTotal", &y->swap_total}, {"SwapFree", &y->swap_free}};
        for (size_t i = 0; i < sizeof m / sizeof m[0]; i++)
            if (strcmp(buf, m[i].k) == 0) { *m[i].d = v; if (!v.ok) SYS_WARN(y, "meminfo: bad %s", m[i].k); }
    }
    sp_lr_close(&lr);
    if (!y->mem_total.ok) SYS_WARN(y, "meminfo: MemTotal missing");
}

/* /proc/stat first line: overall busy share from deltas (new; not in au-system). */
static void sp_collect_cpu(struct sp_sampler *s, struct sp_system *y, uint64_t now_ms)
{
    char buf[SP_LINE_MAX];
    y->cpu_permille = -1;
    struct sp_lr lr;
    if (sp_lr_open(s, &lr, "/proc/stat")) { s->have_cpu = 0; return; }
    int tr, got = sp_lr_line(&lr, buf, sizeof buf, &tr);
    sp_lr_close(&lr);
    if (!got || tr || strncmp(buf, "cpu ", 4)) { SYS_WARN(y, "stat: cpu line malformed"); s->have_cpu = 0; return; }
    sp_u64 total = sp_val(0), idle = sp_val(0);
    char *p = buf + 4; int k = 0;
    for (; k < 10; k++) {
        char *e; sp_u64 v = sp_parse_u64(p, &e, 10);
        if (e == p) break;
        if (!v.ok) { total = sp_none(); break; }
        if (k == 3 || k == 4) idle = sp_add(idle, v);   /* idle + iowait */
        if (k < 8) total = sp_add(total, v);             /* guest time is already in user */
        p = e;
    }
    if (k < 4 || !total.ok || !idle.ok) { SYS_WARN(y, "stat: cpu counters malformed"); s->have_cpu = 0; return; }
    if (s->have_cpu) {
        uint64_t dt = now_ms - s->prev_pass_ms;
        if (total.v < s->prev_cpu_total || idle.v < s->prev_cpu_idle) y->cpu_reset = 1;
        else if (dt >= SP_RATE_MIN_MS && dt <= SP_RATE_MAX_MS) {
            uint64_t dtot = total.v - s->prev_cpu_total, didle = idle.v - s->prev_cpu_idle;
            if (dtot > 0 && didle <= dtot && dtot < UINT64_MAX / 1000)
                y->cpu_permille = (int32_t)((dtot - didle) * 1000 / dtot);
        }
    }
    s->have_cpu = 1;
    s->prev_cpu_total = total.v;
    s->prev_cpu_idle = idle.v;
}

/* Returns 0 ok, -1 vanished, -2 denied, -3 malformed. from au-system:
 * read_proc, but stat-only (rss/threads from stat instead of status) to
 * halve per-process file opens. */
static int sp_read_proc(struct sp_sampler *s, int pid, struct sp_proc *p)
{
    char rel[48], buf[SP_LINE_MAX];
    memset(p, 0, sizeof *p);
    p->pid = pid; p->ppid = -1; p->state = '?'; p->cpu_permille = -1;
    snprintf(rel, sizeof rel, "/proc/%d/stat", pid);
    errno = 0;
    int k = sp_read_small(s, rel, buf, sizeof buf);
    if (k < 0) return (errno == EACCES || errno == EPERM) ? -2 : -1;
    if (k == 0) return -1;                      /* exited between open and read */
    char *lp = strchr(buf, '('), *rp = strrchr(buf, ')');
    if (!lp || !rp || rp < lp) return -3;
    size_t nl = (size_t)(rp - lp - 1);
    if (nl >= sizeof p->name) nl = sizeof p->name - 1;
    memcpy(p->name, lp + 1, nl); p->name[nl] = 0;
    char *q = rp + 1;
    /* tokens after ')': 0 state 1 ppid ... 11 utime 12 stime 17 threads 19 starttime 21 rss */
    char *tok[22]; int nt = 0;
    while (nt < 22) {
        while (*q == ' ') q++;
        if (!*q || *q == '\n') break;
        tok[nt++] = q;
        while (*q && *q != ' ' && *q != '\n') q++;
        if (*q) *q++ = 0;
    }
    if (nt < 1 || strlen(tok[0]) != 1 || !isalpha((unsigned char)tok[0][0])) return -3;
    p->state = tok[0][0];
    if (nt > 1) { char *e; sp_u64 v = sp_parse_u64(tok[1], &e, 10); if (v.ok && !*e && v.v <= INT_MAX) p->ppid = (int32_t)v.v; }
    if (nt > 12) {
        char *e1, *e2; sp_u64 u = sp_parse_u64(tok[11], &e1, 10), st = sp_parse_u64(tok[12], &e2, 10);
        if (!*e1 && !*e2) p->cpu_ticks = sp_add(u, st);
    }
    if (nt > 17) { char *e; p->threads = sp_parse_u64(tok[17], &e, 10); if (*e) p->threads = sp_none(); }
    if (nt > 19) { char *e; p->start_ticks = sp_parse_u64(tok[19], &e, 10); if (*e) p->start_ticks = sp_none(); }
    if (nt > 21) { char *e; sp_u64 r = sp_parse_u64(tok[21], &e, 10); p->rss_bytes = *e ? sp_none() : sp_mul(r, (uint64_t)s->page_size); }
    return 0;
}

static int sp_cmp_pid(const void *a, const void *b)
{
    int32_t x = ((const struct sp_proc *)a)->pid, y = ((const struct sp_proc *)b)->pid;
    return (x > y) - (x < y);
}

static const struct sp_prev_proc *sp_find_prev(const struct sp_sampler *s, int32_t pid)
{
    size_t lo = 0, hi = s->nprev_proc;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s->prev_proc[mid].pid == pid) return &s->prev_proc[mid];
        if (s->prev_proc[mid].pid < pid) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static void sp_pass_begin(struct sp_sampler *s, uint64_t now_ms)
{
    struct sp_system *y = &s->work;
    memset(y, 0, sizeof *y);
    y->mono_ms = now_ms;
    y->interval_ms = (s->have_cpu || s->nprev_proc) && now_ms >= s->prev_pass_ms ? now_ms - s->prev_pass_ms : 0;
    sp_collect_summary(s, y);
    sp_collect_cpu(s, y, now_ms);
    s->pass_active = 1;
    s->pass_scanned = 0;
    char p[SP_PATH_MAX];
    if (sp_path(s, p, sizeof p, "/proc")) { y->proc_dir_status = SP_SRC_MISSING; SYS_WARN(y, "processes: path too long"); return; }
    s->dir = opendir(p);
    if (!s->dir) {
        y->proc_dir_status = (uint8_t)sp_src_from_errno(errno);
        SYS_WARN(y, "processes: cannot open proc: %s", strerror(errno));
    }
}

static void sp_pass_finish(struct sp_sampler *s, struct sp_system *out, uint64_t now_ms)
{
    struct sp_system *y = &s->work;
    if (s->dir) closedir(s->dir);
    s->dir = NULL;
    s->pass_active = 0;
    qsort(y->procs, y->nproc, sizeof y->procs[0], sp_cmp_pid);
    /* CPU share per process: same pid AND same start time (identity), monotonic dt. */
    uint64_t dt = y->mono_ms - s->prev_pass_ms;
    int rate_ok = s->nprev_proc > 0 && dt >= SP_RATE_MIN_MS && dt <= SP_RATE_MAX_MS;
    for (uint32_t i = 0; i < y->nproc; i++) {
        struct sp_proc *p = &y->procs[i];
        switch (p->state) {
        case 'R': y->n_running++; break;
        case 'S': case 'I': y->n_sleeping++; break;
        case 'D': y->n_disk++; break;
        case 'Z': y->n_zombie++; break;
        case 'T': case 't': y->n_stopped++; break;
        default: y->n_other++; break;
        }
        if (!rate_ok || !p->cpu_ticks.ok || !p->start_ticks.ok) continue;
        const struct sp_prev_proc *q = sp_find_prev(s, p->pid);
        if (!q || q->start != p->start_ticks.v || p->cpu_ticks.v < q->ticks) continue;
        uint64_t d = p->cpu_ticks.v - q->ticks;
        if (d > UINT64_MAX / 1000000u) continue;
        uint64_t pm = d * 1000000u / ((uint64_t)s->clk_tck * dt);
        if (pm > 1000000u) continue;                /* implausible: > 1000 CPUs */
        p->cpu_permille = (int32_t)pm;
    }
    s->nprev_proc = 0;
    for (uint32_t i = 0; i < y->nproc; i++) {
        const struct sp_proc *p = &y->procs[i];
        if (!p->cpu_ticks.ok || !p->start_ticks.ok) continue;
        struct sp_prev_proc *q = &s->prev_proc[s->nprev_proc++];
        q->pid = p->pid; q->start = p->start_ticks.v; q->ticks = p->cpu_ticks.v;
    }
    s->prev_pass_ms = y->mono_ms;
    if (y->proc_scan_truncated) SYS_WARN(y, "processes: enumeration truncated");
    if (y->proc_omitted) SYS_WARN(y, "processes: %u not listed (cap %u)", y->proc_omitted, (unsigned)SP_PROC_MAX);
    y->seq = ++s->sys_seq;
    (void)now_ms;
    memcpy(out, y, sizeof *out);
}

SYSDATA_API int sp_system_step(struct sp_sampler *s, struct sp_system *out, uint64_t now_ms,
                               unsigned max_procs, unsigned max_us)
{
    uint64_t t0 = max_us ? sp_monotonic_us() : 0;
    if (!s->pass_active) sp_pass_begin(s, now_ms);
    struct sp_system *y = &s->work;
    y->steps++;
    unsigned done = 0;
    while (s->dir) {
        if (max_procs && done >= max_procs) return SP_STEP_MORE;
        if (max_us && done && sp_monotonic_us() - t0 >= max_us) return SP_STEP_MORE;
        errno = 0;
        struct dirent *de = readdir(s->dir);
        if (!de) break;
        if (++s->pass_scanned > SP_PROC_SCAN_MAX) { y->proc_scan_truncated = 1; break; }
        const char *n = de->d_name;
        if (!*n || strlen(n) > 10) continue;
        int digits = 1;
        for (const char *c = n; *c; c++) if (!isdigit((unsigned char)*c)) digits = 0;
        if (!digits) continue;
        sp_u64 pv = sp_parse_u64(n, NULL, 10);
        if (!pv.ok || pv.v < 1 || pv.v > INT_MAX) continue;
        done++;
        y->proc_seen++;
        if (y->nproc >= SP_PROC_MAX) { y->proc_omitted++; continue; }
        int r = sp_read_proc(s, (int)pv.v, &y->procs[y->nproc]);
        if (r == 0) y->nproc++;
        else if (r == -1) y->proc_vanished++;
        else if (r == -2) y->proc_denied++;
        else y->proc_malformed++;
    }
    sp_pass_finish(s, out, now_ms);
    return SP_STEP_DONE;
}

SYSDATA_API void sp_system_collect(struct sp_sampler *s, struct sp_system *out, uint64_t now_ms)
{
    sp_sampler_abort(s);
    while (sp_system_step(s, out, now_ms, 0, 0) != SP_STEP_DONE) { }
}

/* ------------------------------------------------------------ network --- */

/* from au-system: hex_ip. /proc/net/route prints the network-order u32 as a
 * host integer, so copying its bytes yields network order on either endianness. */
static int sp_hex_ip(const char *h, char *out, size_t n, uint32_t *raw)
{
    char *e; sp_u64 v = sp_parse_u64(h, &e, 16);
    if (!v.ok || *e || strlen(h) != 8 || v.v > 0xffffffffULL) return -1;
    uint32_t x = (uint32_t)v.v;
    unsigned char b[4]; memcpy(b, &x, 4);
    snprintf(out, n, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    if (raw) *raw = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    return 0;
}

static uint8_t sp_mask_prefix(uint32_t m)    /* host-order mask -> length, 255 if not contiguous */
{
    uint8_t n = 0;
    while (n < 32 && (m & (0x80000000u >> n))) n++;
    if (n < 32 && (m << n)) return 255;
    return n;
}

static int sp_valid_ifname(const char *nm)
{
    size_t l = strlen(nm);
    if (!l || l >= SP_NAME_MAX) return 0;
    for (const char *c = nm; *c; c++) if (*c == '/' || (unsigned char)*c <= ' ') return 0;
    return strcmp(nm, ".") && strcmp(nm, "..");
}

static void sp_sys_word(const struct sp_sampler *s, const char *ifn, const char *leaf, char *out, size_t n, int *ok)
{
    char rel[128];
    *ok = 0; out[0] = 0;
    if (snprintf(rel, sizeof rel, "/sys/class/net/%s/%s", ifn, leaf) >= (int)sizeof rel) return;
    char buf[128];
    int k = sp_read_small(s, rel, buf, sizeof buf);
    if (k <= 0) return;
    buf[strcspn(buf, "\r\n")] = 0;
    if (!buf[0]) return;
    sp_copy(out, n, buf);
    *ok = 1;
}

static sp_u64 sp_sys_num(const struct sp_sampler *s, const char *ifn, const char *leaf, int base)
{
    char w[64]; int ok;
    sp_sys_word(s, ifn, leaf, w, sizeof w, &ok);
    if (!ok) return sp_none();
    const char *p = w;
    if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    char *e; sp_u64 v = sp_parse_u64(p, &e, base);
    return (*e) ? sp_none() : v;
}

static void sp_iface_sysfs(const struct sp_sampler *s, struct sp_iface *I)
{
    int ok;
    I->ifindex = sp_sys_num(s, I->name, "ifindex", 10);
    I->mtu = sp_sys_num(s, I->name, "mtu", 10);
    I->flags = sp_sys_num(s, I->name, "flags", 16);
    sp_sys_word(s, I->name, "operstate", I->operstate, sizeof I->operstate, &ok);
    char w[64];
    sp_sys_word(s, I->name, "carrier", w, sizeof w, &ok);   /* EINVAL while down -> unavailable */
    I->carrier = (int8_t)((ok && (!strcmp(w, "0") || !strcmp(w, "1"))) ? w[0] - '0' : -1);
    sp_sys_word(s, I->name, "address", w, sizeof w, &ok);
    if (ok && strlen(w) < sizeof I->mac) sp_copy(I->mac, sizeof I->mac, w);
}

/* Rate for one counter. Identity is checked by the caller. */
static sp_u64 sp_rate(sp_u64 cur, sp_u64 prev, uint64_t dt_ms, uint8_t *reset)
{
    if (!cur.ok || !prev.ok) return sp_none();
    if (cur.v < prev.v) { *reset = 1; return sp_none(); }
    if (dt_ms < SP_RATE_MIN_MS || dt_ms > SP_RATE_MAX_MS) return sp_none();
    uint64_t d = cur.v - prev.v;
    if (d <= UINT64_MAX / 1000u) return sp_val(d * 1000u / dt_ms);
    return sp_val(d / dt_ms * 1000u);
}

static void sp_collect_dev(struct sp_sampler *s, struct sp_network *N)
{
    struct sp_lr lr;
    char buf[SP_LINE_MAX];
    int tr;
    if (sp_lr_open(s, &lr, "/proc/net/dev")) {
        N->dev_status = (uint8_t)sp_src_from_errno(errno);
        NET_WARN(N, "network: /proc/net/dev %s", sp_src_name(N->dev_status));
        return;
    }
    unsigned ln = 0;
    while (sp_lr_line(&lr, buf, sizeof buf, &tr)) {
        if (++ln <= 2) continue;                            /* headers */
        char *c = strchr(buf, ':');
        if (tr || !c) { N->if_bad++; continue; }
        *c = 0; char *nm = buf; while (*nm == ' ') nm++;
        if (!sp_valid_ifname(nm)) { N->if_bad++; continue; }
        sp_u64 v[16]; char *p = c + 1; int k = 0;
        for (; k < 16; k++) { char *e; v[k] = sp_parse_u64(p, &e, 10); if (e == p) break; p = e; }
        if (k < 16) { N->if_bad++; continue; }
        if (N->nif >= SP_IF_MAX) { N->if_omit++; continue; }
        struct sp_iface *I = &N->ifs[N->nif++];
        memset(I, 0, sizeof *I);
        sp_copy(I->name, sizeof I->name, nm);
        I->rx_bytes = v[0]; I->rx_packets = v[1]; I->rx_errs = v[2]; I->rx_drop = v[3];
        I->tx_bytes = v[8]; I->tx_packets = v[9]; I->tx_errs = v[10]; I->tx_drop = v[11];
        I->carrier = -1;
        for (int i = 0; i < 16; i++) if (!v[i].ok) { NET_WARN(N, "network: %.31s counter out of range", I->name); break; }
    }
    sp_lr_close(&lr);
    if (ln < 2) { N->dev_status = SP_SRC_MALFORMED; NET_WARN(N, "network: /proc/net/dev header missing"); }
    if (N->if_bad) NET_WARN(N, "network: %u malformed interface lines skipped", N->if_bad);
    if (N->if_omit) NET_WARN(N, "network: %u interfaces not listed (cap %u)", N->if_omit, (unsigned)SP_IF_MAX);
}

static void sp_collect_wireless(struct sp_sampler *s, struct sp_network *N)
{
    struct sp_lr lr;
    char buf[SP_LINE_MAX];
    int tr;
    if (sp_lr_open(s, &lr, "/proc/net/wireless")) { N->wireless_status = (uint8_t)sp_src_from_errno(errno); return; }
    unsigned ln = 0;
    while (sp_lr_line(&lr, buf, sizeof buf, &tr)) {
        if (++ln <= 2 || tr) continue;
        char *c = strchr(buf, ':'); if (!c) continue;
        *c = 0; char *nm = buf; while (*nm == ' ') nm++;
        struct sp_iface *I = NULL;
        for (uint32_t i = 0; i < N->nif; i++) if (!strcmp(N->ifs[i].name, nm)) I = &N->ifs[i];
        if (!I) continue;
        I->wireless = 1;
        /* "status link. level. noise. ..." ; link/level may end in '.' */
        char st[16], lk[24], lv[24];
        if (sscanf(c + 1, "%15s %23s %23s", st, lk, lv) == 3) {
            char *e; long a = strtol(lk, &e, 10);
            if (e != lk && (*e == '.' || !*e) && a >= -1000 && a <= 1000) { I->wl_link = (int32_t)a; I->wl_link_ok = 1; }
            long b = strtol(lv, &e, 10);
            if (e != lv && (*e == '.' || !*e) && b >= -1000 && b <= 1000) { I->wl_level = (int32_t)b; I->wl_level_ok = 1; }
        }
    }
    sp_lr_close(&lr);
}

static void sp_add_addr(struct sp_network *N, const char *ifn, int fam, const char *text, int prefix, const char *scope)
{
    if (N->naddr >= SP_ADDR_MAX) { N->addr_omit++; return; }
    struct sp_addr *A = &N->addrs[N->naddr++];
    memset(A, 0, sizeof *A);
    sp_copy(A->ifname, sizeof A->ifname, ifn);
    A->family = (uint8_t)fam;
    sp_copy(A->text, sizeof A->text, text);
    if (prefix >= 0 && prefix <= (fam == 4 ? 32 : 128)) { A->prefix = (uint8_t)prefix; A->prefix_ok = 1; }
    sp_copy(A->scope, sizeof A->scope, scope);
}

static void sp_collect_ipv4(struct sp_sampler *s, struct sp_network *N)
{
    if (s->root[0]) {
        struct sp_lr lr;
        char buf[SP_LINE_MAX];
        int tr;
        if (sp_lr_open(s, &lr, "/ipv4-addrs")) { N->ipv4_status = (uint8_t)sp_src_from_errno(errno); return; }
        while (sp_lr_line(&lr, buf, sizeof buf, &tr)) {
            char ifn[SP_NAME_MAX], ip[64], pf[16], extra, *pe = NULL; struct in_addr a;
            sp_u64 pv = {0, 0};
            if (!tr && sscanf(buf, "%31s %63s %15s %c", ifn, ip, pf, &extra) == 3) pv = sp_parse_u64(pf, &pe, 10);
            if (!pv.ok || *pe || pv.v > 32 || !sp_valid_ifname(ifn) ||
                inet_pton(AF_INET, ip, &a) != 1) { N->addr_bad++; continue; }
            int pfx = (int)pv.v;
            char txt[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &a, txt, sizeof txt);
            sp_add_addr(N, ifn, 4, txt, pfx, "");
        }
        sp_lr_close(&lr);
        return;
    }
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list)) { N->ipv4_status = (uint8_t)sp_src_from_errno(errno); NET_WARN(N, "network: getifaddrs: %s", strerror(errno)); return; }
    unsigned walked = 0;
    for (struct ifaddrs *a = list; a && walked < 4096; a = a->ifa_next, walked++) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_name) continue;
        if (!sp_valid_ifname(a->ifa_name)) { N->addr_bad++; continue; }
        char txt[INET_ADDRSTRLEN];
        if (!inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, txt, sizeof txt)) { N->addr_bad++; continue; }
        int pfx = -1;
        if (a->ifa_netmask && a->ifa_netmask->sa_family == AF_INET) {
            uint32_t m = ntohl(((struct sockaddr_in *)a->ifa_netmask)->sin_addr.s_addr);
            uint8_t p = sp_mask_prefix(m);
            pfx = p == 255 ? -1 : p;
        }
        sp_add_addr(N, a->ifa_name, 4, txt, pfx, "");
    }
    freeifaddrs(list);
}

/* /proc/net/if_inet6: "addr32hex ifindex prefix scope flags name" (new). */
static void sp_collect_ipv6(struct sp_sampler *s, struct sp_network *N)
{
    struct sp_lr lr;
    char buf[SP_LINE_MAX];
    int tr;
    if (sp_lr_open(s, &lr, "/proc/net/if_inet6")) { N->inet6_status = (uint8_t)sp_src_from_errno(errno); return; }
    while (sp_lr_line(&lr, buf, sizeof buf, &tr)) {
        char hex[40], idx[16], pf[16], sc[16], fl[16], ifn[SP_NAME_MAX];
        if (tr || sscanf(buf, "%39s %15s %15s %15s %15s %31s", hex, idx, pf, sc, fl, ifn) != 6 ||
            strlen(hex) != 32 || !sp_valid_ifname(ifn)) { N->addr_bad++; continue; }
        unsigned char a[16]; int bad = 0;
        for (int i = 0; i < 16 && !bad; i++) {
            char two[3] = {hex[2 * i], hex[2 * i + 1], 0};
            if (!isxdigit((unsigned char)two[0]) || !isxdigit((unsigned char)two[1])) bad = 1;
            else a[i] = (unsigned char)strtoul(two, NULL, 16);
        }
        char *e1, *e2;
        sp_u64 p = sp_parse_u64(pf, &e1, 16), scv = sp_parse_u64(sc, &e2, 16);
        if (bad || !p.ok || *e1 || p.v > 128 || !scv.ok || *e2) { N->addr_bad++; continue; }
        char txt[INET6_ADDRSTRLEN];
        if (!inet_ntop(AF_INET6, a, txt, sizeof txt)) { N->addr_bad++; continue; }
        const char *scope = "?";
        switch (scv.v & 0xf0) {
        case 0x00: scope = "global"; break;
        case 0x10: scope = "host"; break;
        case 0x20: scope = "link"; break;
        case 0x40: scope = "site"; break;
        }
        sp_add_addr(N, ifn, 6, txt, (int)p.v, scope);
    }
    sp_lr_close(&lr);
}

/* from au-system: collect_network (route half) */
static void sp_collect_routes(struct sp_sampler *s, struct sp_network *N)
{
    struct sp_lr lr;
    char buf[SP_LINE_MAX];
    int tr;
    if (sp_lr_open(s, &lr, "/proc/net/route")) {
        N->route_status = (uint8_t)sp_src_from_errno(errno);
        NET_WARN(N, "network: /proc/net/route %s", sp_src_name(N->route_status));
        return;
    }
    unsigned ln = 0;
    while (sp_lr_line(&lr, buf, sizeof buf, &tr)) {
        if (++ln == 1) continue;
        char ifn[64], d[16], g[16], fl[16], ref[16], use[16], met[24], msk[16];
        if (tr || sscanf(buf, "%63s %15s %15s %15s %15s %15s %23s %15s", ifn, d, g, fl, ref, use, met, msk) != 8 ||
            !sp_valid_ifname(ifn)) { N->route_bad++; continue; }
        struct sp_route R; memset(&R, 0, sizeof R);
        uint32_t m;
        char *e; sp_u64 flv = sp_parse_u64(fl, &e, 16);
        if (sp_hex_ip(d, R.dest, sizeof R.dest, NULL) || sp_hex_ip(g, R.gw, sizeof R.gw, NULL) ||
            sp_hex_ip(msk, R.mask, sizeof R.mask, &m) || !flv.ok || *e || flv.v > 0xffff) { N->route_bad++; continue; }
        R.flags = (uint32_t)flv.v;
        R.metric = sp_parse_u64(met, &e, 10);
        if (*e) R.metric = sp_none();
        R.prefix = sp_mask_prefix(m);
        sp_copy(R.ifname, sizeof R.ifname, ifn);
        if (N->nroute >= SP_ROUTE_MAX) { N->route_omit++; continue; }
        N->routes[N->nroute++] = R;
    }
    sp_lr_close(&lr);
    if (N->route_bad) NET_WARN(N, "network: %u malformed route lines skipped", N->route_bad);
}

SYSDATA_API void sp_network_collect(struct sp_sampler *s, struct sp_network *N, uint64_t now_ms)
{
    memset(N, 0, sizeof *N);
    N->mono_ms = now_ms;
    sp_collect_dev(s, N);
    for (uint32_t i = 0; i < N->nif; i++) sp_iface_sysfs(s, &N->ifs[i]);
    sp_collect_wireless(s, N);
    sp_collect_ipv4(s, N);
    sp_collect_ipv6(s, N);
    if (N->addr_bad) NET_WARN(N, "network: %u malformed address entries skipped", N->addr_bad);
    if (N->addr_omit) NET_WARN(N, "network: %u addresses not listed (cap %u)", N->addr_omit, (unsigned)SP_ADDR_MAX);
    sp_collect_routes(s, N);

    /* Rates: identity = same name AND same known ifindex in the previous sample. */
    uint64_t dt = s->have_prev_net ? now_ms - s->prev_net_ms : 0;
    if (s->have_prev_net && now_ms >= s->prev_net_ms) N->interval_ms = dt;
    for (uint32_t i = 0; i < N->nif; i++) {
        struct sp_iface *I = &N->ifs[i];
        I->rx_bps = I->tx_bps = sp_none();
        if (!s->have_prev_net || now_ms < s->prev_net_ms || !I->ifindex.ok) continue;
        for (uint32_t j = 0; j < s->nprev_if; j++) {
            const struct sp_prev_if *P = &s->prev_if[j];
            if (strcmp(P->name, I->name) || P->ifindex != I->ifindex.v) continue;
            I->rx_bps = sp_rate(I->rx_bytes, P->rx, dt, &I->rx_reset);
            I->tx_bps = sp_rate(I->tx_bytes, P->tx, dt, &I->tx_reset);
            break;
        }
    }
    s->nprev_if = 0;
    for (uint32_t i = 0; i < N->nif; i++) {
        const struct sp_iface *I = &N->ifs[i];
        if (!I->ifindex.ok) continue;
        struct sp_prev_if *P = &s->prev_if[s->nprev_if++];
        sp_copy(P->name, sizeof P->name, I->name);
        P->ifindex = I->ifindex.v; P->rx = I->rx_bytes; P->tx = I->tx_bytes;
    }
    s->have_prev_net = 1;
    s->prev_net_ms = now_ms;
    N->seq = ++s->net_seq;
}
