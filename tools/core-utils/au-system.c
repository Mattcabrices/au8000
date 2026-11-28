/*
 * au-system - small read-only system information utility.
 *
 * Subcommands: summary | processes | network | storage | all
 * Options:     --json            stable JSON (schema "au-system/1")
 *              --root DIR        read proc-style inputs from DIR (fixture mode)
 *              --max N           process/route/interface/mount record cap (1..4096, default 256)
 *              --version | --help
 *
 * Read-only: no subprocesses, no writes, no privileged operations, no
 * dynamic libraries beyond libc (built static). All buffers, line lengths and
 * record counts are bounded. Counters are raw cumulative kernel values
 * (not rates). Missing/invalid values are emitted as JSON null and listed
 * in "warnings"; human output shows "?".
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>

#define AU_VERSION "0.1.0"
#define LINE_MAX_B 1024
#define NAME_MAX_B 64
#define PATH_MAX_B 512
#define REC_HARD_MAX 4096
#define WARN_MAX 32
#define PROC_SCAN_MAX 65536 /* directory entries examined */

static const char *g_root = NULL; /* NULL = live system */
static int g_json = 0;
static unsigned g_max = 256;

/* ---------- warnings ---------- */
static char g_warn[WARN_MAX][128];
static unsigned g_nwarn = 0, g_warn_dropped = 0;
static void warn(const char *fmt, ...)
{
    if (g_nwarn >= WARN_MAX) { g_warn_dropped++; return; }
    va_list ap; va_start(ap, fmt);
    vsnprintf(g_warn[g_nwarn++], sizeof g_warn[0], fmt, ap);
    va_end(ap);
}

/* ---------- optional u64 ---------- */
typedef struct { uint64_t v; int ok; } ou64;
static ou64 none(void) { ou64 r = {0, 0}; return r; }

