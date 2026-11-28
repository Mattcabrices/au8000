/*
 * Additional component coverage for cases the existing tests do not reach.
 * Built against the real prototype (tvui-prototype.c with tvui-overview.h,
 * tvui-apps.h and tvui-terminal.h), like tools/test-tvui-apps.c.
 *
 *   1. Escape sequences split by real PTY read boundaries (not only by
 *      feeding chunks by hand), with proof a read ended mid-sequence.
 *   2. Chunking invariance: random streams from fixed seeds, fed whole vs. in
 *      random chunks, must leave byte-identical terminal state.
 *   3. Bounded scrollback under continuous random-length output, compared
 *      against an independent model of wrapping and the 400-line ring.
 *   4. App selection and cleanup: catalog navigation, every native app start,
 *      repeated terminal enter/leave (fd and child-process accounting), jobs
 *      left running in the shell, and the browser-launch failure path.
 *
 * Usage: component-extra [--seed N]...   (default seeds 1 2 12648430)
 * check() failures always fail; known() marks a reported open defect and
 * fails only with -DSTRICT (see userspace/component-runner-report.md).
 */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>
#include <dirent.h>

static int failures, known_open, known_fixed;

static void check(int cond, const char *what)
{
    if (!cond) { printf("FAIL: %s\n", what); failures++; }
    else printf("ok: %s\n", what);
}

static void known(const char *id, int fixed, const char *what)
{
    if (fixed) { printf("FIXED %s: %s\n", id, what); known_fixed++; return; }
    known_open++;
#ifdef STRICT
    printf("FAIL %s (strict): %s\n", id, what);
    failures++;
#else
    printf("KNOWN %s: %s\n", id, what);
#endif
}

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static int line_exact(const char *want)
{
    for (int i = 0; i <= term.count; i++) {
        const char *l = term_line_at(&term, i);
        if (l && !strcmp(l, want)) return 1;
    }
    return 0;
}

static int line_has(const char *needle)
{
    for (int i = 0; i <= term.count; i++) {
        const char *l = term_line_at(&term, i);
        if (l && strstr(l, needle)) return 1;
    }
    return 0;
}

static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) if (e->d_name[0] != '.') n++;
    closedir(d);
    return n - 1; /* the DIR's own fd */
}

