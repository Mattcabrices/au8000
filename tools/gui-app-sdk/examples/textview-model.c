/* textview-model.c — see textview-model.h. Part of the AU8000 GUI SDK example. */
#define _GNU_SOURCE
#include "textview-model.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TV_MAX_VIEW 1024

struct walk {
    const unsigned char *s;
    size_t n, i;
    uint32_t col, pend;
};

/* Next display cell of a line, or -1 at its end. Single source of truth for
 * both column counting and rendering. */
static int walk_next(struct walk *w)
{
    if (w->pend) { w->pend--; w->col++; return ' '; }
    while (w->i < w->n) {
        unsigned char c = w->s[w->i++];
        if (c >= 0x80 && c < 0xC0) continue;           /* UTF-8 continuation: no cell */
        if (c == '\t') {
            uint32_t to = (w->col / 8u + 1u) * 8u;
            w->pend = to - w->col - 1u;
            w->col++;
            return ' ';
        }
        w->col++;
        if (c >= 0xC0) return '?';
        if (c < 32 || c == 127) return '.';
        return c;
    }
    return -1;
}

uint32_t tv_cols(const char *s, size_t n)
{
    struct walk w = { (const unsigned char *)s, n, 0, 0, 0 };
    while (walk_next(&w) >= 0) {}
    return w.col;
}

static void set_err(char *err, size_t errlen, const char *fmt, const char *a, const char *b)
{
    if (err && errlen) snprintf(err, errlen, fmt, a, b);
}

static int is_binary(const unsigned char *p, size_t n)
{
    size_t sample = n < TV_SNIFF ? n : TV_SNIFF, bad = 0;
    for (size_t i = 0; i < sample; i++) {
        unsigned char c = p[i];
        if (c == 0) return 1;
        if ((c < 32 && c != 9 && c != 10 && c != 13 && c != 12 && c != 11 && c != 8 && c != 27) || c == 127)
            bad++;
    }
    return sample && bad * 10 > sample;
}

/* Takes ownership of data (malloc'd, len bytes). */
static int index_doc(struct tv_doc *d, char *data, size_t len, uint32_t max_lines, char *err, size_t errlen)
{
    d->data = data;
    d->len = len;
    d->binary = is_binary((const unsigned char *)data, len);
    if (d->binary || !len) return 0;
    if (!max_lines || max_lines > TV_MAX_LINES) max_lines = TV_MAX_LINES;
    uint32_t count = 0;
    for (size_t i = 0; i < len && count < max_lines; i++) if (data[i] == '\n') count++;
    if (count < max_lines && data[len - 1] != '\n') count++;  /* unterminated last line */
    d->off = malloc(sizeof(uint32_t) * count);
    d->blen = malloc(sizeof(uint32_t) * count);
    d->cols = malloc(sizeof(uint32_t) * count);
    if (!d->off || !d->blen || !d->cols) { set_err(err, errlen, "%s%s", "out of memory", ""); return -1; }
    size_t start = 0;
    uint32_t k = 0;
    while (k < count && start < len) {
        const char *nl = memchr(data + start, '\n', len - start);
        size_t end = nl ? (size_t)(nl - data) : len;
        size_t bl = end - start;
        if (bl && data[start + bl - 1] == '\r') bl--;
        d->off[k] = (uint32_t)start;
        d->blen[k] = (uint32_t)bl;
        d->cols[k] = tv_cols(data + start, bl);
        k++;
        start = end + 1;
    }
    d->nlines = k;
    d->lines_truncated = start < len;
    return 0;
}

int tv_load_mem(struct tv_doc *d, const char *buf, size_t n, size_t cap, uint32_t max_lines, char *err, size_t errlen)
{
    memset(d, 0, sizeof *d);
    d->file_size = -1;
    if (cap < TV_MIN_CAP || cap > TV_MAX_CAP) { set_err(err, errlen, "%s%s", "byte cap out of range", ""); return -1; }
    size_t keep = n < cap ? n : cap;
    char *data = malloc(keep ? keep : 1);
    if (!data) { set_err(err, errlen, "%s%s", "out of memory", ""); return -1; }
    if (keep) memcpy(data, buf, keep);
    d->truncated = n > cap;
    return index_doc(d, data, keep, max_lines, err, errlen);
}

int tv_load_path(struct tv_doc *d, const char *path, size_t cap, uint32_t max_lines, char *err, size_t errlen)
{
    memset(d, 0, sizeof *d);
    d->file_size = -1;
    if (cap < TV_MIN_CAP || cap > TV_MAX_CAP) { set_err(err, errlen, "%s%s", "byte cap out of range", ""); return -1; }
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) { set_err(err, errlen, "%s: %s", path, strerror(errno)); return -1; }
    struct stat st;
    if (fstat(fd, &st) < 0) { set_err(err, errlen, "%s: %s", path, strerror(errno)); close(fd); return -1; }
    if (!S_ISREG(st.st_mode)) {
        set_err(err, errlen, "%s: %s", path, S_ISDIR(st.st_mode) ? "is a directory" : "not a regular file");
        close(fd);
        return -1;
    }
    d->file_size = (long long)st.st_size;
    char *data = malloc(cap + 1);
    if (!data) { set_err(err, errlen, "%s%s", "out of memory", ""); close(fd); return -1; }
    size_t have = 0;
    while (have < cap + 1) {                 /* read at most cap+1 bytes: never the whole file */
        ssize_t r = read(fd, data + have, cap + 1 - have);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { set_err(err, errlen, "%s: %s", path, strerror(errno)); free(data); close(fd); return -1; }
        if (r == 0) break;
        have += (size_t)r;
    }
    close(fd);
    d->truncated = have > cap;
    if (have > cap) have = cap;
    return index_doc(d, data, have, max_lines, err, errlen);
}

