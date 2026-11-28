/*
 * test_sysdata.c - behavioural tests for tools/system-panels/sysdata.{c,h}.
 *
 * Builds temporary proc/sys fixture trees under $TMPDIR per case and drives
 * the real API with deterministic caller-supplied monotonic times. sysdata.c
 * is compiled into this translation unit unmodified (SYSDATA_API static).
 *
 * Usage: test_sysdata [--strict] [--live]
 *   Known contract defects are reported as XFAIL (exit 0) unless --strict.
 *   --live adds a smoke pass against the real /proc (no value assertions).
 */
#define _GNU_SOURCE
#define SYSDATA_API static
#include "../sysdata.c"

#include <dirent.h>
#include <stdarg.h>
#include <sys/stat.h>

static int fails, passes, xfails, xpasses, strict;
static char root[SP_PATH_MAX];
static const char *cur;

#define CHECK(c) check_((c), #c, __LINE__, 0)
#define KNOWN(c) check_((c), #c, __LINE__, 1)   /* expected to fail: documented defect */
static void check_(int ok, const char *e, int line, int known)
{
    if (ok && !known) { passes++; return; }
    if (ok && known) { xpasses++; printf("XPASS %s:%d %s (defect fixed?)\n", cur, line, e); return; }
    if (known && !strict) { xfails++; printf("XFAIL %s:%d %s\n", cur, line, e); return; }
    fails++;
    printf("FAIL  %s:%d %s\n", cur, line, e);
}

/* ---------------------------------------------------------- fixtures --- */

static void mkdirs(const char *path)
{
    char t[SP_PATH_MAX];
    snprintf(t, sizeof t, "%s", path);
    for (char *p = t + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(t, 0755); *p = '/'; }
    mkdir(t, 0755);
}

static void wf(const char *rel, const char *fmt, ...)
{
    char p[SP_PATH_MAX * 2];
    snprintf(p, sizeof p, "%s%s", root, rel);
    char d[sizeof p];
    snprintf(d, sizeof d, "%s", p);
    char *sl = strrchr(d, '/');
    if (sl) { *sl = 0; mkdirs(d); }
    FILE *f = fopen(p, "w");
    if (!f) { perror(p); exit(2); }
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fclose(f);
}

static void rmtree(const char *p)
{
    DIR *d = opendir(p);
    if (!d) { unlink(p); return; }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char c[SP_PATH_MAX * 2];
        snprintf(c, sizeof c, "%s/%s", p, e->d_name);
        struct stat st;
        if (!lstat(c, &st) && S_ISDIR(st.st_mode)) { chmod(c, 0755); rmtree(c); } else unlink(c);
    }
    closedir(d);
    rmdir(p);
}

static void begin(const char *name)
{
    cur = name;
    const char *t = getenv("TMPDIR");
    snprintf(root, sizeof root, "%s/sysdata-XXXXXX", t && *t ? t : "/tmp");
    if (!mkdtemp(root)) { perror("mkdtemp"); exit(2); }
}
static void end(void) { rmtree(root); }

/* stat line: pid (comm) state ppid ... utime stime ... threads . start . rss */
static void proc_stat(int pid, const char *comm, char st, unsigned long long ut, unsigned long long stt,
                      unsigned long long start, unsigned long long rss)
{
    char rel[64];
    snprintf(rel, sizeof rel, "/proc/%d/stat", pid);
    wf(rel, "%d (%s) %c 1 %d %d 0 -1 4194560 10 0 0 0 %llu %llu 0 0 20 0 3 0 %llu 123456 %llu 0\n",
       pid, comm, st, pid, pid, ut, stt, start, rss);
}

static void base_system(void)
{
    wf("/uname", "Linux 6.1.0-test armv7l\n");
    wf("/proc/uptime", "12345.67 40000.12\n");
    wf("/proc/loadavg", "0.52 0.30 0.10 2/187 4242\n");
    wf("/proc/meminfo", "MemTotal:        1024000 kB\nMemFree:          100000 kB\nMemAvailable:     600000 kB\n"
                        "Buffers:           1000 kB\nCached:           20000 kB\nSwapTotal:             0 kB\nSwapFree:              0 kB\n");
    wf("/proc/stat", "cpu  100 0 100 800 0 0 0 0 0 0\ncpu0 100 0 100 800 0 0 0 0 0 0\n");
}

static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    while (readdir(d)) n++;
    closedir(d);
    return n;
}

static int has_warn(const char (*w)[SP_WARN_LEN], uint32_t n, const char *needle)
{
    for (uint32_t i = 0; i < n; i++) if (strstr(w[i], needle)) return 1;
    return 0;
}

static struct sp_sampler S;
static struct sp_system Y, Y2;
static struct sp_network N;

static const struct sp_proc *findp(const struct sp_system *y, int pid)
{
    for (uint32_t i = 0; i < y->nproc; i++) if (y->procs[i].pid == pid) return &y->procs[i];
    return NULL;
}
static const struct sp_iface *findif(const struct sp_network *n, const char *nm)
{
    for (uint32_t i = 0; i < n->nif; i++) if (!strcmp(n->ifs[i].name, nm)) return &n->ifs[i];
    return NULL;
}

/* ------------------------------------------------------------ parsing --- */

static void t_parse_numbers(void)
{
    cur = "parse_numbers";
    char *e;
    sp_u64 v = sp_parse_u64("18446744073709551615", &e, 10);
    CHECK(v.ok && v.v == UINT64_MAX && !*e);
    v = sp_parse_u64("18446744073709551616", &e, 10);
    CHECK(!v.ok);
    v = sp_parse_u64("-1", &e, 10);
    CHECK(!v.ok);
    v = sp_parse_u64("  42x", &e, 10);
    CHECK(v.ok && v.v == 42 && *e == 'x');
    v = sp_parse_u64("", &e, 10);
    CHECK(!v.ok);
    sp_u64 ms = sp_parse_seconds_ms("1.23456", &e);
    CHECK(ms.ok && ms.v == 1234);
    ms = sp_parse_seconds_ms("18446744073709551.615", &e);
    CHECK(ms.ok && ms.v == 18446744073709551615ULL);
    ms = sp_parse_seconds_ms("18446744073709552", &e);   /* *1000 overflows */
    CHECK(!ms.ok);
    CHECK(sp_mask_prefix(0) == 0 && sp_mask_prefix(0xffffffffu) == 32 && sp_mask_prefix(0xffffff00u) == 24);
    CHECK(sp_mask_prefix(0xff00ff00u) == 255 && sp_mask_prefix(0x00ffffffu) == 255);
}