static int alive(pid_t pid)
{
    if (pid <= 0) return 0;
    if (kill(pid, 0) != 0) return 0;
    /* A zombie still answers kill(0); treat it as gone. */
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    FILE *f = (fopen)(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    char *rp = strrchr(buf, ')');
    return rp && rp[1] == ' ' && rp[2] != 'Z';
}

/* ------------------------------------------------ 1. real read boundaries */

static void test_pty_split_reads(void)
{
    term_buffer_init(&term);
    term_master = -1; term_child = -1;
    if (term_pty_start("/bin/sh") != 0) { check(0, "pty starts for split-read test"); return; }
    const char cmd[] =
        "printf '\\033[3'; sleep 0.4; printf '1mSPLIT_%s\\033[0m\\n' A; "
        "printf '\\033]0;ti'; sleep 0.4; printf 'tle\\007SPLIT_%s\\n' B; "
        "printf 'SPLIT_\\033'; sleep 0.4; printf '[KC\\n'\n";
    check(term_pty_write(cmd, sizeof cmd - 1) == 0, "split-read command written");
    int mid_csi = 0, mid_osc = 0, mid_esc = 0;
    for (int i = 0; i < 800 && !(line_exact("SPLIT_A") && line_exact("SPLIT_B") && line_exact("SPLIT_C")); i++) {
        term_pty_read();
        if (term.esc == 2) mid_csi = 1;
        if (term.esc == 3) mid_osc = 1;
        if (term.esc == 1) mid_esc = 1;
        sleep_ms(5);
    }
    printf("  observed parser state between reads: csi=%d osc=%d esc=%d\n", mid_csi, mid_osc, mid_esc);
    check(mid_csi && mid_osc && mid_esc, "reads really ended inside CSI, OSC and after a bare ESC");
    check(line_exact("SPLIT_A"), "CSI split across reads: SGR stripped, text intact");
    check(line_exact("SPLIT_B"), "OSC split across reads: title consumed, text intact");
    check(line_exact("SPLIT_C"), "ESC/[ split across reads: CSI K consumed");
    /* The echoed command contains "1mSPLIT_%s"; leaked output would read "1mSPLIT_A". */
    check(!line_has("1mSPLIT_A") && !line_has("tleSPLIT_B"), "no sequence fragments leaked as text");
    term_pty_stop();
}

/* ------------------------------------------------ 2. chunking invariance */

static unsigned long long rng_state;
static unsigned rnd(void)
{
    rng_state = rng_state * 6364136223846793005ull + 1442695040888963407ull;
    return (unsigned)(rng_state >> 33);
}

static int same_state(const term_buffer *a, const term_buffer *b)
{
    if (a->count != b->count || a->head != b->head || a->active_len != b->active_len ||
        a->cursor_col != b->cursor_col || a->esc != b->esc || a->csi_len != b->csi_len ||
        a->offset != b->offset)
        return 0;
    if (memcmp(a->active, b->active, (size_t)a->active_len + 1)) return 0;
    if (memcmp(a->csi, b->csi, (size_t)a->csi_len)) return 0;
    for (int i = 0; i < a->count; i++)
        if (strcmp(term_line_at((term_buffer *)a, i), term_line_at((term_buffer *)b, i))) return 0;
    return 1;
}

static term_buffer whole_buf, chunk_buf;

static void test_chunking(unsigned long long seed)
{
    static const char alphabet[] = "\x1b\x1b\x1b[[[]]P^_X()# ?;;0123456789ABCDGHJKPX@fmhl\t\r\n\b\x07\x18\x1a\\az";
    static char stream[200000];
    rng_state = seed;
    for (size_t i = 0; i < sizeof stream; i++) {
        unsigned r = rnd();
        stream[i] = (r & 3) ? alphabet[r % (sizeof alphabet - 1)] : (char)(32 + r % 95);
    }
    term_buffer_init(&whole_buf);
    term_feed(&whole_buf, stream, sizeof stream);
    term_buffer_init(&chunk_buf);
    size_t at = 0;
    int chunks = 0;
    while (at < sizeof stream) {
        size_t n = 1 + rnd() % 4096;
        if ((rnd() & 7) == 0) n = 1 + rnd() % 3;     /* many tiny reads */
        if (n > sizeof stream - at) n = sizeof stream - at;
        term_feed(&chunk_buf, stream + at, n);
        at += n; chunks++;
    }
    char what[128];
    snprintf(what, sizeof what, "seed %llu: %d random chunks give identical state to one feed", seed, chunks);
    check(same_state(&whole_buf, &chunk_buf), what);
}

/* --------------------------------------- 3. bounded scrollback vs. model */

#define MODEL_MAX 20000
static char model[MODEL_MAX][TERM_COLS + 1];

static void test_scrollback_model(unsigned long long seed)
{
    rng_state = seed ^ 0x5eedull;
    term_buffer_init(&term);
    int rows = 0;
    char line[300];
    for (int i = 0; i < 6000 && rows < MODEL_MAX - 4; i++) {
        int len = (int)(rnd() % 251);
        for (int k = 0; k < len; k++) line[k] = (char)('!' + (rnd() + (unsigned)k) % 90);
        line[len] = '\n';
        term_feed(&term, line, (size_t)len + 1);
        /* Model: a line of L printable chars occupies max(1, ceil(L/100)) rows. */
        int at = 0;
        do {
            int take = len - at > TERM_COLS ? TERM_COLS : len - at;
            memcpy(model[rows], line + at, (size_t)take);
            model[rows][take] = 0;
            rows++; at += take;
        } while (at < len);
    }
    int ok = term.count == TERM_LINES;
    for (int i = 0; ok && i < TERM_LINES; i++)
        ok = !strcmp(term_line_at(&term, i), model[rows - TERM_LINES + i]);
    char what[128];
    snprintf(what, sizeof what, "seed %llu: %d produced rows, ring holds exactly the newest 400", seed, rows);
    check(ok, what);
    term_scroll_back(&term, 1 << 20);
    int first = term_total_lines(&term) - TERM_ROWS - term.offset;
    check(first == 0, "maximum scrollback shows the oldest stored row at the top");
    term_scroll_forward(&term, 1);
    first = term_total_lines(&term) - TERM_ROWS - term.offset;
    check(first == 1, "one step forward from the top moves the view by one row");
}

/* ------------------------------------------- 4. app selection & cleanup */

static void test_catalog_navigation(void)
{
    panel = 4; app_focus = 0;
    for (int i = 0; i < APP_COUNT; i++) apps_key(108, 1);
    check(app_focus == 0, "DOWN x APP_COUNT returns to the first app");
    apps_key(103, 1);
    check(app_focus == APP_COUNT - 1, "UP from the first app wraps to the last");
    apps_key(106, 1);
    check(app_focus == 0, "RIGHT wraps forward like DOWN");
    apps_key(158, 1);
    check(panel == 0, "BACK from Apps returns to the overview");
}

static void test_start_each_app(void)
{
    for (int i = 0; i < APP_COUNT; i++) {
        if (!app_catalog[i].panel_id) continue;  /* browser: tested separately */
        panel = 0;
        int fds = count_fds();
        int ok = apps_start(app_catalog[i].id) && panel == app_catalog[i].panel_id && app_focus == i;
        if (!strcmp(app_catalog[i].id, "terminal")) ok = ok && term_is_active() && term_master >= 0;
        if (!strcmp(app_catalog[i].id, "files")) ok = ok && !strcmp(file_path, "/") && file_count > 0;
        char what[96];
        snprintf(what, sizeof what, "apps_start(\"%s\") opens panel %d", app_catalog[i].id, app_catalog[i].panel_id);
        check(ok, what);
        if (term_is_active()) terminal_leave();
        snprintf(what, sizeof what, "no fd leaked after starting and leaving \"%s\"", app_catalog[i].id);
        check(count_fds() == fds, what);
    }
    panel = 0;
}

static void test_terminal_cycles(void)
{
    int fds = count_fds(), all_reaped = 1, all_closed = 1;
    for (int cycle = 0; cycle < 15; cycle++) {
        panel = 1;
        terminal_enter();
        pid_t shell = term_child;
        if (!term_is_active() || shell <= 0) { all_closed = 0; break; }
        if (cycle % 3 == 1) { term_pty_write("echo cycle\n", 11); sleep_ms(20); term_pty_read(); }
        terminal_leave();
        if (term_master != -1 || term_child != -1) all_closed = 0;
        int status;
        if (waitpid(shell, &status, WNOHANG) != -1 || errno != ECHILD) all_reaped = 0;
    }
    check(all_closed, "15 enter/leave cycles reset master and child");
    check(all_reaped, "every shell is reaped by terminal_leave (no zombies)");
    check(count_fds() == fds, "fd count unchanged after 15 cycles");
}

static pid_t read_pid_marker(const char *tag)
{
    for (int i = 0; i <= term.count; i++) {
        const char *l = term_line_at(&term, i);
        const char *p = l ? strstr(l, tag) : NULL;
        if (p && p[strlen(tag)] >= '0' && p[strlen(tag)] <= '9') return (pid_t)atoi(p + strlen(tag));
    }
    return -1;
}

static void test_jobs_after_leave(void)
{
    panel = 1;
    terminal_enter();
    if (term_child <= 0) { check(0, "terminal starts for job test"); return; }
    const char bg[] = "sleep 300 & echo BG_PID=$!\n";
    term_pty_write(bg, sizeof bg - 1);
    pid_t bg_pid = -1;
    for (int i = 0; i < 400 && bg_pid < 0; i++) { term_pty_read(); bg_pid = read_pid_marker("BG_PID="); sleep_ms(5); }
    const char fg[] = "sh -c 'echo FG_PID=$$; exec sleep 300'\n";
    term_pty_write(fg, sizeof fg - 1);
    pid_t fg_pid = -1;
    for (int i = 0; i < 400 && fg_pid < 0; i++) { term_pty_read(); fg_pid = read_pid_marker("FG_PID="); sleep_ms(5); }
    check(bg_pid > 0 && fg_pid > 0 && alive(bg_pid) && alive(fg_pid), "background and foreground jobs running");
    terminal_leave();
    int bg_alive = 0, fg_alive = 0;
    for (int i = 0; i < 100; i++) {          /* allow up to 1 s for SIGHUP delivery */
        bg_alive = alive(bg_pid); fg_alive = alive(fg_pid);
        if (!bg_alive && !fg_alive) break;
        sleep_ms(10);
    }
    printf("  after leave: foreground job %s, background job %s\n",
           fg_alive ? "ALIVE" : "gone", bg_alive ? "ALIVE" : "gone");
    known("X1a", !fg_alive, "foreground job of the shell should end when the terminal is left");
    known("X1b", !bg_alive, "background job (`cmd &`) should end when the terminal is left");
    if (bg_pid > 0 && alive(bg_pid)) kill(bg_pid, SIGKILL);
    if (fg_pid > 0 && alive(fg_pid)) kill(fg_pid, SIGKILL);
}

static void test_browser_failure_path(void)
{
    if (!access("/usr/bin/app_launcher", F_OK)) {
        printf("SKIP browser failure path: /usr/bin/app_launcher exists on this host\n");
        return;
    }
    panel = 4; app_notice[0] = 0;
    check(apps_start("browser") && browser_child > 0, "browser start forks a launcher child");
    pid_t child = browser_child;
    for (int i = 0; i < 400 && browser_child; i++) { apps_tick(); sleep_ms(5); }
    check(!browser_child && strstr(app_notice, "failed") && running, "missing launcher reported, UI keeps running");
    check(waitpid(child, NULL, WNOHANG) == -1 && errno == ECHILD, "failed launcher child reaped");
    apps_cleanup();
    check(!browser_child, "apps_cleanup with no child is a no-op");
    panel = 0;
}

int main(int argc, char **argv)
{
    unsigned long long seeds[16];
    int nseeds = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--seed") && i + 1 < argc && nseeds < 16) seeds[nseeds++] = strtoull(argv[++i], NULL, 0);
        else { fprintf(stderr, "usage: %s [--seed N]...\n", argv[0]); return 2; }
    }
    if (!nseeds) { seeds[0] = 1; seeds[1] = 2; seeds[2] = 0xC0FFEE; nseeds = 3; }
    printf("seeds:");
    for (int i = 0; i < nseeds; i++) printf(" %llu", seeds[i]);
    printf("\n");

    test_pty_split_reads();
    for (int i = 0; i < nseeds; i++) { test_chunking(seeds[i]); test_scrollback_model(seeds[i]); }
    test_catalog_navigation();
    test_start_each_app();
    test_terminal_cycles();
    test_jobs_after_leave();
    test_browser_failure_path();

    printf("%s: %d failure(s), %d known defect(s) open, %d fixed\n",
           failures ? "FAIL" : "PASS", failures, known_open, known_fixed);
    return failures ? 1 : 0;
}
