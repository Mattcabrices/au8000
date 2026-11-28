/*
 * Unit tier: the real AU8000 launcher routing (tvui-prototype.c included
 * unchanged, as tools/tests/input-fallback.c does) driven with raw evdev
 * records through a pipe and Wayland keyboard events through handle_event().
 * Packages come from a real catalog under the private /opt that
 * sandbox.sh mounts; launches run the real pkg_command()/gui_start() path,
 * with a private dotnet shim that executes the fixture entry script.
 *
 * This tier proves routing/state decisions deterministically. It does NOT
 * prove compositor focus behaviour; see real_tier.py for that.
 *
 * Output: one "CASE <id> PASS|FAIL <text>" line per case; cases that check a
 * suspected defect are tagged [DEFECT-<id>] and assert the CORRECT behaviour,
 * so a reproduced defect is a FAIL. Exit status = number of failing cases.
 */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>
#include <dirent.h>

#define K_ENTER 28
#define K_RIGHT 106
#define K_UP 103
#define K_DOWN 108
#define K_BACK 158
#define K_HOME 102
#define K_SHIFT 42

static int failures, cases;
static int raw_w = -1;

static void report(const char *id, int ok, const char *text)
{
    cases++;
    if (!ok) failures++;
    printf("CASE %s %s %s\n", id, ok ? "PASS" : "FAIL", text);
    fflush(stdout);
}

static int fd_count(void)
{
    DIR *d = opendir("/proc/self/fd");
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) if (e->d_name[0] != '.') n++;
    closedir(d);
    return n - 1;
}

static void wire(uint16_t type, uint16_t code, int32_t value, unsigned char *out, size_t *len)
{
    struct tvui_evdev_wire_event ev = {0, 0, type, code, value};
    memcpy(out + *len, &ev, sizeof ev);
    *len += sizeof ev;
}

/* Fresh direct-input session reading from a pipe. */
static void direct_begin(void)
{
    int p[2];
    assert(!pipe(p));
    tvui_evdev_set_init(&input_set);
    assert(!tvui_evdev_add_fd(&input_set, p[0], "gf-pipe"));
    raw_w = p[1];
    direct_input = direct_active = 1;
    direct_gui_handoff = 0;
}

static void direct_end(void)
{
    if (raw_w >= 0) close(raw_w);
    raw_w = -1;
    tvui_evdev_close(&input_set);
    direct_active = 0;
}

static void raw_key(uint16_t code, int32_t value)
{
    unsigned char buf[64]; size_t n = 0;
    wire(TVUI_EV_KEY, code, value, buf, &n);
    wire(TVUI_EV_SYN, 0, 0, buf, &n);
    if (raw_w >= 0) assert(write(raw_w, buf, n) == (ssize_t)n);
    direct_input_tick();
}

static void wl_key(uint32_t key, uint32_t state)
{
    struct msg m;
    id_keyboard = 99;
    m_init(&m, id_keyboard, 3);
    m_word(&m, 1); m_word(&m, 0); m_word(&m, key); m_word(&m, state);
    m_word(&m, 0); /* pad to the 24-byte minimum used by NEED(24) */
    handle_event(m.b, 24, id_keyboard, 3);
}

static void wl_leave(void)
{
    struct msg m;
    id_keyboard = 99;
    m_init(&m, id_keyboard, 2);
    m_word(&m, 7); m_word(&m, 1234);
    handle_event(m.b, m.o, id_keyboard, 2);
}

/* wl_keyboard.enter with an empty keys array (ignored by builds without focus tracking). */
static void wl_enter(void)
{
    struct msg m;
    id_keyboard = 99;
    m_init(&m, id_keyboard, 1);
    m_word(&m, 8); m_word(&m, 1234); m_word(&m, 0);
    handle_event(m.b, m.o, id_keyboard, 1);
}

static int app_index(const char *id)
{
    for (int i = 0; i < APP_COUNT; i++) if (!strcmp(app_catalog[i].id, id)) return i;
    return -1;
}

static void at_app(const char *id)
{
    panel = 4; app_focus = app_index(id); assert(app_focus >= 0);
}

static int wait_gui_exit(int ms)
{
    for (int i = 0; i < ms / 10 && gui_child; i++) {
        gui_tick();
        struct timespec t = {0, 10000000}; nanosleep(&t, NULL);
    }
    gui_tick();
    return !gui_child;
}