static void t_format(void)
{
    cur = "format";
    char b[64], one[1] = {'x'}, small[4];
    CHECK(!strcmp(sp_fmt_bytes((sp_u64){UINT64_MAX, 1}, b, sizeof b), "16.0 EiB"));
    CHECK(!strcmp(sp_fmt_bytes((sp_u64){1023, 1}, b, sizeof b), "1023 B"));
    CHECK(!strcmp(sp_fmt_bytes((sp_u64){1536, 1}, b, sizeof b), "1.5 KiB"));
    CHECK(!strcmp(sp_fmt_bytes((sp_u64){5, 0}, b, sizeof b), "n/a"));
    CHECK(!strcmp(sp_fmt_rate((sp_u64){2048, 1}, b, sizeof b), "2.0 KiB/s"));
    CHECK(!strcmp(sp_fmt_uptime((sp_u64){90061000, 1}, b, sizeof b), "1d 01:01:01"));
    CHECK(!strcmp(sp_fmt_permille(1000, b, sizeof b), "100.0%") && !strcmp(sp_fmt_permille(-1, b, sizeof b), "n/a"));
    CHECK(!strcmp(sp_fmt_permille(7, b, sizeof b), "0.7%"));
    sp_fmt_bytes((sp_u64){UINT64_MAX, 1}, small, sizeof small);
    CHECK(strlen(small) == 3);
    sp_sanitize(one, 1, "abc");
    CHECK(one[0] == 0);
    sp_sanitize(b, sizeof b, "a\tb\x1b[31m\xc3\xa9");
    CHECK(!strcmp(b, "a?b?[31m??"));
    CHECK(!strcmp(sp_src_name(SP_SRC_DENIED), "permission denied") && !strcmp(sp_src_name(99), "?"));
}

/* ------------------------------------------------------------- system --- */

static void t_summary_good(void)
{
    begin("summary_good");
    base_system();
    sp_sampler_init(&S, root);
    sp_system_collect(&S, &Y, 10000);
    CHECK(Y.uname_ok && !strcmp(Y.machine, "armv7l"));
    CHECK(Y.uptime_ms.ok && Y.uptime_ms.v == 12345670 && Y.idle_ms.v == 40000120);
    CHECK(Y.load_ok && !strcmp(Y.load[0], "0.52") && Y.tasks_total.v == 187 && Y.tasks_runnable.v == 2);
    CHECK(Y.mem_total.v == 1024000ULL * 1024 && Y.mem_avail.v == 600000ULL * 1024 && Y.swap_total.ok && Y.swap_total.v == 0);
    CHECK(Y.seq == 1 && Y.interval_ms == 0 && Y.cpu_permille == -1 && Y.proc_dir_status == SP_SRC_OK);
    CHECK(Y.nwarn == 0);
    sp_sampler_close(&S);
    end();
}

static void t_summary_bad(void)
{
    begin("summary_missing_malformed");
    wf("/uname", "Linux onlytwo\n");
    wf("/proc/uptime", "abc\n");
    wf("/proc/loadavg", "0.5 1..2 x 1/2 3\n");
    /* a 2000-byte line must be skipped without hiding the next key; huge kB overflows */
    char longl[2100]; memset(longl, 'A', 2000); longl[2000] = 0;
    wf("/proc/meminfo", "Junk: %s\nMemTotal: 1024 kB\nMemFree: 18446744073709551615 kB\nMemAvailable: 12 MB\nCached:\n", longl);
    mkdirs(root);
    sp_sampler_init(&S, root);
    sp_system_collect(&S, &Y, 1);
    CHECK(!Y.uname_ok && has_warn(Y.warn, Y.nwarn, "uname"));
    CHECK(!Y.uptime_ms.ok && has_warn(Y.warn, Y.nwarn, "uptime: malformed"));
    CHECK(!Y.load_ok && Y.load[0][0] == 0 && has_warn(Y.warn, Y.nwarn, "loadavg"));
    CHECK(Y.mem_total.ok && Y.mem_total.v == 1024 * 1024);
    CHECK(!Y.mem_free.ok && has_warn(Y.warn, Y.nwarn, "bad MemFree"));
    CHECK(!Y.mem_avail.ok);                     /* unknown unit is not guessed */
    CHECK(!Y.cached.ok);
    CHECK(Y.proc_dir_status == SP_SRC_OK && Y.nproc == 0 && Y.seq == 1);   /* /proc exists, no pids */
    end();

    begin("summary_all_missing");
    sp_sampler_init(&S, root);
    sp_system_collect(&S, &Y, 1);
    CHECK(!Y.uname_ok && !Y.uptime_ms.ok && !Y.load_ok && !Y.mem_total.ok && Y.cpu_permille == -1);
    CHECK(has_warn(Y.warn, Y.nwarn, "meminfo: unavailable") && Y.proc_dir_status == SP_SRC_MISSING && Y.seq == 1);
    end();
}

