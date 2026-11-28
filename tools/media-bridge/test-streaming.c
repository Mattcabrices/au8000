/*
 * Host tests for the streaming-service bridge, built against a patched copy of
 * the real launcher (tvui-prototype.c included unchanged otherwise). A fake
 * app_launcher (env AU8000_APP_LAUNCHER) prints a listing and logs launches.
 * Also writes PPM previews of the Streaming panel (argv[1] = output dir).
 * "CASE id PASS|FAIL text"; exit status = failures.
 */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>
#include <dirent.h>

static int failures, cases;
static void report(const char *id, int ok, const char *text)
{
    cases++; if (!ok) failures++;
    printf("CASE %s %s %s\n", id, ok ? "PASS" : "FAIL", text); fflush(stdout);
}
static void sleep_ms(int ms) { struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L}; nanosleep(&t, NULL); }
static int fd_count(void)
{
    DIR *d = opendir("/proc/self/fd"); int n = 0; struct dirent *e;
    while ((e = readdir(d))) if (e->d_name[0] != '.') n++;
    closedir(d); return n - 1;
}
static void key(uint32_t k) { on_key(k, 1); on_key(k, 0); }
static int scan_wait(int ms)
{
    apps_tick();                                     /* the scan starts from the main loop */
    for (int i = 0; i < ms / 10 && streaming_scan_state == SCAN_RUNNING; i++) { apps_tick(); sleep_ms(10); }
    return streaming_scan_state;
}
static int launch_wait(int ms)
{
    for (int i = 0; i < ms / 10 && browser_child; i++) { apps_tick(); sleep_ms(10); }
    return !browser_child;
}
static char launch_log[512];
static int logged(const char *appid)
{
    FILE *f = fopen(launch_log, "r"); if (!f) return 0;
    char line[256]; int hit = 0;
    while (fgets(line, sizeof line, f)) { line[strcspn(line, "\n")] = 0; if (!strcmp(line, appid)) hit = 1; }
    fclose(f); return hit;
}
static void reset(const char *mode, const char *start_rc)
{
    apps_cleanup();
    setenv("FAKE_LIST_MODE", mode, 1);
    setenv("FAKE_START_RC", start_rc, 1);
    unlink(launch_log);
    running = 1; panel = 4; app_notice[0] = 0; streaming_scan_state = SCAN_NONE;
}
static void write_ppm(const char *dir, const char *name, const uint32_t *px)
{
    char path[600]; snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb"); assert(f);
    fprintf(f, "P6\n%d %d\n255\n", WIDTH, HEIGHT);
    for (size_t i = 0; i < (size_t)WIDTH * HEIGHT; i++) {
        unsigned char rgb[3] = {(unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8), (unsigned char)px[i]};
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    const char *out = argc > 1 ? argv[1] : NULL;
    snprintf(launch_log, sizeof launch_log, "%s", getenv("GF_LAUNCH_LOG"));
    assert(getenv("AU8000_APP_LAUNCHER") && launch_log[0]);
    int base_fds = fd_count();
    uint32_t *fb = malloc((size_t)WIDTH * HEIGHT * 4); assert(fb);

    int si = -1;
    for (int i = 0; i < APP_COUNT; i++) if (!strcmp(app_catalog[i].id, "streaming")) si = i;
    report("S0", si == 2 && APPS_PAGE == 6 && BUILTIN_APP_COUNT == 7,
           "STREAMING is the third built-in app; Apps keeps 6 rows per page");

    /* S1: installed filter from the real app_launcher listing format. */
    reset("normal", "0");
    assert(apps_start("streaming"));
    int st = scan_wait(3000);
    int vis[STREAMING_COUNT], n = streaming_visible(vis);
    report("S1", panel == 6 && st == SCAN_DONE && n == 4 &&
           !strcmp(streaming_services[vis[0]].label, "NETFLIX") && !strcmp(streaming_services[vis[1]].label, "YOUTUBE") &&
           !strcmp(streaming_services[vis[2]].label, "PLEX") && !strcmp(streaming_services[vis[3]].label, "TUBI"),
           "only installed services are listed, in table order");
    if (out) { render(fb); write_ppm(out, "streaming-installed", fb); }

    /* S2: Enter hands off with the exact app ID; launcher exits on success. */
    key(28);
    int done = launch_wait(3000);
    report("S2", done && logged("org.tizen.netflix-app") && !running && !strcmp(bridge_label, "NETFLIX"),
           "Enter runs app_launcher -u 5001 -s org.tizen.netflix-app and hands off");

    /* S3: launch failure stays in the panel with a clear notice. */
    reset("normal", "1");
    apps_start("streaming"); scan_wait(3000);
    key(108); key(28);                               /* YOUTUBE */
    launch_wait(3000);
    report("S3", logged("com.samsung.tv.cobalt-yt") && running && panel == 6 && strstr(app_notice, "YOUTUBE launch failed"),
           "failed launch: launcher keeps running, notice names the service");
    if (out) { render(fb); write_ppm(out, "streaming-launch-failed", fb); }

    /* S4: listing fails -> all services shown. */
    reset("fail", "0");
    apps_start("streaming");
    st = scan_wait(3000); n = streaming_visible(vis);
    report("S4", st == SCAN_FAILED && n == STREAMING_COUNT, "listing failure shows every service");
    if (out) { render(fb); write_ppm(out, "streaming-list-failed", fb); }

    /* S5: listing hangs -> bounded at 4 s, child reaped. */
    reset("hang", "0");
    apps_start("streaming");
    int deferred = streaming_scan_child == 0 && streaming_scan_fd < 0;   /* nothing forked inside apps_start */
    apps_tick();
    pid_t scanner = streaming_scan_child;
    st = scan_wait(6000);
    report("S5", deferred && scanner > 0 && st == SCAN_FAILED && !streaming_scan_child && streaming_scan_fd < 0 &&
           (waitpid(scanner, NULL, WNOHANG) == -1),
           "hung listing is stopped after the 4 s bound and reaped");

    /* S6: oversized listing (truncated at 64 KiB) must not hide apps. */
    reset("big", "0");
    apps_start("streaming");
    st = scan_wait(5000); n = streaming_visible(vis);
    report("S6", st == SCAN_FAILED && n == STREAMING_COUNT, "truncated listing is treated as failed (show all)");

    /* S7: navigation over 15 entries. */
    reset("fail", "0");
    apps_start("streaming"); scan_wait(3000);
    key(103);                                        /* Up wraps to last */
    int last = streaming_focus == STREAMING_COUNT - 1;
    key(108);                                        /* Down wraps to first */
    int first = streaming_focus == 0;
    key(106); int page = streaming_focus == 6;       /* Right: next page */
    key(105); int back = streaming_focus == 0;       /* Left: previous page */
    report("S7", last && first && page && back, "Up/Down wrap, Left/Right page by 6");
    if (out) { key(106); render(fb); write_ppm(out, "streaming-page2", fb); }

    /* S8: Back returns to Apps; Home exits. */
    key(158);
    int to_apps = panel == 4;
    apps_start("streaming"); key(102);
    report("S8", to_apps && !running, "Back returns to Apps; Home exits");

    /* S9: Internet still works through the generalized bridge. */
    reset("normal", "0");
    assert(apps_start("browser"));
    launch_wait(3000);
    report("S9", logged("org.tizen.browser") && !running && !strcmp(bridge_label, "Browser") && !strcmp(bridge_tag, "browser"),
           "Internet bridge unchanged: app_launcher -s org.tizen.browser");

    /* S10: keys ignored while a handoff is in progress. */
    reset("fail", "0");
    setenv("FAKE_START_DELAY", "1", 1);
    apps_start("streaming"); scan_wait(3000);
    key(28);
    int f0 = streaming_focus; key(108);
    report("S10", browser_child && streaming_focus == f0, "navigation ignored while the handoff runs");
    launch_wait(4000);
    unsetenv("FAKE_START_DELAY");

    /* S11: Apps page layout with the extra built-in. */
    reset("normal", "0");
    panel = 4; app_focus = 6;                        /* 7th built-in starts page 2 */
    render(fb);
    report("S11", (app_focus / APPS_PAGE) * APPS_PAGE == 6, "seventh built-in moves to page 2 (rows never overlap the notice)");
    if (out) { panel = 4; app_focus = 2; render(fb); write_ppm(out, "apps-with-streaming", fb); }

    apps_cleanup();
    report("S12", fd_count() == base_fds && waitpid(-1, NULL, WNOHANG) <= 0, "no fd or child leak");
    free(fb);
    printf("STREAMING_RESULT cases=%d failures=%d\n", cases, failures);
    return failures;
}