static ou64 parse_u64(const char *s, char **endp, int base)
{
    ou64 r = {0, 0};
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
static ou64 mul_u64(ou64 a, uint64_t m)
{
    if (!a.ok) return a;
    if (m && a.v > UINT64_MAX / m) return none();
    a.v *= m; return a;
}

/* ---------- paths / files ---------- */
static int mkpath(char *out, size_t n, const char *rel)
{
    int k = snprintf(out, n, "%s%s", g_root ? g_root : "", rel);
    return (k < 0 || (size_t)k >= n) ? -1 : 0;
}
static FILE *open_rel(const char *rel)
{
    char p[PATH_MAX_B];
    if (mkpath(p, sizeof p, rel)) { errno = ENAMETOOLONG; return NULL; }
    return fopen(p, "re");
}
/* Bounded line read. Returns 1 line, 0 EOF. Sets *trunc when the line was cut. */
static int read_line(FILE *f, char *buf, size_t n, int *trunc)
{
    *trunc = 0;
    if (!fgets(buf, (int)n, f)) return 0;
    size_t l = strlen(buf);
    if (l && buf[l - 1] == '\n') buf[--l] = 0;
    else if (l == n - 1) {
        int c; *trunc = 1;
        while ((c = fgetc(f)) != EOF && c != '\n') ;
    }
    return 1;
}
/* Read whole small file (first line(s)) into buf, NUL-terminated. */
static int read_small(const char *rel, char *buf, size_t n)
{
    FILE *f = open_rel(rel);
    if (!f) return -1;
    size_t k = fread(buf, 1, n - 1, f);
    buf[k] = 0;
    fclose(f);
    return (int)k;
}

/* ---------- output helpers ---------- */
static void jstr(const char *s)
{
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned c = *p;
        if (c == '"') fputs("\\\"", stdout);
        else if (c == '\\') fputs("\\\\", stdout);
        else if (c == '\n') fputs("\\n", stdout);
        else if (c == '\t') fputs("\\t", stdout);
        else if (c == '\r') fputs("\\r", stdout);
        else if (c < 0x20 || c == 0x7f || c >= 0x80) printf("\\u%04x", c); /* bytes, not decoded UTF-8 */
        else putchar((int)c);
    }
    putchar('"');
}
/* Human-safe copy: non-printable bytes become '?'. */
static void hsafe(char *dst, size_t n, const char *s)
{
    size_t i = 0;
    for (; *s && i + 1 < n; s++, i++)
        dst[i] = (isprint((unsigned char)*s) && (unsigned char)*s < 0x80) ? *s : '?';
    dst[i] = 0;
}
static void jou64(ou64 v) { if (v.ok) printf("%llu", (unsigned long long)v.v); else fputs("null", stdout); }
static const char *hou64(ou64 v, char *b, size_t n)
{
    if (v.ok) snprintf(b, n, "%llu", (unsigned long long)v.v); else snprintf(b, n, "?");
    return b;
}
static const char *hbytes(ou64 v, char *b, size_t n)
{
    if (!v.ok) { snprintf(b, n, "?"); return b; }
    const char *u[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    double d = (double)v.v; int i = 0;
    while (d >= 1024.0 && i < 6) { d /= 1024.0; i++; }
    if (i == 0) snprintf(b, n, "%llu B", (unsigned long long)v.v);
    else snprintf(b, n, "%.1f %s", d, u[i]);
    return b;
}

/* ================= summary ================= */
typedef struct {
    char sysname[NAME_MAX_B], release[NAME_MAX_B], machine[NAME_MAX_B];
    int uname_ok;
    ou64 uptime_ms, idle_ms;
    char load[3][16]; int load_ok;
    ou64 runnable, threads;
    ou64 mem_total, mem_free, mem_avail, buffers, cached, swap_total, swap_free;
} summary_t;

static ou64 parse_seconds_ms(const char *s, char **endp)
{
    char *e; ou64 whole = parse_u64(s, &e, 10);
    if (!whole.ok) { if (endp) *endp = e; return none(); }
    uint64_t frac = 0; int digits = 0;
    if (*e == '.') { e++; while (isdigit((unsigned char)*e)) { if (digits < 3) { frac = frac * 10 + (uint64_t)(*e - '0'); digits++; } e++; } }
    while (digits < 3) { frac *= 10; digits++; }
    if (endp) *endp = e;
    ou64 r = mul_u64(whole, 1000);
    if (r.ok && r.v > UINT64_MAX - frac) return none();
    if (r.ok) r.v += frac;
    return r;
}

static void collect_summary(summary_t *s)
{
    memset(s, 0, sizeof *s);
    char buf[LINE_MAX_B];
    if (g_root) {
        /* fixture: "sysname release machine" in DIR/uname */
        if (read_small("/uname", buf, sizeof buf) > 0 &&
            sscanf(buf, "%63s %63s %63s", s->sysname, s->release, s->machine) == 3) s->uname_ok = 1;
        else warn("uname: fixture file missing or malformed");
    } else {
        struct utsname u;
        if (uname(&u) == 0) {
            snprintf(s->sysname, sizeof s->sysname, "%s", u.sysname);
            snprintf(s->release, sizeof s->release, "%s", u.release);
            snprintf(s->machine, sizeof s->machine, "%s", u.machine);
            s->uname_ok = 1;
        } else warn("uname: %s", strerror(errno));
    }
    if (read_small("/proc/uptime", buf, sizeof buf) > 0) {
        char *e; s->uptime_ms = parse_seconds_ms(buf, &e);
        s->idle_ms = parse_seconds_ms(e, NULL);
        if (!s->uptime_ms.ok) warn("uptime: malformed");
    } else warn("uptime: unavailable");
    if (read_small("/proc/loadavg", buf, sizeof buf) > 0) {
        char r[32];
        if (sscanf(buf, "%15s %15s %15s %31s", s->load[0], s->load[1], s->load[2], r) == 4) {
            int good = 1;
            for (int i = 0; i < 3; i++) { /* must be a valid JSON number: digits[.digits] */
                const char *p = s->load[i]; int dots = 0;
                if (!isdigit((unsigned char)p[0]) || !isdigit((unsigned char)p[strlen(p) - 1])) good = 0;
                for (; *p; p++) { if (*p == '.') dots++; else if (!isdigit((unsigned char)*p)) good = 0; }
                if (dots > 1) good = 0;
            }
            s->load_ok = good;
            char *sl = strchr(r, '/');
            if (sl) { *sl = 0; s->runnable = parse_u64(r, NULL, 10); s->threads = parse_u64(sl + 1, NULL, 10); }
        }
        if (!s->load_ok) warn("loadavg: malformed");
    } else warn("loadavg: unavailable");
    FILE *f = open_rel("/proc/meminfo");
    if (!f) { warn("meminfo: unavailable"); return; }
    int tr; unsigned lines = 0;
    while (lines++ < 512 && read_line(f, buf, sizeof buf, &tr)) {
        char *c = strchr(buf, ':'); if (!c) continue;
        *c = 0; char *e; ou64 v = parse_u64(c + 1, &e, 10);
        while (*e == ' ') e++;
        if (v.ok) v = (strncmp(e, "kB", 2) == 0) ? mul_u64(v, 1024) : (*e ? none() : v);
        struct { const char *k; ou64 *d; } m[] = {
            {"MemTotal", &s->mem_total}, {"MemFree", &s->mem_free}, {"MemAvailable", &s->mem_avail},
            {"Buffers", &s->buffers}, {"Cached", &s->cached}, {"SwapTotal", &s->swap_total}, {"SwapFree", &s->swap_free}};
        for (size_t i = 0; i < sizeof m / sizeof m[0]; i++)
            if (strcmp(buf, m[i].k) == 0) { *m[i].d = v; if (!v.ok) warn("meminfo: bad %s", m[i].k); }
    }
    fclose(f);
    if (!s->mem_total.ok) warn("meminfo: MemTotal missing");
}

static void print_summary(const summary_t *s)
{
    if (g_json) {
        fputs("\"summary\":{\"uname\":", stdout);
        if (s->uname_ok) { fputs("{\"sysname\":", stdout); jstr(s->sysname); fputs(",\"release\":", stdout); jstr(s->release);
            fputs(",\"machine\":", stdout); jstr(s->machine); putchar('}'); } else fputs("null", stdout);
        fputs(",\"uptime_ms\":", stdout); jou64(s->uptime_ms);
        fputs(",\"idle_ms\":", stdout); jou64(s->idle_ms);
        fputs(",\"load\":", stdout);
        if (s->load_ok) printf("[%s,%s,%s]", s->load[0], s->load[1], s->load[2]); else fputs("null", stdout);
        fputs(",\"tasks_runnable\":", stdout); jou64(s->runnable);
        fputs(",\"tasks_total\":", stdout); jou64(s->threads);
        fputs(",\"memory_bytes\":{\"total\":", stdout); jou64(s->mem_total);
        fputs(",\"free\":", stdout); jou64(s->mem_free);
        fputs(",\"available\":", stdout); jou64(s->mem_avail);
        fputs(",\"buffers\":", stdout); jou64(s->buffers);
        fputs(",\"cached\":", stdout); jou64(s->cached);
        fputs(",\"swap_total\":", stdout); jou64(s->swap_total);
        fputs(",\"swap_free\":", stdout); jou64(s->swap_free);
        fputs("}}", stdout);
        return;
    }
    char a[64], b[64], c[64], h1[NAME_MAX_B], h2[NAME_MAX_B], h3[NAME_MAX_B];
    if (s->uname_ok) { hsafe(h1, sizeof h1, s->sysname); hsafe(h2, sizeof h2, s->release); hsafe(h3, sizeof h3, s->machine);
        printf("System:  %s %s %s\n", h1, h2, h3); } else puts("System:  ?");
    if (s->uptime_ms.ok) { uint64_t t = s->uptime_ms.v / 1000;
        printf("Uptime:  %llud %02llu:%02llu:%02llu\n", (unsigned long long)(t / 86400), (unsigned long long)(t % 86400 / 3600),
               (unsigned long long)(t % 3600 / 60), (unsigned long long)(t % 60)); } else puts("Uptime:  ?");
    if (s->load_ok) printf("Load:    %s %s %s (runnable %s / tasks %s)\n", s->load[0], s->load[1], s->load[2],
                           hou64(s->runnable, a, sizeof a), hou64(s->threads, b, sizeof b));
    else puts("Load:    ?");
    printf("Memory:  total %s, available %s, free %s\n", hbytes(s->mem_total, a, sizeof a), hbytes(s->mem_avail, b, sizeof b), hbytes(s->mem_free, c, sizeof c));
    printf("Swap:    total %s, free %s\n", hbytes(s->swap_total, a, sizeof a), hbytes(s->swap_free, b, sizeof b));
}

/* ================= processes ================= */
typedef struct { int pid; char name[NAME_MAX_B]; char state; ou64 rss; ou64 threads; ou64 uid; } proc_t;
typedef struct { proc_t *v; unsigned n, total_seen, vanished, denied, malformed, omitted; int scan_truncated; } plist_t;

static int cmp_pid(const void *a, const void *b) { int x = ((const proc_t *)a)->pid, y = ((const proc_t *)b)->pid; return (x > y) - (x < y); }

/* returns 0 ok, -1 vanished, -2 denied, -3 malformed */
static int read_proc(int pid, proc_t *p)
{
    char rel[64], buf[LINE_MAX_B];
    memset(p, 0, sizeof *p); p->pid = pid; p->state = '?';
    snprintf(rel, sizeof rel, "/proc/%d/stat", pid);
    errno = 0;
    int k = read_small(rel, buf, sizeof buf);
    if (k < 0) return (errno == EACCES || errno == EPERM) ? -2 : -1;
    if (k == 0) return -1; /* process exited between open and read */
    char *lp = strchr(buf, '('), *rp = strrchr(buf, ')');
    if (!lp || !rp || rp < lp) return -3;
    size_t nl = (size_t)(rp - lp - 1);
    if (nl >= sizeof p->name) nl = sizeof p->name - 1;
    memcpy(p->name, lp + 1, nl); p->name[nl] = 0;
    char *q = rp + 1; while (*q == ' ') q++;
    if (*q && !isspace((unsigned char)*q)) p->state = *q;
    p->rss = none(); p->threads = none(); p->uid = none();
    snprintf(rel, sizeof rel, "/proc/%d/status", pid);
    FILE *f = open_rel(rel);
    if (f) {
        int tr; unsigned lines = 0;
        while (lines++ < 128 && read_line(f, buf, sizeof buf, &tr)) {
            if (!strncmp(buf, "VmRSS:", 6)) { char *e; ou64 v = parse_u64(buf + 6, &e, 10); while (*e == ' ') e++;
                p->rss = (v.ok && !strncmp(e, "kB", 2)) ? mul_u64(v, 1024) : none(); }
            else if (!strncmp(buf, "Threads:", 8)) p->threads = parse_u64(buf + 8, NULL, 10);
            else if (!strncmp(buf, "Uid:", 4)) p->uid = parse_u64(buf + 4, NULL, 10);
        }
        fclose(f);
    }
    return 0;
}

static void collect_processes(plist_t *L)
{
    memset(L, 0, sizeof *L);
    char p[PATH_MAX_B];
    if (mkpath(p, sizeof p, "/proc")) { warn("processes: path too long"); return; }
    DIR *d = opendir(p);
    if (!d) { warn("processes: cannot open proc: %s", strerror(errno)); return; }
    L->v = calloc(REC_HARD_MAX, sizeof *L->v);
    if (!L->v) { closedir(d); warn("processes: out of memory"); return; }
    /* Collect up to REC_HARD_MAX pids, keep lowest by pid after sort, cap at g_max. */
    int *pids = calloc(REC_HARD_MAX, sizeof *pids); unsigned np = 0, scanned = 0;
    if (!pids) { closedir(d); warn("processes: out of memory"); return; }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (++scanned > PROC_SCAN_MAX) { L->scan_truncated = 1; break; }
        const char *s = de->d_name; if (!*s) continue;
        int ok = 1; for (const char *c = s; *c; c++) if (!isdigit((unsigned char)*c)) ok = 0;
        if (!ok || strlen(s) > 10) continue;
        ou64 pv = parse_u64(s, NULL, 10);
        if (!pv.ok || pv.v < 1 || pv.v > INT_MAX) continue;
        L->total_seen++;
        if (np < REC_HARD_MAX) pids[np++] = (int)pv.v; else L->scan_truncated = 1;
    }
    closedir(d);
    /* sort pids ascending (insertion-safe via qsort on ints) */
    for (unsigned i = 0; i < np; i++) L->v[i].pid = pids[i];
    qsort(L->v, np, sizeof *L->v, cmp_pid);
    for (unsigned i = 0; i < np; i++) pids[i] = L->v[i].pid;
    for (unsigned i = 0; i < np; i++) {
        if (L->n >= g_max) { L->omitted++; continue; }
        int r = read_proc(pids[i], &L->v[L->n]);
        if (r == 0) L->n++;
        else if (r == -1) L->vanished++;
        else if (r == -2) L->denied++;
        else L->malformed++;
    }
    free(pids);
    if (L->scan_truncated) warn("processes: enumeration truncated");
}