static void t_proc_names(void)
{
    begin("proc_names_and_malformed");
    base_system();
    proc_stat(1, "init", 'S', 1, 1, 5, 100);
    proc_stat(2, "a b", 'R', 1, 1, 6, 10);
    proc_stat(3, "x) R 9 (y", 'S', 1, 1, 7, 10);           /* parentheses inside comm */
    proc_stat(4, "", 'Z', 0, 0, 8, 0);
    proc_stat(5, "0123456789012345678901234567890123456789", 'D', 1, 1, 9, 1);
    proc_stat(6, "tab\there\x01", 'T', 1, 1, 10, 1);
    wf("/proc/7/stat", "7 no-parens S 1\n");                 /* malformed */
    wf("/proc/8/stat", "8 (bad) SS 1\n");                    /* malformed state */
    wf("/proc/9/stat", "");                                 /* exited: empty */
    mkdirs(strcat(strcpy((char[600]){0}, root), "/proc/10")); /* dir without stat: vanished */
    wf("/proc/11/stat", "11 (short) S\n");                   /* only state: fields unavailable */
    wf("/proc/12/stat", "12 (neg) S -4 1 1 0 -1 0 0 0 0 0 x 2 0 0 20 0 1 0 5 1 -7\n");
    wf("/proc/self/stat", "x\n");                           /* non-numeric entries ignored */
    wf("/proc/0/stat", "0 (zero) S 0\n");
    wf("/proc/2147483648/stat", "2147483648 (big) S 0\n");
    wf("/proc/12345678901/stat", "x (eleven) S 0\n");
    sp_sampler_init(&S, root);
    sp_system_collect(&S, &Y, 1000);
    CHECK(Y.proc_seen == 12);
    CHECK(Y.nproc == 8 && Y.proc_malformed == 2 && Y.proc_vanished == 2 && Y.proc_denied == 0);
    for (uint32_t i = 1; i < Y.nproc; i++) CHECK(Y.procs[i - 1].pid < Y.procs[i].pid);
    const struct sp_proc *p = findp(&Y, 2);
    CHECK(p && !strcmp(p->name, "a b") && p->state == 'R' && p->ppid == 1);
    p = findp(&Y, 3);
    CHECK(p && !strcmp(p->name, "x) R 9 (y") && p->state == 'S' && p->start_ticks.v == 7);
    p = findp(&Y, 4);
    CHECK(p && p->name[0] == 0 && p->state == 'Z');
    p = findp(&Y, 5);
    CHECK(p && strlen(p->name) == SP_NAME_MAX - 1 && !strncmp(p->name, "0123456789", 10));
    p = findp(&Y, 6);
    CHECK(p && !strcmp(p->name, "tab\there\x01"));          /* raw; caller sanitizes */
    p = findp(&Y, 1);
    CHECK(p && p->rss_bytes.ok && p->rss_bytes.v == 100ULL * (uint64_t)S.page_size && p->threads.v == 3 && p->cpu_ticks.v == 2);
    p = findp(&Y, 11);
    CHECK(p && p->state == 'S' && p->ppid == -1 && !p->cpu_ticks.ok && !p->rss_bytes.ok && !p->start_ticks.ok);
    p = findp(&Y, 12);
    CHECK(p && p->ppid == -1 && !p->cpu_ticks.ok && !p->rss_bytes.ok && p->start_ticks.v == 5);
    CHECK(Y.n_running == 1 && Y.n_sleeping == 4 && Y.n_zombie == 1 && Y.n_disk == 1 && Y.n_stopped == 1);
    CHECK(Y.n_running + Y.n_sleeping + Y.n_disk + Y.n_zombie + Y.n_stopped + Y.n_other == Y.nproc);
    end();
}

static void t_proc_denied(void)
{
    begin("proc_denied");
    if (geteuid() == 0) { printf("SKIP  proc_denied (running as root)\n"); end(); return; }
    base_system();
    proc_stat(1, "init", 'S', 1, 1, 5, 1);
    proc_stat(2, "secret", 'S', 1, 1, 5, 1);
    char p[700]; snprintf(p, sizeof p, "%s/proc/2/stat", root);
    chmod(p, 0);
    sp_sampler_init(&S, root);
    sp_system_collect(&S, &Y, 1000);
    CHECK(Y.nproc == 1 && Y.proc_denied == 1 && Y.proc_seen == 2);
    chmod(p, 0644);
    snprintf(p, sizeof p, "%s/proc", root);
    chmod(p, 0);
    sp_system_collect(&S, &Y, 2000);
    CHECK(Y.proc_dir_status == SP_SRC_DENIED && Y.nproc == 0);
    chmod(p, 0755);
    end();
}

static void make_procs(int n, int first)
{
    for (int i = 0; i < n; i++) proc_stat(first + i, "w", 'S', 10, 10, 100 + (unsigned)i, 1);
}

static void t_budget_and_snapshot(void)
{
    begin("budget_steps_stable_snapshot");
    base_system();
    make_procs(10, 100);
    sp_sampler_init(&S, root);
    sp_system_collect(&S, &Y, 1000);
    CHECK(Y.seq == 1 && Y.nproc == 10 && Y.steps == 1);
    memcpy(&Y2, &Y, sizeof Y);
    int more = 0, r;
    while ((r = sp_system_step(&S, &Y, 2000, 3, 0)) == SP_STEP_MORE) {
        more++;
        CHECK(!memcmp(&Y, &Y2, sizeof Y));                   /* untouched until DONE */
        if (more > 20) break;
    }
    CHECK(r == SP_STEP_DONE && more >= 3 && more <= 4);
    CHECK(Y.seq == 2 && Y.nproc == 10 && Y.steps == (uint32_t)more + 1 && Y.interval_ms == 1000);
    /* max_us budget: every call examines at least one entry so a pass always progresses */
    int calls = 0;
    do calls++; while (sp_system_step(&S, &Y, 3000, 0, 1) == SP_STEP_MORE && calls < 100);
    CHECK(calls <= 11 && Y.seq == 3 && Y.nproc == 10);
    /* sp_system_collect abandons a half-finished pass and starts fresh */
    CHECK(sp_system_step(&S, &Y, 4000, 2, 0) == SP_STEP_MORE);
    sp_system_collect(&S, &Y, 4100);
    CHECK(Y.seq == 4 && Y.nproc == 10 && Y.mono_ms == 4100 && Y.steps == 1);
    sp_sampler_close(&S);
    end();
}

