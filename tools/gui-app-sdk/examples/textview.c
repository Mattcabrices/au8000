/*
 * textview — AU8000 read-only Text Viewer, the reference app for the auwl SDK.
 *
 * Standalone static Wayland client (tools/gui-app-sdk/auwl.c) that shows one
 * text file with a title bar, line numbers, line/page scrolling and optional
 * wrapping. Remote/keyboard only; no on-screen keyboard, no writes.
 * See usage() for keys, limits and exit codes.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "auwl.h"
#include "auwl-draw.h"
#include "textview-model.h"

#define TEXTVIEW_VERSION "0.1.0"

/* Linux input key codes (as in tools/tvui-prototype.c). */
#define K_ESC 1
#define K_ENTER 28
#define K_KPENTER 96
#define K_HOME 102
#define K_UP 103
#define K_PGUP 104
#define K_LEFT 105
#define K_RIGHT 106
#define K_DOWN 108
#define K_PGDN 109
#define K_POWER 116
#define K_BACK 158
#define K_HOMEPAGE 172
#define K_EXIT 174

struct app {
    struct tv_doc doc;
    struct tv_view view;
    const char *name;        /* display name (basename) */
    int scale, quit, width, height;
    unsigned key_presses;
};

/* ------------------------------------------------------------------ keys */

/* Returns 1 if the view changed (redraw), 0 otherwise; sets a->quit on Back. */
static int app_key(struct app *a, uint32_t key, int pressed)
{
    if (!pressed) return 0;
    a->key_presses++;
    switch (key) {
    case K_UP: return tv_scroll(&a->doc, &a->view, -1);
    case K_DOWN: return tv_scroll(&a->doc, &a->view, 1);
    case K_LEFT: case K_PGUP: return tv_page(&a->doc, &a->view, -1);
    case K_RIGHT: case K_PGDN: return tv_page(&a->doc, &a->view, 1);
    case K_ENTER: case K_KPENTER: tv_set_wrap(&a->doc, &a->view, !a->view.wrap); return 1;
    case K_BACK: case K_EXIT: case K_ESC: case K_HOMEPAGE: case K_HOME: case K_POWER:
        a->quit = 1;
        return 0;
    default: return 0;
    }
}

/* ---------------------------------------------------------------- layout */

static int digits(uint32_t n) { int d = 1; while (n >= 10) { n /= 10; d++; } return d; }

#define CELL(a) (8 * (a)->scale)
#define LINE_H(a) (10 * (a)->scale)
#define BAR_H(a) (12 * (a)->scale)
#define MARGIN(a) (8 * (a)->scale)

static int gutter_cells(const struct app *a) { return digits(a->doc.nlines ? a->doc.nlines : 1) + 1; }

static void app_layout(struct app *a, int w, int h)
{
    a->width = w;
    a->height = h;
    int text_w = w - 2 * MARGIN(a) - gutter_cells(a) * CELL(a);
    int text_h = h - 2 * BAR_H(a) - 2 * a->scale;
    a->view.cols = text_w / CELL(a);
    a->view.rows = text_h / LINE_H(a);
    tv_clamp(&a->doc, &a->view);
}

/* ---------------------------------------------------------------- render */

struct rowctx { const struct app *a; const struct auwl_fb *fb; int y0, x_num, x_text; };

static void draw_row(void *p, int r, const char *text, int len, uint32_t line, int first, int clipped)
{
    struct rowctx *c = p;
    const struct app *a = c->a;
    int y = c->y0 + r * LINE_H(a);
    if (first) {
        char num[16];
        snprintf(num, sizeof num, "%*u", gutter_cells(a) - 1, (unsigned)(line + 1));
        auwl_text(c->fb, c->x_num, y, a->scale, num, AUWL_C_DIM);
    }
    auwl_text_n(c->fb, c->x_text, y, a->scale, text, (size_t)len, AUWL_C_TEXT);
    if (clipped)   /* line continues to the right: mark the last cell */
        auwl_fill(c->fb, c->x_text + (len - 1) * CELL(a), y, CELL(a), 8 * a->scale, AUWL_C_FOCUS);
}