static void print_processes(const plist_t *L)
{
    if (g_json) {
        printf("\"processes\":{\"seen\":%u,\"listed\":%u,\"vanished\":%u,\"denied\":%u,\"malformed\":%u,\"omitted\":%u,\"truncated\":%s,\"items\":[",
               L->total_seen, L->n, L->vanished, L->denied, L->malformed, L->omitted, (L->scan_truncated || L->omitted) ? "true" : "false");
        for (unsigned i = 0; i < L->n; i++) {
            const proc_t *p = &L->v[i];
            char st[2] = {p->state, 0};
            printf("%s{\"pid\":%d,\"name\":", i ? "," : "", p->pid); jstr(p->name);
            fputs(",\"state\":", stdout); jstr(st);
            fputs(",\"rss_bytes\":", stdout); jou64(p->rss);
            fputs(",\"threads\":", stdout); jou64(p->threads);
            fputs(",\"uid\":", stdout); jou64(p->uid);
            putchar('}');
        }
        fputs("]}", stdout);
        return;
    }
    printf("%7s %-5s %10s %4s  %s\n", "PID", "STATE", "RSS", "THR", "NAME");
    for (unsigned i = 0; i < L->n; i++) {
        const proc_t *p = &L->v[i]; char nm[NAME_MAX_B], r[32], t[32];
        hsafe(nm, sizeof nm, p->name);
        printf("%7d %-5c %10s %4s  %s\n", p->pid, isprint((unsigned char)p->state) ? p->state : '?', hbytes(p->rss, r, sizeof r), hou64(p->threads, t, sizeof t), nm);
    }
    printf("-- listed %u of %u seen; vanished %u, denied %u, malformed %u, omitted %u\n",
           L->n, L->total_seen, L->vanished, L->denied, L->malformed, L->omitted);
}