static void t_fd_cleanup(void)
{
    begin("descriptor_cleanup");
    base_system();
    make_procs(5, 10);
    int base = count_fds();
    sp_sampler_init(&S, root);
    CHECK(sp_system_step(&S, &Y, 1000, 1, 0) == SP_STEP_MORE);
    CHECK(count_fds() == base + 1);                          /* one /proc handle while active */
    sp_sampler_abort(&S);
    CHECK(count_fds() == base && !S.pass_active && S.dir == NULL);
    sp_sampler_abort(&S);                                    /* idempotent */
    CHECK(sp_system_step(&S, &Y, 2000, 2, 0) == SP_STEP_MORE);
    sp_sampler_close(&S);
    CHECK(count_fds() == base && !strcmp(S.root, root));     /* close keeps root, drops history */
    for (int i = 0; i < 300; i++) { sp_system_collect(&S, &Y, 3000 + (uint64_t)i * 1000); sp_network_collect(&S, &N, 3000 + (uint64_t)i * 1000); }
    CHECK(count_fds() == base && Y.seq == 300);
    end();
}

static void t_disappear_midpass(void)
{
    begin("disappear_mid_pass");
    base_system();
    make_procs(20, 200);
    sp_sampler_init(&S, root);
    CHECK(sp_system_step(&S, &Y, 1000, 5, 0) == SP_STEP_MORE);
    char p[700];
    for (int i = 0; i < 20; i += 2) {                        /* half the processes exit */
        snprintf(p, sizeof p, "%s/proc/%d", root, 200 + i);
        rmtree(p);
    }
    while (sp_system_step(&S, &Y, 1000, 5, 0) == SP_STEP_MORE) { }
    /* readdir may or may not still return removed names; accounting must balance either way */
    CHECK(Y.nproc + Y.proc_vanished + Y.proc_denied + Y.proc_malformed + Y.proc_omitted == Y.proc_seen);
    CHECK(Y.nproc >= 10 && Y.nproc <= 20 && Y.proc_malformed == 0);
    for (int i = 1; i < 20; i += 2) CHECK(findp(&Y, 200 + i) != NULL);
    sp_sampler_close(&S);
    end();
}

static void t_proc_cap(void)
{
    begin("proc_cap_omitted");
    base_system();
    make_procs(SP_PROC_MAX + 7, 1000);
    sp_sampler_init(&S, root);
    sp_system_collect(&S, &Y, 1000);
    CHECK(Y.nproc == SP_PROC_MAX && Y.proc_omitted == 7 && Y.proc_seen == SP_PROC_MAX + 7);
    CHECK(has_warn(Y.warn, Y.nwarn, "not listed"));
    sp_system_collect(&S, &Y, 2000);                         /* history buffer stays in bounds */
    CHECK(Y.nproc == SP_PROC_MAX && S.nprev_proc <= SP_PROC_MAX);
    end();
}

static void t_cpu_deltas(void)
{
    begin("cpu_deltas_clocks");
    base_system();
    proc_stat(10, "busy", 'R', 100, 0, 500, 1);
    proc_stat(11, "reused", 'S', 100, 0, 600, 1);
    sp_sampler_init(&S, root);
    long hz = S.clk_tck;
    sp_system_collect(&S, &Y, 10000);
    CHECK(Y.cpu_permille == -1 && findp(&Y, 10)->cpu_permille == -1);
    /* +250 busy +750 idle ticks: 25.0 %; process 10 used hz/2 ticks in 1 s: 50.0 % */
    wf("/proc/stat", "cpu  200 0 250 1550 0 0 0 0 0 0\n");
    proc_stat(10, "busy", 'R', 100 + (unsigned long long)hz / 2, 0, 500, 1);
    proc_stat(11, "reused", 'S', 900, 0, 601, 1);            /* same pid, new start time */
    sp_system_collect(&S, &Y, 11000);
    CHECK(Y.interval_ms == 1000 && Y.cpu_permille == 250 && !Y.cpu_reset);
    CHECK(findp(&Y, 10)->cpu_permille == 500);
    CHECK(findp(&Y, 11)->cpu_permille == -1);
    /* equal clock: no rate */
    wf("/proc/stat", "cpu  300 0 250 1650 0 0 0 0 0 0\n");
    sp_system_collect(&S, &Y, 11000);
    CHECK(Y.cpu_permille == -1 && Y.interval_ms == 0 && findp(&Y, 10)->cpu_permille == -1);
    /* decreasing clock: no rate, and interval must not wrap */
    wf("/proc/stat", "cpu  400 0 250 1750 0 0 0 0 0 0\n");
    sp_system_collect(&S, &Y, 10500);
    CHECK(Y.cpu_permille == -1 && findp(&Y, 10)->cpu_permille == -1);
    CHECK(Y.interval_ms < 3600000u);                         /* D1: wraps to ~2^64 */
    /* stale interval (>60 s): no rate */
    wf("/proc/stat", "cpu  500 0 250 1850 0 0 0 0 0 0\n");
    sp_system_collect(&S, &Y, 10500 + SP_RATE_MAX_MS + 1);
    CHECK(Y.cpu_permille == -1);
    /* boundary: exactly SP_RATE_MIN_MS gives a rate, one less does not */
    wf("/proc/stat", "cpu  600 0 250 1950 0 0 0 0 0 0\n");
    uint64_t t = 10500 + SP_RATE_MAX_MS + 1 + SP_RATE_MIN_MS;
    sp_system_collect(&S, &Y, t);
    CHECK(Y.cpu_permille == 500);
    wf("/proc/stat", "cpu  700 0 250 2050 0 0 0 0 0 0\n");
    sp_system_collect(&S, &Y, t + SP_RATE_MIN_MS - 1);
    CHECK(Y.cpu_permille == -1);
    /* counters go backwards (e.g. CPU hot-unplug): reset, no rate; next sample recovers */
    wf("/proc/stat", "cpu  10 0 10 10 0 0 0 0 0 0\n");
    t += 2000; sp_system_collect(&S, &Y, t);
    CHECK(Y.cpu_reset && Y.cpu_permille == -1);
    wf("/proc/stat", "cpu  110 0 10 10 0 0 0 0 0 0\n");
    t += 1000; sp_system_collect(&S, &Y, t);
    CHECK(!Y.cpu_reset && Y.cpu_permille == 1000);
    /* malformed cpu line drops history */
    wf("/proc/stat", "intr 1 2 3\n");
    t += 1000; sp_system_collect(&S, &Y, t);
    CHECK(Y.cpu_permille == -1 && has_warn(Y.warn, Y.nwarn, "stat"));
    wf("/proc/stat", "cpu  210 0 10 10 0 0 0 0 0 0\n");
    t += 1000; sp_system_collect(&S, &Y, t);
    CHECK(Y.cpu_permille == -1);
    /* summed counters overflow u64 */
    wf("/proc/stat", "cpu  18446744073709551615 1 0 0\n");
    t += 1000; sp_system_collect(&S, &Y, t);
    CHECK(Y.cpu_permille == -1 && has_warn(Y.warn, Y.nwarn, "counters malformed"));
    end();
}