static void reset_ui(void)
{
    gui_cleanup();
    if (term_is_active()) terminal_leave();
    gui_trigger_key = 0; key_dispatch_code = 0;
    shift_down = term_shift = term_ctrl = term_alt = 0;
    running = 1; panel = 0; focus = 0; app_notice[0] = 0;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    running = 1;
    const char *catalog = getenv("AU8000_APP_CATALOG");
    assert(catalog && getenv("AU8000_LOADER"));
    apps_load_packages(catalog);
    printf("catalog packages=%d rejected=%d\n", installed_package_count, installed_package_rejected);
    report("U0", app_index("gf-gui") >= 0 && app_index("gf-short") >= 0 && app_index("gf-fail") >= 0 &&
           app_index("gf-cli") >= 0, "fixture catalog loaded through the real parser");
    int base_fds = fd_count();

    /* U1: realistic order — Wayland mirror press arrives before the raw press is processed. */
    reset_ui(); direct_begin(); at_app("gf-gui");
    unsigned ignored0 = wayland_keys_ignored;
    wl_key(K_ENTER, 1);                       /* mirror first: ignored while direct */
    raw_key(K_ENTER, 1);                      /* raw press launches */
    int launched = gui_child > 0, yielded = !direct_active && direct_gui_handoff;
    raw_key(K_ENTER, 0);                      /* raw release after yield: suppressed */
    wl_key(K_ENTER, 0);                       /* mirror release clears the launch key */
    int focus_before = app_focus;
    wl_key(K_DOWN, 1); wl_key(K_DOWN, 0);     /* while the app runs: launcher ignores */
    report("U1", launched && yielded && wayland_keys_ignored == ignored0 + 1 && !gui_trigger_key &&
           app_focus == focus_before && panel == 4,
           "raw Enter launches GUI, yields raw input; mirror press ignored; keys ignored while app runs");
    direct_end(); reset_ui();

    /* U2: hazardous order — raw press processed first, Wayland mirror arrives after the yield. */
    direct_begin(); at_app("gf-gui");
    raw_key(K_ENTER, 1);
    pid_t first_child = gui_child;
    wl_key(K_ENTER, 1);                       /* queued mirror press after handoff */
    int swallowed = gui_child == first_child && panel == 4 && !strstr(app_notice, "already running");
    wl_key(K_ENTER, 0);
    report("U2", first_child > 0 && swallowed && !gui_trigger_key,
           "mirror press after handoff is swallowed (no second launch, no action); release clears it");
    direct_end(); reset_ui();

    /* U3 [DEFECT-F1]: compositor sends no leave and the launch key's release goes to the GUI.
     * After the app exits, the first Enter on the launcher must act. */
    direct_begin(); at_app("gf-short");
    raw_key(K_ENTER, 1);
    int ok_launch = gui_child > 0;
    raw_key(K_ENTER, 0);                      /* suppressed: direct already yielded */
    int exited = wait_gui_exit(5000);
    at_app("system");
    wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);
    report("U3", ok_launch && exited && panel == 3,
           "[DEFECT-F1] first Enter after the app exits must act (no leave event, release went to GUI)");
    direct_end(); reset_ui();

    /* U3b: same, but the compositor sends wl_keyboard.leave when the app takes focus. */
    direct_begin(); at_app("gf-short");
    raw_key(K_ENTER, 1); raw_key(K_ENTER, 0);
    wl_leave();
    wait_gui_exit(5000);
    at_app("system");
    wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);
    report("U3b", panel == 3, "with a leave event the first Enter after return acts");
    wl_enter();                               /* focus back: later cases start focused */
    direct_end(); reset_ui();

    /* U4: a second raw record already buffered when the handoff happens. */
    direct_begin(); at_app("gf-gui");
    {
        unsigned char buf[128]; size_t n = 0;
        wire(TVUI_EV_KEY, K_ENTER, 1, buf, &n); wire(TVUI_EV_SYN, 0, 0, buf, &n);
        wire(TVUI_EV_KEY, K_RIGHT, 1, buf, &n); wire(TVUI_EV_SYN, 0, 0, buf, &n);
        assert(write(raw_w, buf, n) == (ssize_t)n);
        int before = app_focus;
        direct_input_tick();
        report("U4", gui_child > 0 && app_focus == before && !tvui_evdev_live_count(&input_set),
               "buffered Right after the launching Enter is suppressed; reader closed after the poll");
    }
    direct_end(); reset_ui();

    /* U5: modifier held at handoff. */
    direct_begin(); at_app("gf-gui");
    raw_key(K_SHIFT, 1);
    int had_shift = shift_down;
    term_ctrl = term_alt = 1;
    raw_key(K_ENTER, 1);
    int cleared = !shift_down && !term_shift && !term_ctrl && !term_alt;
    wl_key(K_SHIFT, 0);                       /* Wayland release of the held Shift */
    report("U5", had_shift && cleared && !shift_down, "Shift/Ctrl/Alt held at handoff are cleared, not stuck");
    direct_end(); reset_ui();

    /* U6: raw device disconnects in the same batch as the launching key. */
    direct_begin(); at_app("gf-gui");
    {
        int before_fds = fd_count();
        unsigned char buf[64]; size_t n = 0;
        wire(TVUI_EV_KEY, K_ENTER, 1, buf, &n); wire(TVUI_EV_SYN, 0, 0, buf, &n);
        assert(write(raw_w, buf, n) == (ssize_t)n);
        close(raw_w); raw_w = -1;
        direct_input_tick();
        direct_input_tick();
        report("U6", gui_child > 0 && !direct_active && !tvui_evdev_live_count(&input_set) &&
               fd_count() == before_fds - 2 + 1 /* pipe ends gone; app output pipe open */,
               "disconnect during handoff: reader closed once, no descriptor leak");
    }
    direct_end(); reset_ui();

    /* U7 [DEFECT-F2]: app never maps/never takes focus; Back on the launcher must cancel it. */
    at_app("gf-gui");
    wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);   /* Wayland-only launch */
    pid_t stuck = gui_child;
    wl_key(K_BACK, 1); wl_key(K_BACK, 0);
    int cancelled = wait_gui_exit(2000);
    report("U7", stuck > 0 && cancelled && running,
           "[DEFECT-F2] Back while the app has not taken focus cancels it (launcher not stuck)");
    reset_ui();

    /* U8: app cannot start / exits at once. */
    direct_begin(); at_app("gf-fail");
    raw_key(K_ENTER, 1);
    int started = gui_child > 0;
    int gone = wait_gui_exit(5000);
    wl_key(K_ENTER, 0);                       /* mirror release still reaches the launcher */
    int f0 = app_focus;
    wl_key(K_UP, 1); wl_key(K_UP, 0);
    report("U8", started && gone && gui_have_status && gui_last_status == 3 && strstr(app_notice, "code 3") &&
           app_focus == f0 - 1 && panel == 4,
           "failed start: status 3 reported, launcher input works again exactly once");
    printf("NOTE U8 direct_input_active=%d after failed start (raw input stays yielded for the session)\n",
           direct_active);
    direct_end(); reset_ui();

    /* U9: repeated launches in one session. */
    {
        int fds0 = fd_count(), ok = 1;
        for (int i = 0; i < 3; i++) {
            at_app("gf-short");
            wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);
            ok &= gui_child > 0;
            ok &= wait_gui_exit(5000) && gui_last_status == 0;
        }
        int zombies = waitpid(-1, NULL, WNOHANG) > 0;
        report("U9", ok && fd_count() == fds0 && !zombies, "three launches: each exits 0, no fd leak, no zombie");
    }
    reset_ui();

    /* U10: CLI package keeps direct input (terminal path, no yield). */
    direct_begin(); at_app("gf-cli");
    raw_key(K_ENTER, 1); raw_key(K_ENTER, 0);
    report("U10", direct_active && !direct_gui_handoff && !gui_child && panel == 1 && term_is_active(),
           "CLI package runs in the terminal; direct input stays active");
    direct_end(); reset_ui();

    /* U11: Wayland-only session unaffected. */
    direct_input = 0;
    at_app("gf-short");
    wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);
    int w_ok = gui_child > 0 && wait_gui_exit(5000);
    int f1 = app_focus; wl_key(K_UP, 1); wl_key(K_UP, 0);
    report("U11", w_ok && app_focus == f1 - 1 && !direct_gui_handoff, "Wayland-only launch and return");
    reset_ui();

    /* U12: Home while an app runs ends the launcher and its app. */
    at_app("gf-gui");
    wl_key(K_ENTER, 1); wl_key(K_ENTER, 0);
    pid_t child = gui_child;
    wl_key(K_HOME, 1);
    int stopped = !running;
    gui_cleanup();
    report("U12", child > 0 && stopped && kill(child, 0) != 0, "Home exits; cleanup terminates the app group");
    reset_ui();

    /* U14 [DEFECT-F3]: another surface has keyboard focus; raw Right must not move the launcher. */
    direct_begin(); panel = 0; focus = 0;
    wl_leave();
    raw_key(K_RIGHT, 1); raw_key(K_RIGHT, 0);
    int moved = focus != 0;
    wl_enter();
    report("U14", !moved && direct_active,
           "[DEFECT-F3] raw keys are not applied while the launcher lacks keyboard focus");
    direct_end(); reset_ui();

    /* U15 [DEFECT-F3]: the Back that closed the other app is still queued on the raw
     * device when focus returns; it must not be replayed on the launcher. */
    direct_begin(); panel = 0; focus = 0;
    wl_leave();
    {
        unsigned char buf[64]; size_t n = 0;
        wire(TVUI_EV_KEY, K_BACK, 1, buf, &n); wire(TVUI_EV_SYN, 0, 0, buf, &n);
        assert(write(raw_w, buf, n) == (ssize_t)n);   /* queued, not yet ticked */
    }
    wl_enter();                                        /* focus comes back first */
    direct_input_tick();                               /* then the launcher reads raw input */
    report("U15", running && direct_active,
           "[DEFECT-F3] a raw press queued before focus returned is not replayed (launcher keeps running)");
    raw_key(K_RIGHT, 1); raw_key(K_RIGHT, 0);
    report("U16", focus == 1, "after focus returns, a new raw press acts normally");
    direct_end(); reset_ui();

    report("U13", fd_count() == base_fds, "no descriptor growth across all cases");
    printf("UNIT_RESULT cases=%d failures=%d\n", cases, failures);
    return failures;
}