/* ================= network ================= */
typedef struct { char name[NAME_MAX_B]; ou64 rx_bytes, rx_packets, rx_errs, rx_drop, tx_bytes, tx_packets, tx_errs, tx_drop; } iface_t;
typedef struct { char iface[NAME_MAX_B]; char dest[16], gw[16], mask[16]; unsigned flags; ou64 metric; } route_t;
typedef struct { iface_t *ifs; unsigned nif, if_bad, if_omit; route_t *rt; unsigned nrt, rt_bad, rt_omit; int dev_ok, route_ok; } net_t;

static int hex_ip(const char *h, char *out, size_t n)
{
    char *e; ou64 v = parse_u64(h, &e, 16);
    if (!v.ok || *e || strlen(h) != 8 || v.v > 0xffffffffULL) return -1;
    uint32_t x = (uint32_t)v.v; /* /proc/net/route stores network order as host int: little-endian byte order on LE */
    unsigned char b[4]; memcpy(b, &x, 4);
    snprintf(out, n, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return 0;
}

static void collect_network(net_t *N)
{
    memset(N, 0, sizeof *N);
    N->ifs = calloc(g_max, sizeof *N->ifs); N->rt = calloc(g_max, sizeof *N->rt);
    if (!N->ifs || !N->rt) { warn("network: out of memory"); return; }
    char buf[LINE_MAX_B]; int tr; unsigned ln = 0;
    FILE *f = open_rel("/proc/net/dev");
    if (f) {
        N->dev_ok = 1;
        while (ln < 100000 && read_line(f, buf, sizeof buf, &tr)) {
            if (++ln <= 2) continue; /* headers */
            char *c = strchr(buf, ':');
            if (tr || !c) { N->if_bad++; continue; }
            *c = 0; char *nm = buf; while (*nm == ' ') nm++;
            if (!*nm || strlen(nm) >= NAME_MAX_B) { N->if_bad++; continue; }
            ou64 v[16]; char *p = c + 1; int k = 0;
            for (; k < 16; k++) { char *e; v[k] = parse_u64(p, &e, 10); if (e == p) break; p = e; }
            if (k < 16) { N->if_bad++; continue; } /* missing fields */
            if (N->nif >= g_max) { N->if_omit++; continue; }
            iface_t *I = &N->ifs[N->nif++];
            snprintf(I->name, sizeof I->name, "%s", nm);
            I->rx_bytes = v[0]; I->rx_packets = v[1]; I->rx_errs = v[2]; I->rx_drop = v[3];
            I->tx_bytes = v[8]; I->tx_packets = v[9]; I->tx_errs = v[10]; I->tx_drop = v[11];
            for (int i = 0; i < 16; i++) if (!v[i].ok) { warn("network: %s counter out of range", I->name); break; }
        }
        fclose(f);
    } else warn("network: /proc/net/dev unavailable");
    if (N->if_bad) warn("network: %u malformed interface lines skipped", N->if_bad);
    f = open_rel("/proc/net/route"); ln = 0;
    if (f) {
        N->route_ok = 1;
        while (ln < 100000 && read_line(f, buf, sizeof buf, &tr)) {
            if (++ln == 1) continue;
            char ifn[NAME_MAX_B], d[16], g[16], fl[16], ref[16], use[16], met[24], msk[16];
            if (tr || sscanf(buf, "%63s %15s %15s %15s %15s %15s %23s %15s", ifn, d, g, fl, ref, use, met, msk) != 8) { N->rt_bad++; continue; }
            route_t R; memset(&R, 0, sizeof R);
            ou64 flv = parse_u64(fl, NULL, 16);
            if (hex_ip(d, R.dest, sizeof R.dest) || hex_ip(g, R.gw, sizeof R.gw) || hex_ip(msk, R.mask, sizeof R.mask) || !flv.ok || flv.v > 0xffff) { N->rt_bad++; continue; }
            R.flags = (unsigned)flv.v; R.metric = parse_u64(met, NULL, 10);
            snprintf(R.iface, sizeof R.iface, "%s", ifn);
            if (N->nrt >= g_max) { N->rt_omit++; continue; }
            N->rt[N->nrt++] = R;
        }
        fclose(f);
    } else warn("network: /proc/net/route unavailable");
    if (N->rt_bad) warn("network: %u malformed route lines skipped", N->rt_bad);
}

static void print_network(const net_t *N)
{
    if (g_json) {
        printf("\"network\":{\"interfaces_available\":%s,\"interfaces_skipped\":%u,\"interfaces_omitted\":%u,\"interfaces\":[",
               N->dev_ok ? "true" : "false", N->if_bad, N->if_omit);
        for (unsigned i = 0; i < N->nif; i++) {
            const iface_t *I = &N->ifs[i];
            printf("%s{\"name\":", i ? "," : ""); jstr(I->name);
            fputs(",\"rx_bytes\":", stdout); jou64(I->rx_bytes); fputs(",\"rx_packets\":", stdout); jou64(I->rx_packets);
            fputs(",\"rx_errors\":", stdout); jou64(I->rx_errs); fputs(",\"rx_dropped\":", stdout); jou64(I->rx_drop);
            fputs(",\"tx_bytes\":", stdout); jou64(I->tx_bytes); fputs(",\"tx_packets\":", stdout); jou64(I->tx_packets);
            fputs(",\"tx_errors\":", stdout); jou64(I->tx_errs); fputs(",\"tx_dropped\":", stdout); jou64(I->tx_drop);
            putchar('}');
        }
        printf("],\"routes_available\":%s,\"routes_skipped\":%u,\"routes_omitted\":%u,\"routes_ipv4\":[",
               N->route_ok ? "true" : "false", N->rt_bad, N->rt_omit);
        for (unsigned i = 0; i < N->nrt; i++) {
            const route_t *R = &N->rt[i];
            printf("%s{\"iface\":", i ? "," : ""); jstr(R->iface);
            printf(",\"destination\":\"%s\",\"gateway\":\"%s\",\"mask\":\"%s\",\"flags\":%u,\"up\":%s,\"via_gateway\":%s,\"metric\":",
                   R->dest, R->gw, R->mask, R->flags, (R->flags & 1) ? "true" : "false", (R->flags & 2) ? "true" : "false");
            jou64(R->metric); putchar('}');
        }
        fputs("]}", stdout);
        return;
    }
    printf("%-16s %20s %14s %20s %14s\n", "IFACE", "RX_BYTES", "RX_PKTS", "TX_BYTES", "TX_PKTS");
    for (unsigned i = 0; i < N->nif; i++) {
        const iface_t *I = &N->ifs[i]; char nm[NAME_MAX_B], a[32], b[32], c[32], d[32];
        hsafe(nm, sizeof nm, I->name);
        printf("%-16s %20s %14s %20s %14s\n", nm, hou64(I->rx_bytes, a, 32), hou64(I->rx_packets, b, 32), hou64(I->tx_bytes, c, 32), hou64(I->tx_packets, d, 32));
    }
    if (!N->dev_ok) puts("(interface counters unavailable)");
    printf("%-16s %-15s %-15s %-15s %s\n", "ROUTE_IFACE", "DESTINATION", "GATEWAY", "MASK", "FLAGS");
    for (unsigned i = 0; i < N->nrt; i++) {
        const route_t *R = &N->rt[i]; char nm[NAME_MAX_B]; hsafe(nm, sizeof nm, R->iface);
        printf("%-16s %-15s %-15s %-15s 0x%04x\n", nm, R->dest, R->gw, R->mask, R->flags);
    }
    if (!N->route_ok) puts("(IPv4 routes unavailable)");
    puts("Counters are cumulative since interface creation (not rates).");
}

/* ================= storage ================= */
typedef struct { char dev[NAME_MAX_B * 2], mnt[NAME_MAX_B * 2], fstype[32]; int ro; int cap_ok; ou64 total, freeb, avail; ou64 files, ffree; } mnt_t;
typedef struct { mnt_t *v; unsigned n, bad, omit; int ok; } stor_t;

static const char *PSEUDO[] = {"proc", "sysfs", "devpts", "cgroup", "cgroup2", "securityfs", "debugfs", "tracefs", "pstore",
                               "bpf", "configfs", "mqueue", "hugetlbfs", "fusectl", "binfmt_misc", "autofs", "selinuxfs", "efivarfs", NULL};

/* decode /proc/mounts octal escapes (\040 etc.) in place */
static void unoctal(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (s[0] == '\\' && s[1] >= '0' && s[1] <= '3' && s[2] >= '0' && s[2] <= '7' && s[3] >= '0' && s[3] <= '7') {
            *o++ = (char)(((s[1] - '0') << 6) | ((s[2] - '0') << 3) | (s[3] - '0')); s += 3;
        } else *o++ = *s;
    }
    *o = 0;
}