void tv_free(struct tv_doc *d)
{
    free(d->data);
    free(d->off);
    free(d->blen);
    free(d->cols);
    memset(d, 0, sizeof *d);
}

uint32_t tv_line_rows(const struct tv_doc *d, const struct tv_view *v, uint32_t line)
{
    if (!v->wrap || line >= d->nlines || v->cols < 1) return 1;
    uint32_t c = d->cols[line];
    return c ? (c + (uint32_t)v->cols - 1u) / (uint32_t)v->cols : 1u;
}

void tv_max_top(const struct tv_doc *d, const struct tv_view *v, uint32_t *line, uint32_t *sub)
{
    *line = 0; *sub = 0;
    if (!d->nlines) return;
    uint32_t l = d->nlines - 1, s = tv_line_rows(d, v, l) - 1u;
    for (int k = 1; k < v->rows; k++) {      /* back up rows-1 visual rows from the last one */
        if (s) s--;
        else if (l) { l--; s = tv_line_rows(d, v, l) - 1u; }
        else break;
    }
    *line = l; *sub = s;
}

static int before(uint32_t l1, uint32_t s1, uint32_t l2, uint32_t s2)
{
    return l1 < l2 || (l1 == l2 && s1 < s2);
}

void tv_clamp(const struct tv_doc *d, struct tv_view *v)
{
    if (v->rows < 1) v->rows = 1;
    if (v->cols < 1) v->cols = 1;
    if (v->rows > TV_MAX_VIEW) v->rows = TV_MAX_VIEW;
    if (v->cols > TV_MAX_VIEW) v->cols = TV_MAX_VIEW;
    if (v->line >= d->nlines) { v->line = d->nlines ? d->nlines - 1 : 0; v->sub = 0; }
    uint32_t r = tv_line_rows(d, v, v->line);
    if (v->sub >= r) v->sub = r - 1;
    uint32_t ml, ms;
    tv_max_top(d, v, &ml, &ms);
    if (before(ml, ms, v->line, v->sub)) { v->line = ml; v->sub = ms; }
}

int tv_scroll(const struct tv_doc *d, struct tv_view *v, int delta)
{
    tv_clamp(d, v);
    uint32_t l0 = v->line, s0 = v->sub, ml, ms;
    tv_max_top(d, v, &ml, &ms);
    for (; delta > 0 && before(v->line, v->sub, ml, ms); delta--) {
        if (v->sub + 1 < tv_line_rows(d, v, v->line)) v->sub++;
        else { v->line++; v->sub = 0; }
    }
    for (; delta < 0 && (v->line || v->sub); delta++) {
        if (v->sub) v->sub--;
        else { v->line--; v->sub = tv_line_rows(d, v, v->line) - 1u; }
    }
    return l0 != v->line || s0 != v->sub;
}

int tv_page(const struct tv_doc *d, struct tv_view *v, int dir)
{
    int step = v->rows > 1 ? v->rows - 1 : 1;   /* keep one row of context */
    return tv_scroll(d, v, dir < 0 ? -step : step);
}

void tv_set_wrap(const struct tv_doc *d, struct tv_view *v, int wrap)
{
    v->wrap = wrap ? 1 : 0;
    v->sub = 0;                                  /* keep the top line, restart at its first row */
    tv_clamp(d, v);
}

void tv_home(struct tv_view *v) { v->line = 0; v->sub = 0; }

void tv_end(const struct tv_doc *d, struct tv_view *v)
{
    tv_max_top(d, v, &v->line, &v->sub);
}

int tv_visible(const struct tv_doc *d, const struct tv_view *v0, tv_row_fn row, void *ctx, uint32_t *last_line)
{
    struct tv_view v = *v0;
    tv_clamp(d, &v);
    char buf[TV_MAX_VIEW];
    int r = 0;
    uint32_t line = v.line, sub = v.sub;
    if (last_line) *last_line = line;
    while (r < v.rows && line < d->nlines) {
        struct walk w = { (const unsigned char *)d->data + d->off[line], d->blen[line], 0, 0, 0 };
        uint32_t rows = tv_line_rows(d, &v, line);
        /* Skip to the first wrapped row shown (only the top line can start mid-line). */
        for (uint64_t skip = (uint64_t)sub * (uint64_t)v.cols; skip; skip--) if (walk_next(&w) < 0) break;
        for (; sub < rows && r < v.rows; sub++, r++) {
            int len = 0, c = 0;
            while (len < v.cols && (c = walk_next(&w)) >= 0) buf[len++] = (char)c;
            int clipped = !v.wrap && len == v.cols && d->cols[line] > (uint32_t)v.cols;
            row(ctx, r, buf, len, line, sub == 0, clipped);
        }
        if (last_line) *last_line = line;
        line++;
        sub = 0;
    }
    return r;
}
