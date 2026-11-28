/*
 * Headless, deterministic preview of the real AU8000 UI renderer.
 *
 * Includes tools/tvui-prototype.c unchanged (and through it tvui-overview.h,
 * tvui-apps.h and tvui-terminal.h) and calls its real render functions into an
 * in-memory 1920x1080 framebuffer. Only the *data sources* are replaced, using
 * function-like macros defined before the include:
 *   time()        fixed 2026-11-26 10:42 EST
 *   getifaddrs()  synthetic interface list (TEST-NET addresses)
 *   uname()       synthetic kernel identity
 *   fopen()       /proc/meminfo and wlan0 operstate served from memory
 *   posix_openpt() always fails, so terminal_enter() never starts a shell;
 *                 the real intro text is kept and canned output is fed through
 *                 the real ANSI parser.
 * No Wayland connection is made: the prototype's main() is renamed and unused.
 *
 * Usage: tvui-preview OUTDIR
 * Writes OUTDIR/<screen>.ppm, OUTDIR/contact-sheet.ppm and prints CHECK lines.
 * Fixture folders: /tmp/au8000-preview-files and /tmp/au8000-preview-stress
 * (fixed paths so the rendered path text is reproducible; removed on exit).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <math.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/socket.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdlib.h>

static time_t preview_time(time_t *out);
static int preview_getifaddrs(struct ifaddrs **out);
static void preview_freeifaddrs(struct ifaddrs *list);
static int preview_uname(struct utsname *u);
static FILE *preview_fopen(const char *path, const char *mode);
static int preview_posix_openpt(int flags);

#define time(p) preview_time(p)
#define getifaddrs(p) preview_getifaddrs(p)
#define freeifaddrs(p) preview_freeifaddrs(p)
#define uname(p) preview_uname(p)
#define fopen(p, m) preview_fopen(p, m)
#define posix_openpt(f) preview_posix_openpt(f)

/* -DPREVIEW_PROTOTYPE='"/path/to/tvui-prototype.c"' previews a patched copy. */
#ifndef PREVIEW_PROTOTYPE
#define PREVIEW_PROTOTYPE "../tvui-prototype.c"
#endif
#define main tvui_program_main
#include PREVIEW_PROTOTYPE
#undef main

#undef NDEBUG
#include <assert.h>

/* ------------------------------------------------------- synthetic data --- */

#define PREVIEW_EPOCH 1795707720  /* 2026-11-26 15:42:00 UTC = 10:42 AM EST */
#define FIXTURE "/tmp/au8000-preview-files"
#define STRESS  "/tmp/au8000-preview-stress"

static time_t preview_time(time_t *out)
{
    time_t t = (time_t)PREVIEW_EPOCH;
    if (out) *out = t;
    return t;
}

static int preview_many_ifaces;
static struct ifaddrs if_nodes[48];
static struct sockaddr_in if_addrs[48];
static char if_names[48][16];

static int preview_getifaddrs(struct ifaddrs **out)
{
    static const char *names[] = {"lo", "wlan0", "eth0"};
    static const char *ips[] = {"127.0.0.1", "192.0.2.23", "198.51.100.7"};
    int n = preview_many_ifaces ? 40 : 3;
    memset(if_nodes, 0, sizeof if_nodes);
    for (int i = 0; i < n; i++) {
        if (i < 3) snprintf(if_names[i], sizeof if_names[i], "%s", names[i]);
        else snprintf(if_names[i], sizeof if_names[i], "veth%02d", i);
        if_addrs[i].sin_family = AF_INET;
        char ip[32];
        if (i < 3) snprintf(ip, sizeof ip, "%s", ips[i]);
        else snprintf(ip, sizeof ip, "203.0.113.%d", i);
        inet_pton(AF_INET, ip, &if_addrs[i].sin_addr);
        if_nodes[i].ifa_name = if_names[i];
        if_nodes[i].ifa_addr = (struct sockaddr *)&if_addrs[i];
        if_nodes[i].ifa_next = i + 1 < n ? &if_nodes[i + 1] : NULL;
    }
    *out = &if_nodes[0];
    return 0;
}