static int fixture_statvfs(const char *mnt, mnt_t *M)
{
    /* DIR/statvfs lines: "<mountpoint> <total_bytes> <free_bytes> <avail_bytes> <files> <ffree>" */
    FILE *f = open_rel("/statvfs"); if (!f) return -1;
    char buf[LINE_MAX_B]; int tr, found = -1; unsigned ln = 0;
    while (ln++ < 4096 && read_line(f, buf, sizeof buf, &tr)) {
        char m[NAME_MAX_B * 2]; char *sp = strchr(buf, ' '); if (!sp || tr) continue;
        size_t l = (size_t)(sp - buf); if (l >= sizeof m) continue;
        memcpy(m, buf, l); m[l] = 0; unoctal(m);
        if (strcmp(m, mnt)) continue;
        char *e = sp; M->total = parse_u64(e, &e, 10); M->freeb = parse_u64(e, &e, 10); M->avail = parse_u64(e, &e, 10);
        M->files = parse_u64(e, &e, 10); M->ffree = parse_u64(e, &e, 10);
        found = (M->total.ok && M->freeb.ok && M->avail.ok) ? 0 : -1; break;
    }
    fclose(f); return found;
}

static void collect_storage(stor_t *S)
{
    memset(S, 0, sizeof *S);
    S->v = calloc(g_max, sizeof *S->v);
    if (!S->v) { warn("storage: out of memory"); return; }
    FILE *f = open_rel("/proc/self/mounts");
    if (!f) f = open_rel("/proc/mounts");
    if (!f) { warn("storage: mounts unavailable"); return; }
    S->ok = 1;
    char buf[LINE_MAX_B]; int tr; unsigned ln = 0;
    while (ln++ < 100000 && read_line(f, buf, sizeof buf, &tr)) {
        char dev[NAME_MAX_B * 2], mnt[NAME_MAX_B * 2], fs[32], opt[256];
        if (tr || sscanf(buf, "%127s %127s %31s %255s", dev, mnt, fs, opt) != 4) { S->bad++; continue; }
        int pseudo = 0; for (int i = 0; PSEUDO[i]; i++) if (!strcmp(fs, PSEUDO[i])) pseudo = 1;
        if (pseudo) continue;
        if (S->n >= g_max) { S->omit++; continue; }
        mnt_t *M = &S->v[S->n++]; memset(M, 0, sizeof *M);
        unoctal(dev); unoctal(mnt);
        snprintf(M->dev, sizeof M->dev, "%s", dev); snprintf(M->mnt, sizeof M->mnt, "%s", mnt); snprintf(M->fstype, sizeof M->fstype, "%s", fs);
        M->ro = (!strncmp(opt, "ro,", 3) || !strcmp(opt, "ro"));
        if (g_root) M->cap_ok = (fixture_statvfs(mnt, M) == 0);
        else {
            struct statvfs sv;
            /* statvfs may block on dead network mounts; skip common network fs types. */
            if (!strcmp(fs, "nfs") || !strcmp(fs, "nfs4") || !strcmp(fs, "cifs") || !strcmp(fs, "smb3") || !strncmp(fs, "fuse.sshfs", 10)) M->cap_ok = 0;
            else if (statvfs(mnt, &sv) == 0) {
                uint64_t fr = sv.f_frsize ? sv.f_frsize : sv.f_bsize;
                M->total = mul_u64((ou64){(uint64_t)sv.f_blocks, 1}, fr);
                M->freeb = mul_u64((ou64){(uint64_t)sv.f_bfree, 1}, fr);
                M->avail = mul_u64((ou64){(uint64_t)sv.f_bavail, 1}, fr);
                M->files = (ou64){(uint64_t)sv.f_files, 1}; M->ffree = (ou64){(uint64_t)sv.f_ffree, 1};
                M->cap_ok = M->total.ok && M->freeb.ok && M->avail.ok;
            }
        }
        if (!M->cap_ok) { M->total = M->freeb = M->avail = M->files = M->ffree = none(); }
    }
    fclose(f);
    if (S->bad) warn("storage: %u malformed mount lines skipped", S->bad);
}