static void t_abort_cpu_history(void)
{
    begin("abort_keeps_history_consistent");
    base_system();
    proc_stat(10, "busy", 'R', 100, 0, 500, 1);
    make_procs(4, 20);
    sp_sampler_init(&S, root);
    long hz = S.clk_tck;
    sp_system_collect(&S, &Y, 100000);                       /* T1 */
    wf("/proc/stat", "cpu  200 0 100 900 0 0 0 0 0 0\n");
    CHECK(sp_system_step(&S, &Y, 101000, 1, 0) == SP_STEP_MORE);  /* T2, then abandoned */
    sp_sampler_abort(&S);
    wf("/proc/stat", "cpu  300 0 100 1000 0 0 0 0 0 0\n");
    proc_stat(10, "busy", 'R', 100 + (unsigned long long)hz, 0, 500, 1);
    sp_system_collect(&S, &Y, 102000);                       /* T3 */
    /* process deltas span T1..T3 (2 s, hz ticks): 50 % */
    CHECK(Y.interval_ms == 2000 && findp(&Y, 10)->cpu_permille == 500);
    /* system CPU delta silently spans T2..T3 only, while interval_ms says T1..T3 */
    CHECK(Y.cpu_permille == 400 || Y.cpu_permille == -1);                          /* D2: T1..T3 = 200 busy of 500; T2..T3 gives 250 */
    end();
}

static void t_proc_missing_root(void)
{
    begin("init_root_too_long");
    char lng[SP_PATH_MAX + 10]; memset(lng, 'a', sizeof lng - 1); lng[sizeof lng - 1] = 0;
    CHECK(sp_sampler_init(&S, lng) == -1 && S.root[0] == 0);
    end();
}

/* ------------------------------------------------------------ network --- */

static void net_dev(const char *lines)
{
    wf("/proc/net/dev", "Inter-|   Receive                                                |  Transmit\n"
                        " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n%s", lines);
}
static void devline(char *b, size_t n, const char *nm, unsigned long long rx, unsigned long long tx)
{
    snprintf(b, n, "%6s: %llu 10 1 2 0 0 0 0 %llu 20 3 4 0 0 0 0\n", nm, rx, tx);
}
static void sysfs(const char *nm, int idx)
{
    char rel[128];
    snprintf(rel, sizeof rel, "/sys/class/net/%s/ifindex", nm); wf(rel, "%d\n", idx);
    snprintf(rel, sizeof rel, "/sys/class/net/%s/mtu", nm); wf(rel, "1500\n");
    snprintf(rel, sizeof rel, "/sys/class/net/%s/flags", nm); wf(rel, "0x1003\n");
    snprintf(rel, sizeof rel, "/sys/class/net/%s/operstate", nm); wf(rel, "up\n");
    snprintf(rel, sizeof rel, "/sys/class/net/%s/carrier", nm); wf(rel, "1\n");
    snprintf(rel, sizeof rel, "/sys/class/net/%s/address", nm); wf(rel, "02:00:00:00:00:%02x\n", idx);
}

static void set_eth0(unsigned long long rx, unsigned long long tx)
{
    char a[200], b[200];
    devline(a, sizeof a, "lo", 500, 500);
    devline(b, sizeof b, "eth0", rx, tx);
    char all[400]; snprintf(all, sizeof all, "%s%s", a, b);
    net_dev(all);
}

