/*
 * Unit tier, round 2: lifecycle/timing of the integrated focus fixes
 * (0.16): 500 ms TERM->KILL cancellation, 200 ms startup-failure guard,
 * focus changes during cancellation, rapid close/relaunch, lost releases,
 * duplicate input and child-exit races. Real tvui-prototype.c included
 * unchanged; real catalog + pkg_command + gui_start under sandbox.sh.
 *
 * "CASE <id> PASS|FAIL <text>"; [DEFECT-..] cases assert correct behaviour.
 * Exit status = number of failing cases.
 */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>
#include <dirent.h>

#define K_ENTER 28
#define K_UP 103
#define K_BACK 158
#define K_HOME 102

static int failures, cases;
static void report(const char *id, int ok, const char *text)
{
    cases++; if (!ok) failures++;
    printf("CASE %s %s %s\n", id, ok ? "PASS" : "FAIL", text); fflush(stdout);
}
static uint64_t now_ms(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
static void sleep_ms(int ms) { struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L}; nanosleep(&t, NULL); }
static int fd_count(void)
{
    DIR *d = opendir("/proc/self/fd"); int n = 0; struct dirent *e;
    while ((e = readdir(d))) if (e->d_name[0] != '.') n++;
    closedir(d); return n - 1;
}
static void wl_key(uint32_t key, uint32_t state)
{
    struct msg m; id_keyboard = 99;
    m_init(&m, id_keyboard, 3);
    m_word(&m, 1); m_word(&m, 0); m_word(&m, key); m_word(&m, state); m_word(&m, 0);
    handle_event(m.b, 24, id_keyboard, 3);
}
static void wl_focus(int enter)
{
    struct msg m; id_keyboard = 99;
    m_init(&m, id_keyboard, enter ? 1 : 2);
    m_word(&m, 9); m_word(&m, 1234); if (enter) m_word(&m, 0);
    handle_event(m.b, m.o, id_keyboard, enter ? 1 : 2);
}
static int app_index(const char *id)
{
    for (int i = 0; i < APP_COUNT; i++) if (!strcmp(app_catalog[i].id, id)) return i;
    return -1;
}
static void at_app(const char *id) { panel = 4; app_focus = app_index(id); assert(app_focus >= 0); }
/* Run the loop's reaper until the child is gone (or timeout); returns elapsed ms or -1. */
static long tick_until_gone(int timeout_ms)
{
    uint64_t t0 = now_ms();
    while (gui_child && now_ms() - t0 < (uint64_t)timeout_ms) { gui_tick(); sleep_ms(10); }
    gui_tick();
    return gui_child ? -1 : (long)(now_ms() - t0);
}
/* Members of a process group, from /proc (the app's processes). */
static int group_members(pid_t pgid, pid_t *out, int max)
{
    int n = 0; DIR *d = opendir("/proc"); struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        int pid = atoi(e->d_name); if (pid <= 0) continue;
        char path[64], buf[512]; snprintf(path, sizeof path, "/proc/%d/stat", pid);
        FILE *f = fopen(path, "r"); if (!f) continue;
        size_t len = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[len] = 0;
        char *rp = strrchr(buf, ')'); if (!rp) continue;
        char state; int ppid, pgrp;
        if (sscanf(rp + 2, "%c %d %d", &state, &ppid, &pgrp) == 3 && pgrp == pgid && state != 'Z') out[n++] = pid;
    }
    closedir(d); return n;
}
static void reset_ui(void)
{
    gui_cleanup();
    gui_trigger_key = 0; gui_trigger_until = 0; key_dispatch_code = 0;
    running = 1; panel = 4; app_notice[0] = 0; kbd_focus = 1;
}
static void launch(const char *id)    /* real Enter on the Apps entry (Wayland-only session) */
{
    at_app(id); wl_key(K_ENTER, 1);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    running = 1;
    apps_load_packages(getenv("AU8000_APP_CATALOG"));
    report("L0", app_index("gf-ignoreterm") >= 0 && app_index("gf-short") >= 0 && app_index("gf-fail") >= 0,
           "fixture catalog loaded");
    int base_fds = fd_count();

    /* L1: Back cancels an ordinary app: SIGTERM ends it well before the KILL deadline. */
    reset_ui(); launch("gf-gui"); wl_key(K_ENTER, 0);
    wl_key(K_BACK, 1); wl_key(K_BACK, 0);
    long t1 = tick_until_gone(2000);
    report("L1", t1 >= 0 && t1 < 400 && gui_last_status == 143 && strstr(app_notice, "before it took input"),
           "Back cancels a starting app with SIGTERM (status 143, cancel notice)");
    printf("NOTE L1 reaped_after_ms=%ld\n", t1);

    /* L2: 500 ms TERM->KILL when the group leader itself ignores TERM (real gui_start, direct command). */
    reset_ui();
    assert(gui_start("trap '' TERM; sleep 30", "gf-direct", "Direct"));
    sleep_ms(100);                       /* let sh install the trap */
    wl_key(K_BACK, 1); wl_key(K_BACK, 0);
    long t2 = tick_until_gone(3000);
    report("L2", t2 >= 450 && t2 <= 1000 && gui_last_status == 137,
           "leader ignoring SIGTERM is killed by SIGKILL after the 500 ms deadline");
    printf("NOTE L2 reaped_after_ms=%ld status=%d\n", t2, gui_last_status);

    /* L3 [DEFECT-G1]: the real package command runs the app as a child of `sh -c`.
     * SIGTERM kills sh at once; the app (ignoring TERM) must still be gone after the deadline. */
    reset_ui(); launch("gf-ignoreterm"); wl_key(K_ENTER, 0);
    sleep_ms(300);                       /* sha checks done, shim exec'd, app running */
    pid_t pg = gui_child, members[16];
    int before = group_members(pg, members, 16);
    wl_key(K_BACK, 1); wl_key(K_BACK, 0);
    long t3 = tick_until_gone(3000);
    sleep_ms(700);                       /* past the 500 ms deadline */
    for (int i = 0; i < 5; i++) { gui_tick(); sleep_ms(20); }
    pid_t left[16]; int after = group_members(pg, left, 16);
    report("L3", before >= 1 && after == 0,
           "cancelling a packaged TERM-ignoring app leaves no surviving process from its group");
    printf("NOTE L3 group_before=%d reaped_after_ms=%ld survivors=%d (1 = sh exec'd the final command)\n",
           before, t3, after);
    for (int i = 0; i < after; i++) kill(left[i], SIGKILL);

    /* L3b [DEFECT-G1]: an app that keeps a child process (helper, or a shell that does
     * not exec its last command). SIGTERM ends the leader at once; the child ignores it.
     * The cancellation must still leave no survivor. */
    reset_ui();
    assert(gui_start("sh -c \"trap '' TERM; exec sleep 30\"; :", "gf-direct", "Direct"));
    sleep_ms(200);
    pid_t pgb = gui_child, mb[16];
    int beforeb = group_members(pgb, mb, 16);
    wl_key(K_BACK, 1); wl_key(K_BACK, 0);
    long t3b = tick_until_gone(3000);
    sleep_ms(700);
    for (int i = 0; i < 5; i++) { gui_tick(); sleep_ms(20); }
    pid_t leftb[16]; int afterb = group_members(pgb, leftb, 16);
    report("L3b", beforeb >= 2 && afterb == 0,
           "[DEFECT-G1] cancelling an app whose child ignores SIGTERM leaves no survivor after the deadline");
    printf("NOTE L3b group_before=%d leader_reaped_after_ms=%ld survivors=%d\n", beforeb, t3b, afterb);
    for (int i = 0; i < afterb; i++) kill(leftb[i], SIGKILL);

    /* L3c [DEFECT-G1]: same app, launcher exit cleanup. */
    reset_ui();
    assert(gui_start("sh -c \"trap '' TERM; exec sleep 30\"; :", "gf-direct", "Direct"));
    sleep_ms(200);
    pid_t pgc = gui_child, mc[16];
    gui_cleanup();
    sleep_ms(100);
    int afterc = group_members(pgc, mc, 16);
    report("L3c", afterc == 0, "[DEFECT-G1] launcher exit cleanup leaves no survivor when a child ignores SIGTERM");
    for (int i = 0; i < afterc; i++) kill(mc[i], SIGKILL);

    /* L4 [DEFECT-G2]: the app exits by itself; a key arriving before the next gui_tick must act. */
    reset_ui(); launch("gf-short"); wl_key(K_ENTER, 0);
    sleep_ms(700);                       /* app (sleep 0.3) has exited; loop has not reaped yet */
    at_app("system");
    wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);
    report("L4", panel == 3, "[DEFECT-G2] key after the app exited but before reaping is not dropped");
    gui_tick(); reset_ui();

    /* L5 [DEFECT-G2]: a second Back after the app closed itself must not relabel it as cancelled. */
    reset_ui(); launch("gf-short"); wl_key(K_ENTER, 0);
    sleep_ms(700);
    wl_key(K_BACK, 1); wl_key(K_BACK, 0);
    tick_until_gone(1000);
    report("L5", gui_last_status == 0 && strstr(app_notice, "App closed. Choose"),
           "[DEFECT-G2] app that exited 0 by itself is reported as closed, not cancelled");
    printf("NOTE L5 status=%d notice=%s\n", gui_last_status, app_notice);

    /* L6: focus changes during cancellation. */
    reset_ui(); launch("gf-gui"); wl_key(K_ENTER, 0);
    wl_key(K_BACK, 1);                   /* cancel issued while launcher focused */
    wl_focus(0);                         /* app maps and takes focus mid-cancel */
    wl_key(K_BACK, 1);                   /* duplicate Back (would only reach launcher on a buggy compositor) */
    int single = gui_cancelled;
    tick_until_gone(2000);
    wl_focus(1);                         /* focus returns after the app is gone */
    int f0 = app_focus; wl_key(K_UP, 1); wl_key(K_UP, 0);
    report("L6", single && !gui_child && kbd_focus && app_focus == f0 - 1 && running,
           "focus leave/enter during cancellation: one cancel, focus back, next key acts once");

    /* L7: startup-failure guard (200 ms). */
    reset_ui(); launch("gf-fail");       /* trigger = Enter; app exits 3 at once */
    tick_until_gone(2000);
    int armed = gui_trigger_key == K_ENTER && gui_trigger_until != 0;
    wl_key(K_ENTER, 1);                  /* mirrored launch press within 200 ms: swallowed */
    int relaunched = gui_child != 0;
    wl_key(K_ENTER, 0);                  /* its release clears the guard */
    report("L7a", armed && !relaunched && !gui_trigger_key, "failed start: mirror press inside 200 ms is swallowed, release clears");
    gui_cleanup();

    reset_ui(); launch("gf-fail");
    tick_until_gone(2000);
    sleep_ms(260);                       /* guard expired; release was lost */
    at_app("system");
    wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);
    report("L7b", panel == 3, "failed start, lost release: after 200 ms a new Enter acts");

    reset_ui(); launch("gf-fail");
    tick_until_gone(2000);
    wl_focus(1);                         /* compositor focus enter clears the guard at once */
    at_app("system");
    wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);
    report("L7c", panel == 3, "failed start then focus enter: guard cleared immediately");

    /* L7d: a cancelled start does not arm the guard. */
    reset_ui(); launch("gf-gui");
    wl_key(K_BACK, 1); tick_until_gone(2000);
    at_app("system"); wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);
    report("L7d", panel == 3, "cancelled start: next Enter acts (launch press release was never seen)");

    /* L8: rapid close/relaunch, five cycles, reaping as the loop would. */
    reset_ui();
    {
        int ok = 1, fds0 = fd_count();
        for (int i = 0; i < 5; i++) {
            launch("gf-short"); wl_key(K_ENTER, 0);
            ok &= gui_child > 0;
            ok &= tick_until_gone(3000) >= 0 && gui_last_status == 0;
        }
        report("L8", ok && fd_count() == fds0 && waitpid(-1, NULL, WNOHANG) <= 0,
               "five immediate close/relaunch cycles: each starts and exits 0, no fd/zombie growth");
    }

    /* L9: duplicate input during launch: press, press, release. */
    reset_ui(); launch("gf-gui");
    pid_t first = gui_child;
    wl_key(K_ENTER, 1);                  /* duplicate press (lost release) */
    int dup_ok = gui_child == first && !strstr(app_notice, "already running");
    wl_key(K_ENTER, 0);
    report("L9", first > 0 && dup_ok && !gui_trigger_key, "duplicate launch press is swallowed; one app");
    reset_ui();

    /* L10: Home during cancellation ends the launcher; cleanup leaves no process. */
    reset_ui();
    assert(gui_start("trap '' TERM; sleep 30", "gf-direct", "Direct"));
    sleep_ms(100);
    pid_t pg10 = gui_child;
    wl_key(K_BACK, 1); wl_key(K_HOME, 1);
    int stopped = !running;
    gui_cleanup();
    pid_t left10[16];
    report("L10", stopped && group_members(pg10, left10, 16) == 0, "Home during cancellation: cleanup leaves no process");

    /* L11 [DEFECT-G1]: launcher exit cleanup (gui_cleanup) with a packaged TERM-ignoring app. */
    reset_ui(); launch("gf-ignoreterm"); wl_key(K_ENTER, 0);
    sleep_ms(300);
    pid_t pg11 = gui_child, m11[16];
    gui_cleanup();
    sleep_ms(100);
    int left11 = group_members(pg11, m11, 16);
    report("L11", left11 == 0, "[DEFECT-G1] launcher exit cleanup leaves no surviving app process");
    for (int i = 0; i < left11; i++) kill(m11[i], SIGKILL);

    reset_ui();
    report("L12", fd_count() == base_fds, "no descriptor growth across lifecycle cases");
    printf("UNIT_RESULT cases=%d failures=%d\n", cases, failures);
    return failures;
}