static void print_storage(const stor_t *S)
{
    if (g_json) {
        printf("\"storage\":{\"available\":%s,\"skipped\":%u,\"omitted\":%u,\"mounts\":[", S->ok ? "true" : "false", S->bad, S->omit);
        for (unsigned i = 0; i < S->n; i++) {
            const mnt_t *M = &S->v[i];
            printf("%s{\"device\":", i ? "," : ""); jstr(M->dev);
            fputs(",\"mountpoint\":", stdout); jstr(M->mnt);
            fputs(",\"fstype\":", stdout); jstr(M->fstype);
            printf(",\"read_only\":%s,\"total_bytes\":", M->ro ? "true" : "false"); jou64(M->total);
            fputs(",\"free_bytes\":", stdout); jou64(M->freeb);
            fputs(",\"avail_bytes\":", stdout); jou64(M->avail);
            fputs(",\"inodes_total\":", stdout); jou64(M->files);
            fputs(",\"inodes_free\":", stdout); jou64(M->ffree);
            putchar('}');
        }
        fputs("]}", stdout);
        return;
    }
    printf("%-24s %-10s %2s %11s %11s %5s\n", "MOUNTPOINT", "FSTYPE", "RO", "SIZE", "AVAIL", "USE%");
    for (unsigned i = 0; i < S->n; i++) {
        const mnt_t *M = &S->v[i]; char m[NAME_MAX_B * 2], t[32], a[32], b[32], u[8] = "?";
        hsafe(m, sizeof m, M->mnt); hsafe(t, sizeof t, M->fstype);
        if (M->cap_ok && M->total.v) {
            uint64_t used = M->total.v - (M->freeb.v <= M->total.v ? M->freeb.v : M->total.v);
            snprintf(u, sizeof u, "%u%%", (unsigned)((double)used * 100.0 / (double)M->total.v + 0.5));
        }
        printf("%-24s %-10s %2s %11s %11s %5s\n", m, t, M->ro ? "ro" : "rw", hbytes(M->total, a, 32), hbytes(M->avail, b, 32), u);
    }
    if (!S->ok) puts("(mount table unavailable)");
}