static void preview_freeifaddrs(struct ifaddrs *list) { (void)list; }

static int preview_uname(struct utsname *u)
{
    memset(u, 0, sizeof *u);
    snprintf(u->sysname, sizeof u->sysname, "Linux");
    snprintf(u->release, sizeof u->release, "4.1.10");
    snprintf(u->machine, sizeof u->machine, "armv7l");
    snprintf(u->nodename, sizeof u->nodename, "au8000-preview");
    return 0;
}

static const char meminfo_text[] =
    "MemTotal:        1534976 kB\nMemFree:          201344 kB\n"
    "MemAvailable:     612352 kB\nSwapTotal:        262140 kB\nSwapFree:         262140 kB\n";
static const char operstate_text[] = "up\n";

static FILE *preview_fopen(const char *path, const char *mode)
{
    if (!strcmp(path, "/proc/meminfo"))
        return fmemopen((void *)meminfo_text, sizeof meminfo_text - 1, "r");
    if (!strcmp(path, "/sys/class/net/wlan0/operstate"))
        return fmemopen((void *)operstate_text, sizeof operstate_text - 1, "r");
    return (fopen)(path, mode);
}

/* terminal_enter() feeds its intro, then calls term_pty_start(); keep a copy
 * of the buffer at that moment and refuse the PTY so no shell is started. */
static term_buffer term_intro_snapshot;
static int pty_refusals;
static int preview_posix_openpt(int flags)
{
    (void)flags;
    term_intro_snapshot = term;
    pty_refusals++;
    errno = ENOSYS;
    return -1;
}

/* --------------------------------------------------------------- output --- */

static uint32_t *fb;
static uint32_t *sheet;
static int sheet_slots;
static int fails, warns;
static char outdir[1024];

#define CHECK(status, id, ...) do { \
        printf("CHECK %s %s ", status, id); printf(__VA_ARGS__); printf("\n"); \
        if (!strcmp(status, "FAIL")) fails++; else if (!strcmp(status, "WARN")) warns++; \
    } while (0)

static void write_ppm(const char *name, const uint32_t *px, int w, int h)
{
    char path[1200];
    snprintf(path, sizeof path, "%s/%s.ppm", outdir, name);
    FILE *f = (fopen)(path, "wb");
    assert(f);
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    unsigned char *row = malloc((size_t)w * 3);
    assert(row);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t p = px[(size_t)y * w + x];
            row[x * 3] = (unsigned char)(p >> 16);
            row[x * 3 + 1] = (unsigned char)(p >> 8);
            row[x * 3 + 2] = (unsigned char)p;
        }
        assert(fwrite(row, 1, (size_t)w * 3, f) == (size_t)w * 3);
    }
    free(row);
    assert(!fclose(f));
}

#define THUMB_DIV 5
#define THUMB_W (WIDTH / THUMB_DIV)
#define THUMB_H (HEIGHT / THUMB_DIV)
#define SHEET_COLS 5
#define SHEET_ROW_H (THUMB_H + 34)

static void add_to_sheet(const char *label)
{
    int slot = sheet_slots++;
    int ox = (slot % SHEET_COLS) * THUMB_W, oy = (slot / SHEET_COLS) * SHEET_ROW_H;
    if (oy + SHEET_ROW_H > HEIGHT) { printf("NOTE contact sheet full; %s omitted\n", label); return; }
    for (int ty = 0; ty < THUMB_H; ty++)
        for (int tx = 0; tx < THUMB_W; tx++) {
            unsigned r = 0, g = 0, b = 0;
            for (int dy = 0; dy < THUMB_DIV; dy++)
                for (int dx = 0; dx < THUMB_DIV; dx++) {
                    uint32_t p = fb[(size_t)(ty * THUMB_DIV + dy) * WIDTH + tx * THUMB_DIV + dx];
                    r += (p >> 16) & 255; g += (p >> 8) & 255; b += p & 255;
                }
            unsigned n = THUMB_DIV * THUMB_DIV;
            sheet[(size_t)(oy + ty) * WIDTH + ox + tx] = 0xFF000000u | (r / n) << 16 | (g / n) << 8 | (b / n);
        }
    fill_rect(sheet, ox, oy + THUMB_H, THUMB_W, 34, C_PANEL);
    fill_rect(sheet, ox + THUMB_W - 2, oy, 2, SHEET_ROW_H, C_BG);
    char shown[32]; snprintf(shown, sizeof shown, "%.23s", label);
    draw_text(sheet, ox + 8, oy + THUMB_H + 9, 2, shown, C_TEXT);
}