static void app_render(struct app *a, const struct auwl_fb *fb)
{
    if (fb->width != a->width || fb->height != a->height) app_layout(a, fb->width, fb->height);
    int s = a->scale, bar = BAR_H(a), m = MARGIN(a), ty = (bar - 8 * s) / 2;
    auwl_fill(fb, 0, 0, fb->width, fb->height, AUWL_C_BG);
    /* title bar */
    auwl_fill(fb, 0, 0, fb->width, bar, AUWL_C_PANEL);
    auwl_fill(fb, 0, bar - s, fb->width, s, AUWL_C_PANEL_EDGE);
    int x = auwl_text(fb, m, ty, s, "TEXT VIEWER", AUWL_C_FOCUS);
    x = auwl_text(fb, x, ty, s, "  ", AUWL_C_TEXT);
    char status[96];
    uint32_t last = 0;
    struct rowctx rc = { a, fb, bar + 2 * s, m, m + gutter_cells(a) * CELL(a) };
    int shown = 0;
    if (!a->doc.binary) shown = tv_visible(&a->doc, &a->view, draw_row, &rc, &last);
    if (a->doc.binary) snprintf(status, sizeof status, "BINARY");
    else if (!a->doc.nlines) snprintf(status, sizeof status, "EMPTY");
    else snprintf(status, sizeof status, "%u-%u/%u%s", (unsigned)a->view.line + 1, (unsigned)last + 1,
                  (unsigned)a->doc.nlines, a->view.wrap ? " WRAP" : "");
    int sx = fb->width - m - auwl_text_w(status, s);
    /* file name, clipped so it never runs into the status field */
    int name_cells = (sx - x - CELL(a)) / CELL(a);
    if (name_cells > 0) auwl_text_n(fb, x, ty, s, a->name, (size_t)name_cells, AUWL_C_TEXT);
    auwl_text(fb, sx, ty, s, status, AUWL_C_TEXT);
    (void)shown;
    /* body notices */
    if (a->doc.binary) {
        const char *t1 = "Binary file: not displayed";
        auwl_text(fb, (fb->width - auwl_text_w(t1, s)) / 2, fb->height / 2 - 8 * s, s, t1, AUWL_C_FOCUS);
    } else if (!a->doc.nlines) {
        const char *t1 = "(empty file)";
        auwl_text(fb, (fb->width - auwl_text_w(t1, s)) / 2, fb->height / 2 - 8 * s, s, t1, AUWL_C_DIM);
    }
    /* footer: notice left, key help right */
    int fy = fb->height - bar;
    auwl_fill(fb, 0, fy, fb->width, bar, AUWL_C_PANEL);
    auwl_fill(fb, 0, fy, fb->width, s, AUWL_C_PANEL_EDGE);
    char notice[128] = "";
    if (a->doc.truncated)
        snprintf(notice, sizeof notice, "TRUNCATED: first %zu of %lld bytes", a->doc.len, a->doc.file_size);
    else if (a->doc.lines_truncated)
        snprintf(notice, sizeof notice, "TRUNCATED: first %u lines", (unsigned)a->doc.nlines);
    const char *help = "UP/DOWN line  LEFT/RIGHT page  ENTER wrap  BACK exit";
    int hx = fb->width - m - auwl_text_w(help, s);
    auwl_text(fb, hx, fy + ty, s, help, AUWL_C_DIM);
    if (*notice) {
        int cells = (hx - m - CELL(a)) / CELL(a);
        if (cells > 0) auwl_text_n(fb, m, fy + ty, s, notice, (size_t)cells, AUWL_C_FOCUS);
    }
}

/* -------------------------------------------------------- auwl callbacks */

static struct auwl wl;   /* static: holds the 16 KiB receive buffer */

static void cb_draw(void *u, const struct auwl_fb *fb) { app_render(u, fb); }