/* ================= main ================= */
static void usage(FILE *o)
{
    fputs("usage: au-system [--json] [--root DIR] [--max N] {summary|processes|network|storage|all}\n"
          "       au-system --version | --help\n"
          "Read-only system information. --root reads proc-style fixture data from DIR.\n", o);
}

int main(int argc, char **argv)
{
    const char *cmd = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--json")) g_json = 1;
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) {
            g_root = argv[++i];
            if (!*g_root || strlen(g_root) > 256) { fputs("au-system: --root path empty or too long\n", stderr); return 2; }
        } else if (!strcmp(argv[i], "--max") && i + 1 < argc) {
            char *e; ou64 v = parse_u64(argv[++i], &e, 10);
            if (!v.ok || *e || v.v < 1 || v.v > REC_HARD_MAX) { fputs("au-system: --max must be 1..4096\n", stderr); return 2; }
            g_max = (unsigned)v.v;
        } else if (!strcmp(argv[i], "--version")) { puts("au-system " AU_VERSION); return 0; }
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(stdout); return 0; }
        else if (argv[i][0] != '-' && !cmd) cmd = argv[i];
        else { usage(stderr); return 2; }
    }
    if (!cmd) { usage(stderr); return 2; }
    int all = !strcmp(cmd, "all");
    int ds = all || !strcmp(cmd, "summary"), dp = all || !strcmp(cmd, "processes"),
        dn = all || !strcmp(cmd, "network"), dt = all || !strcmp(cmd, "storage");
    if (!(ds || dp || dn || dt)) { usage(stderr); return 2; }

    summary_t s; plist_t L; net_t N; stor_t S;
    memset(&L, 0, sizeof L); memset(&N, 0, sizeof N); memset(&S, 0, sizeof S);
    if (ds) collect_summary(&s);
    if (dp) collect_processes(&L);
    if (dn) collect_network(&N);
    if (dt) collect_storage(&S);

    if (g_json) {
        printf("{\"schema\":\"au-system/1\",\"version\":\"" AU_VERSION "\",\"source\":\"%s\",", g_root ? "fixture" : "live");
        int first = 1;
#define SEP() do { if (!first) putchar(','); first = 0; } while (0)
        if (ds) { SEP(); print_summary(&s); }
        if (dp) { SEP(); print_processes(&L); }
        if (dn) { SEP(); print_network(&N); }
        if (dt) { SEP(); print_storage(&S); }
        SEP(); fputs("\"warnings\":[", stdout);
        for (unsigned i = 0; i < g_nwarn; i++) { if (i) putchar(','); jstr(g_warn[i]); }
        printf("],\"warnings_dropped\":%u}\n", g_warn_dropped);
    } else {
        if (ds) { print_summary(&s); if (dp || dn || dt) putchar('\n'); }
        if (dp) { print_processes(&L); if (dn || dt) putchar('\n'); }
        if (dn) { print_network(&N); if (dt) putchar('\n'); }
        if (dt) print_storage(&S);
        for (unsigned i = 0; i < g_nwarn; i++) { char w[128]; hsafe(w, sizeof w, g_warn[i]); fprintf(stderr, "warning: %s\n", w); }
    }
    free(L.v); free(N.ifs); free(N.rt); free(S.v);
    if (fflush(stdout) != 0 || ferror(stdout)) return 1;
    return 0;
}