static void t_net_basic(void)
{
    begin("network_parse");
    set_eth0(1000, 2000);
    sysfs("lo", 1); sysfs("eth0", 2);
    wf("/sys/class/net/eth0/carrier", "\n");                 /* unreadable while down */
    wf("/proc/net/wireless", "Inter-| sta-|   Quality        |   Discarded packets\n face | tus | link level noise |  nwid  crypt\n"
                             "  eth0: 0000   70.  -40.  -256        0      0\n ghost: 0000 1. 2. 3\n");
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 5000);
    CHECK(N.dev_status == SP_SRC_OK && N.nif == 2 && N.if_bad == 0 && N.seq == 1);
    const struct sp_iface *I = findif(&N, "eth0");
    CHECK(I && I->rx_bytes.v == 1000 && I->tx_bytes.v == 2000 && I->rx_errs.v == 1 && I->tx_drop.v == 4);
    CHECK(I && I->ifindex.v == 2 && I->mtu.v == 1500 && I->flags.v == 0x1003 && !strcmp(I->operstate, "up"));
    CHECK(I && I->carrier == -1 && !strcmp(I->mac, "02:00:00:00:00:02"));
    CHECK(I && I->wireless && I->wl_link_ok && I->wl_link == 70 && I->wl_level == -40);
    CHECK(I && !I->rx_bps.ok && N.interval_ms == 0);
    CHECK(findif(&N, "lo")->carrier == 1 && !findif(&N, "lo")->wireless);
    CHECK(N.inet6_status == SP_SRC_MISSING && N.route_status == SP_SRC_MISSING && N.ipv4_status == SP_SRC_MISSING);
    end();

    begin("network_dev_malformed");
    char longl[1500]; memset(longl, '9', 1400); longl[1400] = 0;
    char body[4000];
    snprintf(body, sizeof body,
             "  eth0: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n"
             "  bad0: 1 2 3\n"                               /* too few counters */
             "  neg0: -1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n"
             "nocolon 1 2 3\n"
             "  big0: 18446744073709551616 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n"
             "  lng0: %s\n"
             "  a/b: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n"
             "  wlan0: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n", longl);
    net_dev(body);
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1);
    CHECK(N.nif == 3 && N.if_bad == 5);
    const struct sp_iface *B = findif(&N, "big0");
    CHECK(B && !B->rx_bytes.ok && B->rx_packets.v == 2 && has_warn(N.warn, N.nwarn, "out of range"));
    CHECK(findif(&N, "wlan0") && !findif(&N, "wlan0")->ifindex.ok && findif(&N, "wlan0")->carrier == -1);
    end();

    begin("network_dev_missing_empty");
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1);
    CHECK(N.dev_status == SP_SRC_MISSING && N.nif == 0 && has_warn(N.warn, N.nwarn, "missing"));
    wf("/proc/net/dev", "");
    sp_network_collect(&S, &N, 2);
    CHECK(N.dev_status == SP_SRC_MALFORMED);
    end();
}

static void t_net_rates(void)
{
    begin("network_rates_identity_clocks");
    set_eth0(1000, 2000);
    sysfs("lo", 1); sysfs("eth0", 2);
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 10000);
    set_eth0(1000 + 4096, 2000 + 1000);
    sp_network_collect(&S, &N, 12000);
    const struct sp_iface *I = findif(&N, "eth0");
    CHECK(N.interval_ms == 2000 && I->rx_bps.ok && I->rx_bps.v == 2048 && I->tx_bps.v == 500 && !I->rx_reset);
    CHECK(findif(&N, "lo")->rx_bps.ok && findif(&N, "lo")->rx_bps.v == 0);
    /* equal clock */
    set_eth0(9000, 9000);
    sp_network_collect(&S, &N, 12000);
    I = findif(&N, "eth0");
    CHECK(!I->rx_bps.ok && !I->tx_bps.ok && N.interval_ms == 0);
    /* decreasing clock: no rate, no wrap, no false reset */
    set_eth0(1, 1);
    sp_network_collect(&S, &N, 11000);
    I = findif(&N, "eth0");
    CHECK(!I->rx_bps.ok && N.interval_ms == 0 && !I->rx_reset);
    /* counter reset (driver reload): flagged, no rate, next sample recovers */
    set_eth0(100000, 100000);
    sp_network_collect(&S, &N, 12000);
    set_eth0(50, 50);
    sp_network_collect(&S, &N, 13000);
    I = findif(&N, "eth0");
    CHECK(I->rx_reset && I->tx_reset && !I->rx_bps.ok);
    set_eth0(1050, 50);
    sp_network_collect(&S, &N, 14000);
    I = findif(&N, "eth0");
    CHECK(!I->rx_reset && I->rx_bps.v == 1000 && I->tx_bps.ok && I->tx_bps.v == 0);
    /* 32-bit counter wrap: one unavailable sample (documented) */
    set_eth0(4294967000ULL, 0);
    sp_network_collect(&S, &N, 15000);
    set_eth0(200, 0);
    sp_network_collect(&S, &N, 16000);
    CHECK(findif(&N, "eth0")->rx_reset && !findif(&N, "eth0")->rx_bps.ok);
    /* huge 64-bit delta: no overflow in d*1000 */
    set_eth0(0, 0);
    sp_network_collect(&S, &N, 17000);
    set_eth0(18446744073709551000ULL, 0);
    sp_network_collect(&S, &N, 18000);
    I = findif(&N, "eth0");
    CHECK(I->rx_bps.ok && I->rx_bps.v == 18446744073709551000ULL / 1000 * 1000);
    /* interval bounds */
    set_eth0(0, 0); sp_network_collect(&S, &N, 20000);
    set_eth0(1000, 0); sp_network_collect(&S, &N, 20000 + SP_RATE_MIN_MS - 1);
    CHECK(!findif(&N, "eth0")->rx_bps.ok);
    set_eth0(2000, 0); sp_network_collect(&S, &N, 20000 + SP_RATE_MIN_MS - 1 + SP_RATE_MAX_MS + 1);
    CHECK(!findif(&N, "eth0")->rx_bps.ok);
    set_eth0(3000, 0); sp_network_collect(&S, &N, 20000 + SP_RATE_MIN_MS + SP_RATE_MAX_MS + SP_RATE_MAX_MS);
    CHECK(findif(&N, "eth0")->rx_bps.ok && findif(&N, "eth0")->rx_bps.v == 1000 / 60);
    end();

    begin("network_identity_change");
    set_eth0(1000, 1000);
    sysfs("lo", 1); sysfs("eth0", 2);
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1000);
    /* same name, new ifindex (interface recreated): no rate, counters lower but no reset claimed */
    sysfs("eth0", 7);
    set_eth0(10, 10);
    sp_network_collect(&S, &N, 2000);
    const struct sp_iface *I2 = findif(&N, "eth0");
    CHECK(!I2->rx_bps.ok && !I2->rx_reset);
    set_eth0(1010, 10);
    sp_network_collect(&S, &N, 3000);
    CHECK(findif(&N, "eth0")->rx_bps.v == 1000);
    /* rename: same ifindex 7 under a new name gives no rate */
    char a[200], b[200], all[400];
    devline(a, sizeof a, "lo", 500, 500); devline(b, sizeof b, "wan0", 5000, 10);
    snprintf(all, sizeof all, "%s%s", a, b); net_dev(all);
    sysfs("wan0", 7);
    sp_network_collect(&S, &N, 4000);
    CHECK(findif(&N, "wan0") && !findif(&N, "wan0")->rx_bps.ok && !findif(&N, "eth0"));
    /* missing ifindex: never rated */
    char p[700]; snprintf(p, sizeof p, "%s/sys/class/net/wan0/ifindex", root); unlink(p);
    sp_network_collect(&S, &N, 5000);
    sp_network_collect(&S, &N, 6000);
    CHECK(!findif(&N, "wan0")->rx_bps.ok && !findif(&N, "wan0")->ifindex.ok);
    end();
}