static int cb_key(void *u, uint32_t key, int pressed)
{
    struct app *a = u;
    int changed = app_key(a, key, pressed);
    if (a->quit) auwl_quit(&wl);
    return changed;
}

static volatile sig_atomic_t stop_flag;
static void on_signal(int sig) { (void)sig; stop_flag = 1; }

/* -------------------------------------------------------------- selftest */

static int st_pass, st_fail;
#define CHECK(cond, what) do { if (cond) st_pass++; else { st_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)

static uint64_t fnv(const uint32_t *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

struct collect { char rows[64][160]; int n; int first[64], clipped[64]; uint32_t line[64]; };
static void collect_row(void *p, int r, const char *t, int len, uint32_t line, int first, int clipped)
{
    struct collect *c = p;
    if (r < 64) {
        int l = len < 159 ? len : 159;
        memcpy(c->rows[r], t, (size_t)l);
        c->rows[r][l] = 0;
        c->first[r] = first; c->clipped[r] = clipped; c->line[r] = line;
        c->n = r + 1;
    }
}

static int selftest(void)
{
    char err[256];
    struct tv_doc d;
    struct tv_view v;
    struct collect c;
    uint32_t last;

    /* loading and line indexing */
    CHECK(tv_load_mem(&d, "", 0, 4096, 0, err, sizeof err) == 0 && d.nlines == 0 && !d.binary, "empty doc");
    tv_free(&d);
    CHECK(tv_load_mem(&d, "abc", 3, 4096, 0, err, sizeof err) == 0 && d.nlines == 1 && d.blen[0] == 3, "unterminated line");
    tv_free(&d);
    CHECK(tv_load_mem(&d, "a\r\nb\r\n\n", 7, 4096, 0, err, sizeof err) == 0 && d.nlines == 3 && d.blen[0] == 1
          && d.blen[1] == 1 && d.blen[2] == 0, "CRLF and empty line");
    tv_free(&d);
    CHECK(tv_load_mem(&d, "a\0b", 3, 4096, 0, err, sizeof err) == 0 && d.binary && d.nlines == 0, "NUL => binary");
    tv_free(&d);
    {
        char ctl[100];
        memset(ctl, 'x', sizeof ctl);
        for (int i = 0; i < 11; i++) ctl[i * 9] = 1;
        CHECK(tv_load_mem(&d, ctl, sizeof ctl, 4096, 0, err, sizeof err) == 0 && d.binary, ">10% control => binary");
        tv_free(&d);
        for (int i = 0; i < 11; i++) ctl[i * 9] = 27;   /* ESC (ANSI logs) is text */
        CHECK(tv_load_mem(&d, ctl, sizeof ctl, 4096, 0, err, sizeof err) == 0 && !d.binary, "ESC is text");
        tv_free(&d);
    }
    CHECK(tv_load_mem(&d, "0123456789abcdefXYZ", 19, 16, 0, err, sizeof err) == 0 && d.truncated && d.len == 16,
          "byte cap truncates");
    tv_free(&d);
    CHECK(tv_load_mem(&d, "x", 1, 8, 0, err, sizeof err) != 0, "cap below minimum rejected");
    tv_free(&d);
    CHECK(tv_load_mem(&d, "1\n2\n3\n4\n", 8, 4096, 2, err, sizeof err) == 0 && d.nlines == 2 && d.lines_truncated,
          "line cap");
    tv_free(&d);
    CHECK(tv_load_mem(&d, "1\n2\n", 4, 4096, 2, err, sizeof err) == 0 && d.nlines == 2 && !d.lines_truncated,
          "line cap exact is not truncation");
    tv_free(&d);

    /* display mapping */
    CHECK(tv_cols("\t", 1) == 8 && tv_cols("ab\tc", 4) == 9, "tab stops of 8");
    CHECK(tv_cols("\xc3\xa9t\xc3\xa9", 5) == 3, "UTF-8 sequence is one cell");
    CHECK(tv_cols("a\x01" "b", 3) == 3, "control byte is one cell");

    /* scrolling: 10 short lines, 4 rows */
    const char *ten = "l1\nl2\nl3\nl4\nl5\nl6\nl7\nl8\nl9\nl10\n";
    tv_load_mem(&d, ten, strlen(ten), 4096, 0, err, sizeof err);
    memset(&v, 0, sizeof v); v.rows = 4; v.cols = 20; v.wrap = 1;
    CHECK(tv_scroll(&d, &v, -1) == 0 && v.line == 0, "cannot scroll above top");
    CHECK(tv_scroll(&d, &v, 1) == 1 && v.line == 1, "down one line");
    CHECK(tv_page(&d, &v, 1) == 1 && v.line == 4, "page down = rows-1");
    CHECK(tv_page(&d, &v, 1) == 1 && v.line == 6, "page clamps at max_top (10-4)");
    CHECK(tv_scroll(&d, &v, 1) == 0 && v.line == 6, "no scroll past last page");
    memset(&c, 0, sizeof c);
    CHECK(tv_visible(&d, &v, collect_row, &c, &last) == 4 && last == 9 && !strcmp(c.rows[3], "l10"), "last page rows");
    tv_home(&v);
    CHECK(v.line == 0, "home");
    tv_end(&d, &v);
    CHECK(v.line == 6 && v.sub == 0, "end");
    CHECK(tv_page(&d, &v, -1) == 1 && v.line == 3, "page up");
    tv_free(&d);

    /* wrapping: one 25-col line among short lines, 10 cols */
    const char *w = "short\n0123456789ABCDEFGHIJabcde\nend\n";
    tv_load_mem(&d, w, strlen(w), 4096, 0, err, sizeof err);
    memset(&v, 0, sizeof v); v.rows = 2; v.cols = 10; v.wrap = 1;
    CHECK(tv_line_rows(&d, &v, 1) == 3, "25 cols wrap to 3 rows of 10");
    memset(&c, 0, sizeof c);
    v.line = 1; v.sub = 1;
    tv_visible(&d, &v, collect_row, &c, &last);
    CHECK(c.n == 2 && !strcmp(c.rows[0], "ABCDEFGHIJ") && !strcmp(c.rows[1], "abcde") && !c.first[0], "mid-line wrapped rows");
    tv_scroll(&d, &v, 1);
    CHECK(v.line == 1 && v.sub == 2, "scroll inside wrapped line");
    CHECK(tv_scroll(&d, &v, 1) == 0 && v.line == 1 && v.sub == 2, "max_top (1,2): 5 visual rows, 2 visible");
    tv_set_wrap(&d, &v, 0);
    CHECK(v.sub == 0 && tv_line_rows(&d, &v, 1) == 1, "wrap off: one row per line");
    v.line = 1;
    memset(&c, 0, sizeof c);
    tv_visible(&d, &v, collect_row, &c, &last);
    CHECK(!strcmp(c.rows[0], "0123456789") && c.clipped[0] && !c.clipped[1], "no-wrap clipping flag");
    tv_free(&d);

    /* tab straddling a wrap boundary keeps column accounting consistent */
    tv_load_mem(&d, "abcdefg\tX", 9, 4096, 0, err, sizeof err);
    memset(&v, 0, sizeof v); v.rows = 3; v.cols = 4; v.wrap = 1;
    CHECK(d.cols[0] == 9 && tv_line_rows(&d, &v, 0) == 3, "tab cols 9 -> 3 rows of 4");
    memset(&c, 0, sizeof c);
    tv_visible(&d, &v, collect_row, &c, &last);
    CHECK(c.n == 3 && !strcmp(c.rows[0], "abcd") && !strcmp(c.rows[1], "efg ") && !strcmp(c.rows[2], "X"), "tab render rows");
    tv_free(&d);

    /* file loading: regular, directory, missing, truncation with real file */
    char tmpl[512];
    const char *tmpdir = getenv("TMPDIR");
    snprintf(tmpl, sizeof tmpl, "%s/textview-selftest-XXXXXX", tmpdir && *tmpdir ? tmpdir : "/tmp");
    int fd = mkstemp(tmpl);
    CHECK(fd >= 0, "mkstemp");
    if (fd >= 0) {
        char big[5000];
        for (size_t i = 0; i < sizeof big; i++) big[i] = (i % 50 == 49) ? '\n' : (char)('a' + i % 26);
        CHECK(write(fd, big, sizeof big) == (ssize_t)sizeof big, "write temp");
        close(fd);
        CHECK(tv_load_path(&d, tmpl, 4096, 0, err, sizeof err) == 0 && d.truncated && d.len == 4096
              && d.file_size == 5000 && d.nlines == 82, "file truncated at cap, 81 full lines + partial");
        tv_free(&d);
        CHECK(tv_load_path(&d, tmpl, TV_DEFAULT_CAP, 0, err, sizeof err) == 0 && !d.truncated && d.nlines == 100,
              "file under cap");
        tv_free(&d);
        unlink(tmpl);
    }
    CHECK(tv_load_path(&d, "/", TV_DEFAULT_CAP, 0, err, sizeof err) != 0 && strstr(err, "directory"), "directory rejected");
    tv_free(&d);
    CHECK(tv_load_path(&d, "/nonexistent/textview", TV_DEFAULT_CAP, 0, err, sizeof err) != 0, "missing file rejected");
    tv_free(&d);
    CHECK(tv_load_path(&d, "/dev/null", TV_DEFAULT_CAP, 0, err, sizeof err) != 0 && strstr(err, "regular"),
          "device rejected");
    tv_free(&d);

    /* app layer: keys and offscreen rendering */
    static struct app a;
    memset(&a, 0, sizeof a);
    char doc[4000];
    size_t n = 0;
    for (int i = 1; i <= 200 && n + 32 < sizeof doc; i++) n += (size_t)snprintf(doc + n, sizeof doc - n, "line %d\tvalue %d\n", i, i * i);
    tv_load_mem(&a.doc, doc, n, 4096, 0, err, sizeof err);
    a.name = "selftest.txt"; a.scale = 1; a.view.wrap = 1;
    static uint32_t px[640 * 360];
    struct auwl_fb fb = { px, 640, 360, 640 };
    app_layout(&a, 640, 360);
    CHECK(a.view.rows > 10 && a.view.cols > 40, "layout rows/cols");
    app_render(&a, &fb);
    uint64_t h0 = fnv(px, 640 * 360);
    CHECK(px[2 * 640 + 2] == AUWL_C_PANEL, "title bar colour");
    CHECK(px[(360 - 2) * 640 + 2] == AUWL_C_PANEL, "footer colour");
    CHECK(app_key(&a, K_DOWN, 1) == 1 && a.view.line == 1, "Down key scrolls");
    CHECK(app_key(&a, K_DOWN, 0) == 0, "release ignored");
    app_render(&a, &fb);
    uint64_t h1 = fnv(px, 640 * 360);
    CHECK(h1 != h0, "Down changes pixels");
    CHECK(app_key(&a, K_UP, 1) == 1 && a.view.line == 0, "Up key");
    app_render(&a, &fb);
    CHECK(fnv(px, 640 * 360) == h0, "Up restores identical pixels");
    CHECK(app_key(&a, K_RIGHT, 1) == 1 && a.view.line == (uint32_t)a.view.rows - 1, "Right pages");
    CHECK(app_key(&a, K_PGDN, 1) == 1, "PageDown pages");
    CHECK(app_key(&a, K_LEFT, 1) == 1 && app_key(&a, K_PGUP, 1) == 1 && a.view.line == 0, "Left/PageUp page back");
    CHECK(app_key(&a, K_ENTER, 1) == 1 && a.view.wrap == 0, "Enter toggles wrap off");
    CHECK(app_key(&a, K_KPENTER, 1) == 1 && a.view.wrap == 1, "KP Enter toggles wrap on");
    CHECK(app_key(&a, 30, 1) == 0 && !a.quit, "unmapped key ignored");
    CHECK(app_key(&a, K_BACK, 1) == 0 && a.quit, "Back quits");
    a.quit = 0; app_key(&a, K_EXIT, 1); CHECK(a.quit, "Exit(174) quits");
    a.quit = 0; app_key(&a, K_ESC, 1); CHECK(a.quit, "Esc quits");
    tv_free(&a.doc);

    /* drawing helpers clip at every edge */
    for (size_t i = 0; i < 640 * 360; i++) px[i] = 0;
    struct auwl_fb small = { px + 640 * 100 + 100, 50, 20, 640 };
    auwl_fill(&small, -10, -10, 1000, 1000, 0xFFFFFFFFu);
    int outside = 0, inside = 0;
    for (int y = 0; y < 360; y++) for (int x = 0; x < 640; x++) {
        int in = x >= 100 && x < 150 && y >= 100 && y < 120;
        if (px[y * 640 + x]) { if (in) inside++; else outside++; }
    }
    CHECK(inside == 50 * 20 && outside == 0, "fill clipped to sub-framebuffer");
    for (size_t i = 0; i < 640 * 360; i++) px[i] = 0;
    auwl_text(&small, -12, -3, 2, "WWWWWWWWWW", 0xFFFFFFFFu);
    auwl_text(&small, 45, 15, 3, "M", 0xFFFFFFFFu);
    auwl_text(&small, 0x7ffffff0, 0x7ffffff0, 4, "X", 0xFFFFFFFFu);
    outside = 0;
    for (int y = 0; y < 360; y++) for (int x = 0; x < 640; x++)
        if (px[y * 640 + x] && !(x >= 100 && x < 150 && y >= 100 && y < 120)) outside++;
    CHECK(outside == 0, "text clipped to sub-framebuffer");

    printf("SELFTEST pass=%d fail=%d\n", st_pass, st_fail);
    return st_fail ? 1 : 0;
}

/* ------------------------------------------------------------------ main */

static void usage(FILE *f)
{
    fprintf(f,
"textview " TEXTVIEW_VERSION " (auwl " AUWL_VERSION ") - AU8000 read-only text viewer\n"
"\n"
"Usage: textview [options] FILE\n"
"       textview --selftest | --help | --version\n"
"\n"
"Keys (Linux input codes): Up(103)/Down(108) scroll one row; Left(105)/Right(106)\n"
"and PageUp(104)/PageDown(109) scroll one page minus one row; Enter(28/96)\n"
"toggles line wrap (on by default; when off, long lines are clipped and marked);\n"
"Back(158), Exit(174), Esc(1), and as in the AU8000 launcher Home(102),\n"
"HomePage(172), Power(116) exit. No on-screen keyboard; nothing is written.\n"
"\n"
"Options:\n"
"  --path SOCKET      Wayland socket (default $WAYLAND_DISPLAY, else\n"
"                     $XDG_RUNTIME_DIR/wayland-0, else /run/wayland-0)\n"
"  --shell auto|xdg|legacy   shell protocol (auto prefers xdg_wm_base)\n"
"  --windowed         do not request fullscreen\n"
"  --size WxH         fixed buffer size (default 1920x1080; never resized)\n"
"  --scale N          glyph scale 1..8 (default height/360, 3 at 1080p)\n"
"  --max-bytes N      bytes loaded, %u..%u (default %u); larger files are\n"
"                     truncated with a notice; binary files are not shown\n"
"  --max-seconds N    safety stop after N seconds, 1..3600 (default 300)\n"
"  --no-tizen-policy  never bind tizen_policy (default: use it when v7+)\n"
"  --render-ppm OUT   no display: render one frame to a PPM file and exit\n"
"  --keys LIST        with --render-ppm: comma-separated key codes applied first\n"
"\n"
"Limits: at most %u lines are indexed; only regular files are opened.\n"
"Exit status: 0 Back/close/signal/safety stop; 1 protocol error; 2 usage or\n"
"file error; 3 cannot connect; 4 missing Wayland global; 5 setup; 6 no\n"
"configure; 7 shared memory; 8 compositor closed the connection; 9 send failed.\n",
        TV_MIN_CAP, TV_MAX_CAP, TV_DEFAULT_CAP, TV_MAX_LINES);
}

static int parse_int(const char *s, long lo, long hi, long *out)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || end == s || *end || v < lo || v > hi) return -1;
    *out = v;
    return 0;
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s && s[1] ? s + 1 : p;
}

