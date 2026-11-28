/* Streaming-service bridge for the AU8000 launcher (panel 6).
 *
 * Lists installed Samsung/Tizen streaming apps and hands off to one with the
 * same proven path as the Internet bridge: `app_launcher -u 5001 -s APPID`
 * (signed stock binary), after which the launcher exits so the service owns
 * the screen. Playback, DRM and hardware decode stay inside Samsung's apps.
 *
 * App IDs come from the read-only inventory of the owner's TV
 * (local/evidence/20261127T164951Z-streaming-app-inventory.json). On panel
 * open, `app_launcher -u 5001 -l` runs as a bounded background child (64 KiB,
 * 4 s) and only installed services are shown; if the listing fails, all are
 * shown and a failed launch is reported as usual.
 *
 * Include from tvui-apps.h after tizen_app_open() is defined.
 * AU8000_APP_LAUNCHER overrides /usr/bin/app_launcher (host tests only).
 */
#ifndef TVUI_STREAMING_H
#define TVUI_STREAMING_H

struct streaming_service { const char *label, *appid; };
static const struct streaming_service streaming_services[] = {
    {"NETFLIX", "org.tizen.netflix-app"},
    {"YOUTUBE", "com.samsung.tv.cobalt-yt"},
    {"PRIME VIDEO", "org.tizen.primevideo"},
    {"DISNEY+", "MCmYXNxgcu.DisneyPlus"},
    {"HULU", "LBUAQX1exg.Hulu"},
    {"HBO MAX", "cj37Ni3qXM.HBONow"},
    {"APPLE TV", "com.samsung.tv.aria-video"},
    {"PEACOCK", "gzcc4LRFBF.Peacock"},
    {"PARAMOUNT+", "rJyOSqC6Up.CBSAllAccess"},
    {"PLEX", "kIciSQlYEM.plex"},
    {"TUBI", "3KA0pm7a7V.TubiTV"},
    {"YOUTUBE TV", "PvWgqxV3Xa.YouTubeTV"},
    {"SLING TV", "ZmmGjO6VKO.slingtv"},
    {"SPOTIFY", "rJeHak5zRg.Spotify"},
    {"SAMSUNG TV PLUS", "com.samsung.tv.tvPlusDeeplinker"},
};
#define STREAMING_COUNT ((int)(sizeof streaming_services / sizeof streaming_services[0]))
#define STREAMING_PAGE 6
#define STREAMING_SCAN_CAP 65536
#define STREAMING_SCAN_SECONDS 4

enum { SCAN_NONE, SCAN_RUNNING, SCAN_DONE, SCAN_FAILED };
static int streaming_scan_state, streaming_focus;
static unsigned char streaming_installed[STREAMING_COUNT];
static pid_t streaming_scan_child;
static int streaming_scan_fd = -1;
static char streaming_scan_buf[STREAMING_SCAN_CAP + 1];
static size_t streaming_scan_len;
static struct timespec streaming_scan_start;

static const char *app_launcher_path(void)
{
    const char *p = getenv("AU8000_APP_LAUNCHER");
    return p && *p ? p : "/usr/bin/app_launcher";
}

/* Visible services in table order; returns how many. */
static int streaming_visible(int out[STREAMING_COUNT])
{
    int n = 0;
    for (int i = 0; i < STREAMING_COUNT; i++)
        if (streaming_scan_state != SCAN_DONE || streaming_installed[i]) out[n++] = i;
    return n;
}

static void streaming_scan_stop(void)
{
    if (streaming_scan_child > 0) {
        kill(-streaming_scan_child, SIGKILL); kill(streaming_scan_child, SIGKILL);
        waitpid(streaming_scan_child, NULL, 0);
    }
    streaming_scan_child = 0;
    if (streaming_scan_fd >= 0) close(streaming_scan_fd);
    streaming_scan_fd = -1;
}