/* ---------------------------------------------------------------- checks --- */

static int is_bg(uint32_t p) { return p == C_BG; }

static void frame_checks(const char *name)
{
    long unset = 0;
    int right = -1, bottom = -1, edge_hits = 0;
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < WIDTH; x++) {
            uint32_t p = fb[(size_t)y * WIDTH + x];
            if ((p >> 24) != 0xFF) unset++;
            if (!is_bg(p)) {
                if (x > right) right = x;
                if (y > bottom) bottom = y;
                if (x >= WIDTH - 2 || y >= HEIGHT - 2) edge_hits++;
            }
        }
    if (unset) CHECK("FAIL", "coverage", "%s: %ld pixels never written (sentinel alpha)", name, unset);
    else CHECK("PASS", "coverage", "%s: all %dx%d pixels opaque", name, WIDTH, HEIGHT);
    if (edge_hits) CHECK("FAIL", "clipping", "%s: %d foreground pixels touch the right/bottom edge (content clipped)", name, edge_hits);
    else CHECK("PASS", "clipping", "%s: content inside frame (rightmost x=%d, lowest y=%d)", name, right, bottom);
}

static long count_color(int x, int y, int w, int h, uint32_t c)
{
    long n = 0;
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++)
            if (xx >= 0 && yy >= 0 && xx < WIDTH && yy < HEIGHT && fb[(size_t)yy * WIDTH + xx] == c) n++;
    return n;
}

static void focus_check(const char *name, int x, int y, int w, int h)
{
    long n = count_color(x, y, w, h, C_FOCUS);
    long area = (long)w * h;
    if (n * 2 >= area) CHECK("PASS", "focus", "%s: focus highlight present (%ld of %ld px in focused element)", name, n, area);
    else CHECK("FAIL", "focus", "%s: focus highlight missing (%ld of %ld px)", name, n, area);
}

/* Footer/hint bands must not change when content grows. */
static uint32_t *band_copy(int y0)
{
    uint32_t *c = malloc((size_t)WIDTH * (HEIGHT - y0) * sizeof *c);
    assert(c);
    memcpy(c, fb + (size_t)y0 * WIDTH, (size_t)WIDTH * (HEIGHT - y0) * sizeof *c);
    return c;
}

static void band_compare(const char *name, const uint32_t *base, int y0)
{
    long diff = 0; int first = -1;
    for (int y = y0; y < HEIGHT; y++)
        for (int x = 0; x < WIDTH; x++)
            if (fb[(size_t)y * WIDTH + x] != base[(size_t)(y - y0) * WIDTH + x]) {
                diff++; if (first < 0) first = y;
            }
    if (diff) CHECK("FAIL", "overlap", "%s: stress content changes %ld px in the hint/footer band y>=%d (first at y=%d)", name, diff, y0, first);
    else CHECK("PASS", "overlap", "%s: hint/footer band y>=%d unchanged under stress content", name, y0);
}