static int write_ppm(const char *path, const struct auwl_fb *fb)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", fb->width, fb->height);
    for (int y = 0; y < fb->height; y++)
        for (int x = 0; x < fb->width; x++) {
            uint32_t p = fb->px[(size_t)y * fb->stride + x];
            unsigned char rgb[3] = { (unsigned char)(p >> 16), (unsigned char)(p >> 8), (unsigned char)p };
            fwrite(rgb, 1, 3, f);
        }
    return fclose(f);
}

int main(int argc, char **argv)
{
    static struct app a;
    struct auwl_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.width = 1920; cfg.height = 1080;
    cfg.title = "Text Viewer"; cfg.app_id = "au8000.textview";
    cfg.shell = AUWL_SHELL_AUTO; cfg.use_tizen_policy = 1; cfg.max_seconds = 300;
    const char *file = NULL, *ppm = NULL, *keys = NULL;
    long cap = TV_DEFAULT_CAP, scale = 0, v;

    for (int i = 1; i < argc; i++) {
        const char *o = argv[i];
        int more = i + 1 < argc;
        if (!strcmp(o, "--help") || !strcmp(o, "-h")) { usage(stdout); return 0; }
        else if (!strcmp(o, "--version")) { printf("textview %s auwl %s\n", TEXTVIEW_VERSION, AUWL_VERSION); return 0; }
        else if (!strcmp(o, "--selftest")) return selftest();
        else if (!strcmp(o, "--path") && more) cfg.socket_path = argv[++i];
        else if (!strcmp(o, "--shell") && more) {
            const char *s = argv[++i];
            if (!strcmp(s, "auto")) cfg.shell = AUWL_SHELL_AUTO;
            else if (!strcmp(s, "xdg")) cfg.shell = AUWL_SHELL_XDG;
            else if (!strcmp(s, "legacy")) cfg.shell = AUWL_SHELL_LEGACY;
            else { fprintf(stderr, "textview: --shell must be auto, xdg or legacy\n"); return 2; }
        }
        else if (!strcmp(o, "--windowed")) cfg.windowed = 1;
        else if (!strcmp(o, "--no-tizen-policy")) cfg.use_tizen_policy = 0;
        else if (!strcmp(o, "--size") && more) {
            int w = 0, h = 0; char tail;
            if (sscanf(argv[++i], "%dx%d%c", &w, &h, &tail) != 2 || w < 64 || h < 64 || w > AUWL_MAX_DIM || h > AUWL_MAX_DIM) {
                fprintf(stderr, "textview: --size must be WxH within 64..%d\n", AUWL_MAX_DIM); return 2;
            }
            cfg.width = w; cfg.height = h;
        }
        else if (!strcmp(o, "--scale") && more) {
            if (parse_int(argv[++i], 1, 8, &scale)) { fprintf(stderr, "textview: --scale must be 1..8\n"); return 2; }
        }
        else if (!strcmp(o, "--max-bytes") && more) {
            if (parse_int(argv[++i], TV_MIN_CAP, TV_MAX_CAP, &cap)) {
                fprintf(stderr, "textview: --max-bytes must be %u..%u\n", TV_MIN_CAP, TV_MAX_CAP); return 2;
            }
        }
        else if (!strcmp(o, "--max-seconds") && more) {
            if (parse_int(argv[++i], 1, 3600, &v)) { fprintf(stderr, "textview: --max-seconds must be 1..3600\n"); return 2; }
            cfg.max_seconds = (int)v;
        }
        else if (!strcmp(o, "--render-ppm") && more) ppm = argv[++i];
        else if (!strcmp(o, "--keys") && more) keys = argv[++i];
        else if (o[0] == '-' && o[1]) { fprintf(stderr, "textview: unknown or incomplete option %s (see --help)\n", o); return 2; }
        else if (!file) file = o;
        else { fprintf(stderr, "textview: only one FILE may be given\n"); return 2; }
    }
    if (!file) { usage(stderr); return 2; }

    char err[512];
    if (tv_load_path(&a.doc, file, (size_t)cap, TV_MAX_LINES, err, sizeof err)) {
        fprintf(stderr, "textview: %s\n", err);
        tv_free(&a.doc);
        return 2;
    }
    a.name = base_name(file);
    a.scale = scale ? (int)scale : (cfg.height / 360 > 0 ? cfg.height / 360 : 1);
    a.view.wrap = 1;
    app_layout(&a, cfg.width, cfg.height);
    if (a.view.rows < 1 || a.view.cols < 1) { fprintf(stderr, "textview: --scale too large for --size\n"); tv_free(&a.doc); return 2; }
    printf("TEXTVIEW file=%s bytes=%zu size_on_disk=%lld lines=%u truncated=%d lines_truncated=%d binary=%d view=%dx%d\n",
           a.name, a.doc.len, a.doc.file_size, (unsigned)a.doc.nlines, a.doc.truncated, a.doc.lines_truncated,
           a.doc.binary, a.view.cols, a.view.rows);

    if (ppm) {
        if (keys) {
            const char *p = keys;
            while (*p) {
                char *end;
                long k = strtol(p, &end, 10);
                if (end == p || k < 0 || k > 0xffff) { fprintf(stderr, "textview: bad --keys list\n"); tv_free(&a.doc); return 2; }
                app_key(&a, (uint32_t)k, 1);
                p = *end == ',' ? end + 1 : end;
                if (*end && *end != ',') { fprintf(stderr, "textview: bad --keys list\n"); tv_free(&a.doc); return 2; }
            }
        }
        size_t npx = (size_t)cfg.width * (size_t)cfg.height;
        uint32_t *px = calloc(npx, sizeof *px);
        if (!px) { tv_free(&a.doc); return 2; }
        struct auwl_fb fb = { px, cfg.width, cfg.height, cfg.width };
        app_render(&a, &fb);
        int rc = write_ppm(ppm, &fb);
        printf("RENDERED %s top=%u wrap=%d\n", ppm, (unsigned)a.view.line + 1, a.view.wrap);
        free(px);
        tv_free(&a.doc);
        return rc ? 2 : 0;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    cfg.stop_flag = &stop_flag;
    cfg.user = &a;
    cfg.draw = cb_draw;
    cfg.key = cb_key;

    int st = auwl_init(&wl, &cfg);
    if (st == AUWL_OK) {
        printf("WAYLAND_BACKEND=%s keyboard=%s buffers=%d size=%dx%d policy=%s\n",
               wl.using_xdg ? "xdg-shell" : "wl_shell", wl.has_keyboard ? "yes" : "no", AUWL_BUFFERS,
               cfg.width, cfg.height, wl.id_policy ? "yes" : "no");
        fflush(stdout);
        st = auwl_run(&wl);
    }
    printf("RESULT status=%s stop=%s frames=%u releases=%u configures=%u pings=%u keys=%u top=%u wrap=%d%s%s\n",
           auwl_status_name(st), auwl_stop_name(wl.stop_reason), wl.frames, wl.releases, wl.configures, wl.pings,
           wl.keys, (unsigned)a.view.line + 1, a.view.wrap, st ? " error=" : "", st ? wl.error : "");
    auwl_destroy(&wl);
    tv_free(&a.doc);
    return st;
}