static void t_net_cap(void)
{
    begin("network_interface_cap");
    char body[16384]; size_t o = 0;
    for (int i = 0; i < SP_IF_MAX + 3; i++) {
        char nm[16]; snprintf(nm, sizeof nm, "v%d", i);
        devline(body + o, sizeof body - o, nm, (unsigned)i, 0);
        o += strlen(body + o);
        sysfs(nm, 100 + i);
    }
    net_dev(body);
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1000);
    sp_network_collect(&S, &N, 2000);
    CHECK(N.nif == SP_IF_MAX && N.if_omit == 3 && S.nprev_if == SP_IF_MAX && has_warn(N.warn, N.nwarn, "not listed"));
    end();
}

static void t_addrs(void)
{
    begin("addresses_ipv4_ipv6");
    net_dev("");
    wf("/ipv4-addrs", "eth0 192.168.1.20 24\nlo 127.0.0.1 8\neth0 10.0.0.1 33\neth0 300.1.1.1 24\n"
                      "0123456789012345678901234567890123 1.2.3.4 8\neth0 1.2.3.4\nwlan0 0.0.0.0 0\n");
    wf("/proc/net/if_inet6",
       "00000000000000000000000000000001 01 80 10 80       lo\n"
       "fe800000000000000000000000000001 02 40 20 80     eth0\n"
       "20010db8000000000000000000000042 02 30 00 00     eth0\n"
       "fec00000000000000000000000000001 02 40 40 00     eth0\n"
       "20010db800000000000000000000000g 02 40 00 00     eth0\n"   /* bad hex */
       "20010db8000000000000000000000001 02 81 00 00     eth0\n"   /* prefix 129 */
       "20010db80000000000000000000001 02 40 00 00     eth0\n"     /* short */
       "20010db8000000000000000000000002 02 40 zz 00     eth0\n");
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1);
    CHECK(N.naddr == 7 && N.addr_bad == 8 && N.ipv4_status == SP_SRC_OK && N.inet6_status == SP_SRC_OK);
    const struct sp_addr *A = N.addrs;
    CHECK(A[0].family == 4 && !strcmp(A[0].text, "192.168.1.20") && A[0].prefix == 24 && A[0].prefix_ok && !strcmp(A[0].ifname, "eth0"));
    CHECK(!strcmp(A[2].text, "0.0.0.0") && A[2].prefix == 0 && A[2].prefix_ok);
    CHECK(A[3].family == 6 && !strcmp(A[3].text, "::1") && A[3].prefix == 128 && !strcmp(A[3].scope, "host"));
    CHECK(!strcmp(A[4].text, "fe80::1") && A[4].prefix == 64 && !strcmp(A[4].scope, "link"));
    CHECK(!strcmp(A[5].text, "2001:db8::42") && A[5].prefix == 48 && !strcmp(A[5].scope, "global"));
    CHECK(!strcmp(A[6].scope, "site"));
    end();

    begin("addresses_ipv4_trailing_garbage");
    net_dev("");
    wf("/ipv4-addrs", "eth0 192.168.1.20 24abc\neth0 10.0.0.1 99999999999999999999\n");
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1);
    CHECK(N.naddr == 0 && N.addr_bad == 2);                  /* D3: "%d" accepts 24abc / UB on huge */
    end();

    begin("addresses_ipv4_oversized_zero_prefix");
    net_dev("");
    wf("/ipv4-addrs", "eth0 192.168.1.20 0000000000000000000024\neth0 10.0.0.1 24 extra\n");
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1);
    CHECK(N.naddr == 0 && N.addr_bad == 2);
    end();

    begin("addresses_cap");
    net_dev("");
    char body[8192]; size_t o = 0;
    for (int i = 0; i < SP_ADDR_MAX + 5; i++) o += (size_t)snprintf(body + o, sizeof body - o, "eth0 10.0.%d.%d 24\n", i / 250, i % 250 + 1);
    wf("/ipv4-addrs", "%s", body);
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1);
    CHECK(N.naddr == SP_ADDR_MAX && N.addr_omit == 5);
    end();
}