static double lum(uint32_t c)
{
    double ch[3] = {((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0};
    for (int i = 0; i < 3; i++) ch[i] = ch[i] <= 0.03928 ? ch[i] / 12.92 : pow((ch[i] + 0.055) / 1.055, 2.4);
    return 0.2126 * ch[0] + 0.7152 * ch[1] + 0.0722 * ch[2];
}

static double contrast(uint32_t a, uint32_t b)
{
    double la = lum(a), lb = lum(b);
    if (la < lb) { double t = la; la = lb; lb = t; }
    return (la + 0.05) / (lb + 0.05);
}

static void contrast_checks(void)
{
    struct { const char *what; uint32_t fg, bg; double need; const char *fail; } pairs[] = {
        {"body text on background", C_TEXT, C_BG, 4.5, "FAIL"},
        {"body text on panel", C_TEXT, C_PANEL, 4.5, "FAIL"},
        {"focused label on focus fill", C_ON_FOCUS, C_FOCUS, 4.5, "FAIL"},
        {"dim hints on background", C_DIM, C_BG, 4.5, "WARN"},
        {"dim description on panel", C_DIM, C_PANEL, 4.5, "WARN"},
        {"focus colour (titles, cursor) on background", C_FOCUS, C_BG, 3.0, "WARN"},
    };
    for (unsigned i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        double r = contrast(pairs[i].fg, pairs[i].bg);
        if (r >= pairs[i].need) CHECK("PASS", "contrast", "%s %.2f:1 (>= %.1f)", pairs[i].what, r, pairs[i].need);
        else CHECK(pairs[i].fail, "contrast", "%s %.2f:1 (< %.1f)", pairs[i].what, r, pairs[i].need);
    }
}

static void emit(const char *name, const char *label)
{
    frame_checks(name);
    write_ppm(name, fb, WIDTH, HEIGHT);
    add_to_sheet(label);
    printf("IMAGE %s %dx%d\n", name, WIDTH, HEIGHT);
}

static void render_screen(void)
{
    for (size_t i = 0; i < (size_t)WIDTH * HEIGHT; i++) fb[i] = 0; /* sentinel */
    render(fb);
}

/* -------------------------------------------------------------- fixtures --- */

static void rm_at(int parent, const char *name)
{
    struct stat st;
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW)) return;
    if (S_ISDIR(st.st_mode)) {
        int dfd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (dfd >= 0) {
            DIR *d = fdopendir(dfd);
            if (d) {
                struct dirent *e;
                while ((e = readdir(d)))
                    if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) { rm_at(dirfd(d), e->d_name); rewinddir(d); }
                closedir(d);
            } else close(dfd);
        }
        unlinkat(parent, name, AT_REMOVEDIR);
    } else unlinkat(parent, name, 0);
}