static void streaming_scan_begin(void)
{
    if (streaming_scan_state == SCAN_RUNNING) return;
    int p[2];
    streaming_scan_len = 0;
    if (pipe(p)) { streaming_scan_state = SCAN_FAILED; return; }
    fcntl(p[0], F_SETFD, FD_CLOEXEC); fcntl(p[1], F_SETFD, FD_CLOEXEC);
    pid_t child = fork();
    if (child == 0) {
        setpgid(0, 0);
        int sink = open("/dev/null", O_RDWR);
        if (sink >= 0) { dup2(sink, 0); dup2(sink, 2); }
        dup2(p[1], 1);
        execl(app_launcher_path(), "app_launcher", "-u", "5001", "-l", (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (child < 0) { close(p[0]); streaming_scan_state = SCAN_FAILED; return; }
    setpgid(child, child);
    fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);
    streaming_scan_child = child;
    streaming_scan_fd = p[0];
    streaming_scan_state = SCAN_RUNNING;
    clock_gettime(CLOCK_MONOTONIC, &streaming_scan_start);
}

static void streaming_scan_finish(int status_ok)
{
    streaming_scan_buf[streaming_scan_len] = 0;
    int listed = 0;
    for (int i = 0; i < STREAMING_COUNT; i++) {
        char quoted[96];
        snprintf(quoted, sizeof quoted, "'%s'", streaming_services[i].appid);
        streaming_installed[i] = strstr(streaming_scan_buf, quoted) != NULL;
    }
    /* A usable listing has app_launcher's "\t'label'\t 'appid'" rows and was
     * read completely: a truncated listing must not hide installed apps. */
    listed = strstr(streaming_scan_buf, "\t'") != NULL;
    int complete = streaming_scan_len < STREAMING_SCAN_CAP;
    streaming_scan_state = status_ok && listed && complete ? SCAN_DONE : SCAN_FAILED;
}

static int streaming_scan_pending;

/* Bounded, non-blocking progress of the installed-apps listing. The listing
 * starts from the main loop (never inside apps_start or a control request)
 * and is stopped as soon as the Streaming panel is left. */
static int streaming_tick(void)
{
    if (panel != 6) {
        streaming_scan_pending = 0;
        if (streaming_scan_state == SCAN_RUNNING) { streaming_scan_stop(); streaming_scan_state = SCAN_NONE; }
        return 0;
    }
    if (streaming_scan_pending) { streaming_scan_pending = 0; streaming_scan_begin(); return 1; }
    if (streaming_scan_state != SCAN_RUNNING) return 0;
    for (int rounds = 0; rounds < 16 && streaming_scan_fd >= 0; rounds++) {
        if (streaming_scan_len >= STREAMING_SCAN_CAP) {       /* cap reached: stop reading */
            close(streaming_scan_fd); streaming_scan_fd = -1; break;
        }
        ssize_t n = read(streaming_scan_fd, streaming_scan_buf + streaming_scan_len,
                         STREAMING_SCAN_CAP - streaming_scan_len);
        if (n > 0) { streaming_scan_len += (size_t)n; continue; }
        if (n == 0) { close(streaming_scan_fd); streaming_scan_fd = -1; break; }
        if (errno == EINTR) continue;
        break;                                                  /* EAGAIN: try next tick */
    }
    int status = 0;
    pid_t r = streaming_scan_child > 0 ? waitpid(streaming_scan_child, &status, WNOHANG) : -1;
    if (r == streaming_scan_child && streaming_scan_fd < 0) {
        streaming_scan_child = 0;
        streaming_scan_finish(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return 1;
    }
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - streaming_scan_start.tv_sec >= STREAMING_SCAN_SECONDS) {
        streaming_scan_stop();
        streaming_scan_state = SCAN_FAILED;
        return 1;
    }
    return 0;
}

static void streaming_open(void)
{
    panel = 6;
    streaming_focus = 0;
    if (streaming_scan_state != SCAN_RUNNING) streaming_scan_pending = 1;   /* started by streaming_tick() */
    dirty = 1;
}

static void streaming_cleanup(void) { streaming_scan_stop(); }

static void streaming_key(uint32_t key)
{
    int vis[STREAMING_COUNT], n = streaming_visible(vis);
    if (streaming_focus >= n) streaming_focus = n ? n - 1 : 0;
    if (key == 158 || key == 174 || key == 1) { panel = 4; return; }      /* Back: Apps */
    if (browser_child || !n) return;                                     /* handoff in progress */
    if (key == 103) streaming_focus = (streaming_focus + n - 1) % n;
    else if (key == 108) streaming_focus = (streaming_focus + 1) % n;
    else if (key == 105) streaming_focus = streaming_focus >= STREAMING_PAGE ? streaming_focus - STREAMING_PAGE : 0;
    else if (key == 106) streaming_focus = streaming_focus + STREAMING_PAGE < n ? streaming_focus + STREAMING_PAGE : n - 1;
    else if (key == 28 || key == 96) {
        const struct streaming_service *s = &streaming_services[vis[streaming_focus]];
        tizen_app_open(s->appid, s->label, s->label, s->appid);
    }
}

static void streaming_render(uint32_t *fb)
{
    int vis[STREAMING_COUNT], n = streaming_visible(vis);
    if (streaming_focus >= n) streaming_focus = n ? n - 1 : 0;
    draw_text(fb, 90, 70, 4, "STREAMING", C_FOCUS);
    const char *state = streaming_scan_state == SCAN_RUNNING ? "CHECKING INSTALLED APPS..." :
                        streaming_scan_state == SCAN_DONE ? "INSTALLED SERVICES" :
                        "COULD NOT LIST INSTALLED APPS: SHOWING ALL";
    draw_text(fb, 90, 130, 2, state, C_DIM);
    int page_start = (streaming_focus / STREAMING_PAGE) * STREAMING_PAGE;
    if (n > STREAMING_PAGE) {
        char page[64]; int last = page_start + STREAMING_PAGE; if (last > n) last = n;
        snprintf(page, sizeof page, "%d-%d OF %d", page_start + 1, last, n);
        draw_text(fb, 1400, 85, 2, page, C_DIM);
    }
    for (int k = page_start; k < n && k < page_start + STREAMING_PAGE; k++) {
        int y = 190 + (k - page_start) * 100, chosen = k == streaming_focus;
        fill_rect(fb, 75, y - 15, WIDTH - 150, 82, chosen ? C_FOCUS : C_PANEL);
        draw_text(fb, 100, y, 3, streaming_services[vis[k]].label, chosen ? C_ON_FOCUS : C_TEXT);
        draw_text(fb, 100, y + 36, 2, "Opens the Samsung app. Leaves this interface.", chosen ? C_ON_FOCUS : C_DIM);
    }
    if (!n) draw_text(fb, 100, 200, 3, "NO STREAMING APPS INSTALLED", C_TEXT);
    draw_text(fb, 90, 820, 2, app_notice, C_TEXT);
    draw_text(fb, 90, HEIGHT - 65, 2, "UP/DOWN: CHOOSE   LEFT/RIGHT: PAGE   ENTER: OPEN   BACK: APPS   HOME: EXIT", C_DIM);
}

#endif