static void t_routes(void)
{
    begin("routes");
    net_dev("");
    char longl[1500]; memset(longl, '0', 1400); longl[1400] = 0;
    wf("/proc/net/route",
       "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n"
       "eth0\t00000000\t0101A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n"
       "eth0\t0001A8C0\t00000000\t0001\t0\t0\t100\t00FFFFFF\t0\t0\t0\n"
       "eth0\t0A0001A8\t00000000\t0005\t0\t0\t0\tFFFFFFFF\t0\t0\t0\n"
       "eth0\t000000C0\t00000000\t0001\t0\t0\t0\t00FF00FF\t0\t0\t0\n"   /* non-contiguous */
       "eth0\t0000A8C0\t00000000\t0001\t0\t0\t18446744073709551616\t0000FFFF\t0\t0\t0\n"
       "eth0\t1A8C0\t00000000\t0001\t0\t0\t0\t00FFFFFF\t0\t0\t0\n"      /* short hex */
       "eth0\tZZZZZZZZ\t00000000\t0001\t0\t0\t0\t00FFFFFF\t0\t0\t0\n"
       "eth0\t00000000\t00000000\t10000\t0\t0\t0\t00000000\t0\t0\t0\n"  /* flags > 0xffff */
       "eth0\t00000000\n"
       "eth0\t%s\t00000000\t0001\t0\t0\t0\t00000000\n"
       "0123456789012345678901234567890123\t00000000\t00000000\t0001\t0\t0\t0\t00000000\t0\t0\t0\n",
       longl);
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1);
    CHECK(N.route_status == SP_SRC_OK && N.nroute == 5 && N.route_bad == 6);
    const struct sp_route *R = N.routes;
    CHECK(!strcmp(R[0].dest, "0.0.0.0") && !strcmp(R[0].gw, "192.168.1.1") && R[0].prefix == 0 && R[0].flags == 3 && R[0].metric.v == 100);
    CHECK(!strcmp(R[1].dest, "192.168.1.0") && !strcmp(R[1].mask, "255.255.255.0") && R[1].prefix == 24);
    CHECK(!strcmp(R[2].dest, "168.1.0.10") && R[2].prefix == 32 && (R[2].flags & 4));
    CHECK(R[3].prefix == 255);
    CHECK(!R[4].metric.ok && R[4].prefix == 16);
    CHECK(has_warn(N.warn, N.nwarn, "malformed route"));
    end();

    begin("routes_cap");
    net_dev("");
    char body[16384]; size_t o = 0;
    o += (size_t)snprintf(body, sizeof body, "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\n");
    for (int i = 0; i < SP_ROUTE_MAX + 4; i++)
        o += (size_t)snprintf(body + o, sizeof body - o, "eth0\t%08X\t00000000\t0001\t0\t0\t0\tFFFFFFFF\n", (unsigned)i);
    wf("/proc/net/route", "%s", body);
    sp_sampler_init(&S, root);
    sp_network_collect(&S, &N, 1);
    CHECK(N.nroute == SP_ROUTE_MAX && N.route_omit == 4);
    end();
}

static void t_file_line_cap(void)
{
    begin("file_line_cap");
    base_system();
    /* MemTotal beyond SP_FILE_LINES_MAX lines is never read; reported as missing, not invented */
    FILE *f; char p[700]; snprintf(p, sizeof p, "%s/proc/meminfo", root);
    f = fopen(p, "w");
    for (int i = 0; i < SP_FILE_LINES_MAX; i++) fprintf(f, "Pad%d: 1 kB\n", i);
    fprintf(f, "MemTotal: 1 kB\n");
    fclose(f);
    sp_sampler_init(&S, root);
    sp_system_collect(&S, &Y, 1);
    CHECK(!Y.mem_total.ok && has_warn(Y.warn, Y.nwarn, "MemTotal missing"));
    end();
}

static void t_warn_cap(void)
{
    begin("warning_cap");
    sp_sampler_init(&S, root);           /* empty root: many sources missing */
    struct sp_network n2;
    memset(&n2, 0, sizeof n2);
    for (int i = 0; i < SP_WARN_MAX + 5; i++) NET_WARN(&n2, "w%d %s", i, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
    CHECK(n2.nwarn == SP_WARN_MAX && n2.warn_dropped == 5 && strlen(n2.warn[0]) == SP_WARN_LEN - 1);
    end();
}

static void t_live(void)
{
    cur = "live_smoke";
    int base = count_fds();
    sp_sampler_init(&S, NULL);
    uint64_t t = sp_monotonic_ms();
    sp_system_collect(&S, &Y, t);
    sp_network_collect(&S, &N, t);
    CHECK(Y.uname_ok && Y.mem_total.ok && Y.nproc > 0 && Y.proc_dir_status == SP_SRC_OK);
    CHECK(findp(&Y, getpid()) != NULL);
    CHECK(N.dev_status == SP_SRC_OK && findif(&N, "lo") != NULL);
    int got_lo4 = 0;
    for (uint32_t i = 0; i < N.naddr; i++) if (N.addrs[i].family == 4 && !strcmp(N.addrs[i].text, "127.0.0.1")) got_lo4 = 1;
    CHECK(got_lo4);
    struct timespec ts = {0, 300 * 1000000L}; nanosleep(&ts, NULL);
    int r; while ((r = sp_system_step(&S, &Y, sp_monotonic_ms(), 16, 2000)) == SP_STEP_MORE) { }
    CHECK(Y.seq == 2 && Y.cpu_permille >= 0 && Y.cpu_permille <= 1000);
    sp_sampler_close(&S);
    CHECK(count_fds() == base);
    printf("INFO  live: %u procs, %u ifaces, %u addrs, %u routes, cpu %d permille, warnings %u\n",
           Y.nproc, N.nif, N.naddr, N.nroute, Y.cpu_permille, Y.nwarn);
}

int main(int argc, char **argv)
{
    int live = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--strict")) strict = 1;
        else if (!strcmp(argv[i], "--live")) live = 1;
        else { fprintf(stderr, "usage: %s [--strict] [--live]\n", argv[0]); return 2; }
    }
    t_parse_numbers();
    t_format();
    t_summary_good();
    t_summary_bad();
    t_proc_names();
    t_proc_denied();
    t_budget_and_snapshot();
    t_fd_cleanup();
    t_disappear_midpass();
    t_proc_cap();
    t_cpu_deltas();
    t_abort_cpu_history();
    t_proc_missing_root();
    t_net_basic();
    t_net_rates();
    t_net_cap();
    t_addrs();
    t_routes();
    t_file_line_cap();
    t_warn_cap();
    if (live) t_live();
    printf("RESULT pass=%d fail=%d xfail=%d xpass=%d%s\n", passes, fails, xfails, xpasses, strict ? " (strict)" : "");
    return fails ? 1 : 0;
}