static void put_file(const char *dir, const char *name, const char *data, size_t len)
{
    char p[PATH_MAX];
    assert(files_join(p, sizeof p, dir, name));
    int out = open(p, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    assert(out >= 0);
    assert(write(out, data, len) == (ssize_t)len);
    close(out);
}

static void put_dir(const char *dir, const char *name)
{
    char p[PATH_MAX];
    if (name) assert(files_join(p, sizeof p, dir, name)); else snprintf(p, sizeof p, "%s", dir);
    assert(!mkdir(p, 0755));
}

static void make_fixtures(void)
{
    rm_at(AT_FDCWD, FIXTURE); rm_at(AT_FDCWD, STRESS);
    put_dir(FIXTURE, NULL);
    put_dir(FIXTURE, "apps"); put_dir(FIXTURE, "logs"); put_dir(FIXTURE, "media"); put_dir(FIXTURE, "releases");
    static const char readme[] =
        "AU8000 preview fixture\r\n"
        "======================\n\n"
        "This folder is synthetic sample data for the host preview.\n"
        "It is created under /tmp and removed when rendering ends.\n\n"
        "Lines are shown as plain text:\n"
        "\t- tabs become a single space\n"
        "\t- carriage returns are dropped\n"
        "\t- other control bytes are shown as '?': [\x01\x7f]\n\n"
        "A line longer than the preview width wraps at 104 characters, like this one: "
        "abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz0123456789.\n";
    put_file(FIXTURE, "README.txt", readme, sizeof readme - 1);
    put_file(FIXTURE, "notes.md", "# Notes\n\n- remote: LEFT/RIGHT choose\n", 37);
    put_file(FIXTURE, "settings.conf", "theme=dark\nscale=2\n", 19);
    put_file(FIXTURE, "firmware.bin", "\x7f" "ELF\0\0\0\1", 8);
    put_file(FIXTURE, "ui.log", "10:41:58 started\n10:42:00 frame 1\n", 34);
    put_file(FIXTURE, "tab\there.txt", "x\n", 2);
    put_file(FIXTURE, "a-very-long-file-name-used-to-show-how-the-list-truncates-names-that-exceed-the-row-width-of-one-hundred-characters.txt", "x\n", 2);
    char p[PATH_MAX];
    assert(files_join(p, sizeof p, FIXTURE, "current"));
    assert(!symlink("releases/0.4-preview", p));

    /* Stress: deep path, 40 long names, one oversized single-line file. */
    char deep[PATH_MAX];
    snprintf(deep, sizeof deep, "%s", STRESS);
    put_dir(deep, NULL);
    const char *parts[] = {"opt", "usr", "local", "au8000", "releases", "0.4-preview-build-with-a-long-name", "share", "documentation", "examples"};
    for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        char next[PATH_MAX];
        assert(files_join(next, sizeof next, deep, parts[i]));
        snprintf(deep, sizeof deep, "%s", next);
        put_dir(deep, NULL);
    }
    for (int i = 0; i < 40; i++) {
        char name[256];
        snprintf(name, sizeof name, "entry-%02d-%s", i,
                 "with-a-name-that-is-long-enough-to-reach-past-the-one-hundred-character-row-limit-of-the-files-list-view");
        if (i % 7 == 0) put_dir(deep, name); else put_file(deep, name, "data\n", 5);
    }
    char longline[5000];
    for (size_t i = 0; i < sizeof longline; i++) longline[i] = "lorem ipsum dolor sit amet "[i % 27];
    put_file(STRESS, "single-line.txt", longline, sizeof longline);
}

static int choose(const char *name)
{
    for (int i = 0; i < file_count; i++) if (!strcmp(file_entries[i].name, name)) { file_focus = i; return 1; }
    return 0;
}

static void term_feed_str(const char *s) { term_feed(&term, s, strlen(s)); }

/* ------------------------------------------------------------------ main --- */

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: %s OUTDIR\n", argv[0]); return 2; }
    snprintf(outdir, sizeof outdir, "%s", argv[1]);
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    tzset();
    fb = malloc((size_t)WIDTH * HEIGHT * sizeof *fb);
    sheet = malloc((size_t)WIDTH * HEIGHT * sizeof *sheet);
    assert(fb && sheet);
    for (size_t i = 0; i < (size_t)WIDTH * HEIGHT; i++) sheet[i] = C_BG;
    make_fixtures();
    contrast_checks();

    /* Overview */
    panel = 0; focus = 0;
    render_screen(); emit("01-overview", "01 overview");
    focus_check("01-overview", (WIDTH - (4 * 360 + 3 * 40)) / 2, 560, 360, 220);
    focus = 3;
    render_screen(); emit("02-overview-apps-focus", "02 overview, APPS");
    focus_check("02-overview-apps-focus", (WIDTH - (4 * 360 + 3 * 40)) / 2 + 3 * 400, 560, 360, 220);

    /* Console with canned capture (console_run() is not called). */
    panel = 1; preset_index = 0;
    snprintf(command_line, sizeof command_line, "uname -a");
    snprintf(console_output, sizeof console_output,
             "Linux au8000-preview 4.1.10 #1 SMP PREEMPT armv7l GNU/Linux\n[exit 0]");
    render_screen(); emit("03-console", "03 console");
    uint32_t *console_band = band_copy(HEIGHT - 112);

    panel = 2; render_screen(); emit("04-network", "04 network");
    uint32_t *network_band = band_copy(HEIGHT - 112);
    panel = 3; render_screen(); emit("05-system", "05 system");

    /* Apps: navigate with the real key handler to TERMINAL. */
    panel = 4; app_focus = 0;
    while (strcmp(app_catalog[app_focus].id, "terminal")) apps_key(108, 1);
    render_screen(); emit("06-apps", "06 apps");
    focus_check("06-apps", 75, 170 + app_focus * 110 - 15, WIDTH - 150, 90);

    /* Files on the fixture; focus README.txt via DOWN presses. */
    panel = 5;
    assert(files_load(FIXTURE));
    while (strcmp(file_entries[file_focus].name, "README.txt")) apps_key(108, 1);
    render_screen(); emit("07-files", "07 files");
    focus_check("07-files", 75, 205 + (file_focus % 14) * 48 - 7, WIDTH - 150, 42);
    uint32_t *files_band = band_copy(HEIGHT - 112);
    apps_key(28, 1);
    assert(file_preview);
    render_screen(); emit("08-text-preview", "08 text preview");
    uint32_t *preview_band = band_copy(HEIGHT - 112);
    apps_key(158, 1);

    /* Terminal: real terminal_enter() with the PTY refused, canned output. */
    panel = 1;
    terminal_enter();
    assert(term_is_active() && pty_refusals == 1 && term_master < 0);
    term = term_intro_snapshot;
    term_master = open("/dev/null", O_RDWR | O_CLOEXEC); /* shows [running]; never a shell */
    term_feed_str("\x1b]0;au8000 shell\x07");
    term_feed_str("# uname -sr\r\nLinux 4.1.10\r\n");
    term_feed_str("# uptime\r\n 10:42:00 up 3 days,  2:11,  load average: 0.41, 0.37, 0.30\r\n");
    term_feed_str("# ls --color=always /opt/usr/local/au8000\r\n"
                  "\x1b[1;34mreleases\x1b[0m  \x1b[1;36mcurrent\x1b[0m  run-userspace.sh  userspace-release.txt\r\n");
    term_feed_str("# df -h /opt\r\nFilesystem      Size  Used Avail Use% Mounted on\r\n"
                  "/dev/mmcblk0p8  2.9G  1.1G  1.8G  38% /opt\r\n");
    term_feed_str("# sh copy.sh\r\ncopying  10%\rcopying  55%\rcopying 100%\x1b[K\r\n");
    term_feed_str("# echo a line longer than one hundred columns wraps onto the next row of the line-oriented buffer like this\r\n"
                  "a line longer than one hundred columns wraps onto the next row of the line-oriented buffer like this\r\n");
    term_feed_str("# ");
    terminal_key(106, 1);  /* remote RIGHT: preset "uptime" */
    render_screen(); emit("09-terminal", "09 terminal");
    {
        int total = term_total_lines(&term), first = total - TERM_ROWS - term.offset;
        if (first < 0) first = 0;
        int row = total - 1 - first;
        int cx = 90 + term.cursor_col * 8 * TERM_TEXT_SCALE, cy = 168 + row * TERM_LINE_HEIGHT + 8 * TERM_TEXT_SCALE;
        long n = count_color(cx, cy, 8 * TERM_TEXT_SCALE, 3, C_FOCUS);
        if (n == 8 * TERM_TEXT_SCALE * 3) CHECK("PASS", "focus", "09-terminal: cursor bar drawn at column %d row %d (%dx3 px)", term.cursor_col, row, 8 * TERM_TEXT_SCALE);
        else CHECK("FAIL", "focus", "09-terminal: cursor bar missing at expected cell (%ld px)", n);
    }
    uint32_t *term_band = band_copy(HEIGHT - 122);

    /* Scrollback view: 120 more lines, then 50 lines back via the real keys. */
    for (int i = 0; i < 120; i++) { char l[64]; snprintf(l, sizeof l, "row %03d of canned output\r\n", i); term_feed_str(l); }
    term_feed_str("# ");
    for (int i = 0; i < 50; i++) terminal_key(103, 1);
    render_screen(); emit("10-terminal-scrollback", "10 terminal scroll");
    terminal_key(109, 1); terminal_key(109, 1);  /* PageDown back to the bottom */

    /* Keyboard-editing mode: a USB key press switches out of remote mode
     * (the byte goes to /dev/null, not a shell). */
    terminal_key(30, 1);
    render_screen(); emit("11-terminal-keyboard", "11 terminal keys");

    /* ---- Stress variants (same renderer, bigger content) ---- */
    for (int i = 0; i < 400; i++) {
        char l[160]; snprintf(l, sizeof l, "%04d %s\r\n", i,
            "wide output 0123456789 abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789 overflowing-column-text");
        term_feed_str(l);
    }
    term.offset = 0;
    term_remote = 1;  /* same footer mode as the 09-terminal baseline */
    render_screen(); emit("s1-terminal-full", "s1 terminal full");
    band_compare("s1-terminal-full", term_band, HEIGHT - 122);
    terminal_leave();

    panel = 1;
    memset(command_line, 'x', sizeof command_line - 1); command_line[sizeof command_line - 1] = 0;
    memcpy(command_line, "find /opt -name ", 16);
    console_output[0] = 0;
    for (int i = 0; i < 45; i++) {
        size_t n = strlen(console_output);
        snprintf(console_output + n, sizeof console_output - n, "/opt/usr/local/au8000/releases/0.4-preview/share/item-%02d.txt\n", i);
    }
    strncat(console_output, "[exit 0]", sizeof console_output - strlen(console_output) - 1);
    render_screen(); emit("s2-console-long", "s2 console long");
    band_compare("s2-console-long", console_band, HEIGHT - 112);

    panel = 2; preview_many_ifaces = 1;
    render_screen(); emit("s3-network-many", "s3 network many");
    band_compare("s3-network-many", network_band, HEIGHT - 112);
    preview_many_ifaces = 0;

    panel = 5;
    {
        char deep[PATH_MAX];
        snprintf(deep, sizeof deep, "%s/opt/usr/local/au8000/releases/0.4-preview-build-with-a-long-name/share/documentation/examples", STRESS);
        assert(files_load(deep));
        for (int i = 0; i < 20; i++) apps_key(108, 1);
        render_screen(); emit("s4-files-page2", "s4 files page 2");
        focus_check("s4-files-page2", 75, 205 + (file_focus % 14) * 48 - 7, WIDTH - 150, 42);
        band_compare("s4-files-page2", files_band, HEIGHT - 112);
    }
    assert(files_load(STRESS) && choose("single-line.txt"));
    files_open();
    render_screen(); emit("s5-preview-long", "s5 preview long");
    band_compare("s5-preview-long", preview_band, HEIGHT - 112);
    if (strstr(file_text, "Preview limited")) {
        /* apps_text() draws at most 23 lines of 104 characters. */
        size_t shown = 0, lines = 0, run = 0;
        for (const char *q = file_text; *q && lines < 23; q++, shown++) {
            if (*q == '\n' || ++run == 104) { lines++; run = 0; }
        }
        if (shown < strlen(file_text))
            CHECK("WARN", "readability", "s5-preview-long: the \"Preview limited\" notice is past the 23 visible lines (%zu of %zu chars shown)", shown, strlen(file_text));
        else CHECK("PASS", "readability", "s5-preview-long: truncation notice visible");
    }
    file_preview = 0;

    write_ppm("contact-sheet", sheet, WIDTH, HEIGHT);
    printf("IMAGE contact-sheet %dx%d\n", WIDTH, HEIGHT);
    CHECK("INFO", "readability", "smallest text is scale 2 of an 8x8 font: 16 px cells, ~14 px glyph height at 1920x1080");
    CHECK(pty_refusals == 1 ? "PASS" : "FAIL", "isolation", "PTY open attempts refused: %d (no shell started)", pty_refusals);

    free(console_band); free(network_band); free(files_band); free(preview_band); free(term_band);
    rm_at(AT_FDCWD, FIXTURE); rm_at(AT_FDCWD, STRESS);
    struct stat st;
    CHECK(lstat(FIXTURE, &st) && lstat(STRESS, &st) ? "PASS" : "FAIL", "fixtures", "temporary fixture folders removed");
    printf("SUMMARY fails=%d warns=%d\n", fails, warns);
    return fails ? 1 : 0;
}
