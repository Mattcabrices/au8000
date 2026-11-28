/* claude-core.c — see claude-core.h. */
#define _GNU_SOURCE
#include "claude-core.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ key */

void cc_wipe(void *p, size_t n)
{
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

const char *cc_key_status_name(int s)
{
    static const char *names[] = {"ok", "missing", "not-regular", "owner", "mode", "dir-mode", "size", "chars", "io"};
    return s >= 0 && s <= CC_KEY_IO ? names[s] : "unknown";
}

static int key_char_ok(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

int cc_key_load(const char *path, char *key, size_t cap, size_t *len, char *why, size_t whycap)
{
    unsigned char raw[CC_KEY_MAX + 64];
    struct stat st;
    int fd = -1, rc = CC_KEY_IO;
    size_t used = 0;
    if (len) *len = 0;
    if (cap) key[0] = 0;
    snprintf(why, whycap, "unreadable");
    if (!path || path[0] != '/' || cap < 2) { snprintf(why, whycap, "key path must be absolute"); return CC_KEY_MISSING; }

    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash == dir) slash[1] = 0; else *slash = 0;

    fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) {
        if (errno == ENOENT) { snprintf(why, whycap, "no key file at %s", path); return CC_KEY_MISSING; }
        if (errno == ELOOP) { snprintf(why, whycap, "%s is a symbolic link; use a regular file", path); return CC_KEY_NOT_REGULAR; }
        snprintf(why, whycap, "cannot open %s: %s", path, strerror(errno));
        return errno == EACCES ? CC_KEY_MODE : CC_KEY_IO;
    }
    if (fstat(fd, &st)) { snprintf(why, whycap, "cannot stat key file"); goto out; }
    if (!S_ISREG(st.st_mode)) { snprintf(why, whycap, "%s is not a regular file", path); rc = CC_KEY_NOT_REGULAR; goto out; }
    if (st.st_uid != geteuid()) {
        snprintf(why, whycap, "key file owner uid %u is not this app's uid %u", (unsigned)st.st_uid, (unsigned)geteuid());
        rc = CC_KEY_OWNER; goto out;
    }
    if (st.st_mode & 077) {
        snprintf(why, whycap, "key file mode %03o is too open; run chmod 600", (unsigned)(st.st_mode & 0777));
        rc = CC_KEY_MODE; goto out;
    }
    struct stat ds;
    if (stat(dir, &ds) || !S_ISDIR(ds.st_mode) || (ds.st_mode & 022)) {
        snprintf(why, whycap, "key directory %s must exist and not be group/other-writable", dir);
        rc = CC_KEY_DIR_MODE; goto out;
    }
    if (st.st_size < 1 || st.st_size > (off_t)(sizeof raw)) {
        snprintf(why, whycap, "key file size %lld is outside 1..%u bytes", (long long)st.st_size, (unsigned)sizeof raw);
        rc = CC_KEY_SIZE; goto out;
    }
    while (used < sizeof raw) {
        ssize_t got = read(fd, raw + used, sizeof raw - used);
        if (got > 0) used += (size_t)got;
        else if (!got) break;
        else if (errno != EINTR) { snprintf(why, whycap, "read failed"); goto out; }
    }
    while (used && (raw[used - 1] == '\n' || raw[used - 1] == '\r' || raw[used - 1] == ' ' || raw[used - 1] == '\t')) used--;
    if (!used || used > CC_KEY_MAX || used >= cap) {
        snprintf(why, whycap, "key length must be 1..%u characters", (unsigned)CC_KEY_MAX);
        rc = CC_KEY_SIZE; goto out;
    }
    for (size_t i = 0; i < used; i++)
        if (!key_char_ok(raw[i])) {
            snprintf(why, whycap, "key file has an unexpected character at offset %zu (only A-Z a-z 0-9 - _ allowed)", i);
            rc = CC_KEY_CHARS; goto out;
        }
    memcpy(key, raw, used);
    key[used] = 0;
    if (len) *len = used;
    snprintf(why, whycap, "key loaded (%zu characters)", used);
    rc = CC_KEY_OK;
out:
    cc_wipe(raw, sizeof raw);
    if (fd >= 0) close(fd);
    return rc;
}

/* --------------------------------------------------------- conversation */

static size_t turn_bytes(const struct cc_turn *t)
{
    return t->len + (t->shown ? strlen(t->shown) : 0);
}

int cc_convo_add(struct cc_convo *c, int role, const char *data, size_t len, const char *shown)
{
    if (role != CC_ROLE_USER && role != CC_ROLE_ASSISTANT) return -3;
    int expect = c->n % 2 == 0 ? CC_ROLE_USER : CC_ROLE_ASSISTANT;
    if (role != expect) return -3;
    size_t sl = shown ? strlen(shown) : 0;
    if (c->n >= CC_CONVO_MAX_TURNS || c->bytes + len + sl > CC_CONVO_MAX_BYTES) return -1;
    struct cc_turn *t = &c->t[c->n];
    t->data = malloc(len + 1);
    t->shown = shown ? strdup(shown) : NULL;
    if (!t->data || (shown && !t->shown)) { free(t->data); free(t->shown); t->data = t->shown = NULL; return -2; }
    memcpy(t->data, data, len);
    t->data[len] = 0;
    t->len = len;
    t->role = role;
    c->bytes += turn_bytes(t);
    c->n++;
    return 0;
}

void cc_convo_pop(struct cc_convo *c)
{
    if (!c->n) return;
    struct cc_turn *t = &c->t[--c->n];
    c->bytes -= turn_bytes(t);
    free(t->data); free(t->shown);
    memset(t, 0, sizeof *t);
}

void cc_convo_clear(struct cc_convo *c)
{
    while (c->n) cc_convo_pop(c);
    c->bytes = 0;
}

/* --------------------------------------------------------------- editor */

void cc_input_clear(struct cc_input *in) { in->len = in->cur = 0; in->buf[0] = 0; }

int cc_input_insert(struct cc_input *in, char c)
{
    if ((unsigned char)c < 32 || (unsigned char)c > 126 || in->len >= CC_INPUT_MAX) return 0;
    memmove(in->buf + in->cur + 1, in->buf + in->cur, (size_t)(in->len - in->cur + 1));
    in->buf[in->cur++] = c;
    in->len++;
    return 1;
}

void cc_input_backspace(struct cc_input *in)
{
    if (!in->cur) return;
    memmove(in->buf + in->cur - 1, in->buf + in->cur, (size_t)(in->len - in->cur + 1));
    in->cur--; in->len--;
}

void cc_input_delete(struct cc_input *in)
{
    if (in->cur >= in->len) return;
    memmove(in->buf + in->cur, in->buf + in->cur + 1, (size_t)(in->len - in->cur));
    in->len--;
}

void cc_input_move(struct cc_input *in, int d)
{
    long p = (long)in->cur + d;
    in->cur = p < 0 ? 0 : p > in->len ? in->len : (int)p;
}

void cc_input_set(struct cc_input *in, const char *text)
{
    cc_input_clear(in);
    for (; text && *text; text++) cc_input_insert(in, *text == '\n' || *text == '\t' ? ' ' : *text);
}

int cc_input_blank(const struct cc_input *in)
{
    for (int i = 0; i < in->len; i++) if (in->buf[i] != ' ') return 0;
    return 1;
}

/* ------------------------------------------------------------- ascii/wrap */

static int put(char *out, size_t cap, size_t *o, const char *s)
{
    size_t n = strlen(s);
    if (*o + n >= cap) return 0;
    memcpy(out + *o, s, n);
    *o += n;
    return 1;
}

size_t cc_ascii(const char *in, size_t n, char *out, size_t cap)
{
    size_t i = 0, o = 0;
    if (!cap) return 0;
    while (i < n && o + 1 < cap) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x80) {
            i++;
            if (c == '\n') out[o++] = '\n';
            else if (c == '\t') { if (!put(out, cap, &o, "    ")) break; }
            else if (c >= 32 && c < 127) out[o++] = (char)c;
            continue;
        }
        unsigned cp = 0; int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
        if (extra < 0 || c >= 0xF8) { i++; out[o++] = '?'; continue; }
        cp = c & (0x3F >> extra);
        int bad = 0;
        for (int k = 1; k <= extra; k++) {
            if (i + (size_t)k >= n) { bad = 1; break; }
            unsigned char cc = (unsigned char)in[i + (size_t)k];
            if ((cc & 0xC0) != 0x80) { bad = 1; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (bad) {
            /* Skip the lead byte and the continuation bytes that followed it. */
            i++;
            while (i < n && ((unsigned char)in[i] & 0xC0) == 0x80) i++;
            out[o++] = '?';
            continue;
        }
        i += (size_t)extra + 1;
        const char *s = "?";
        switch (cp) {
            case 0x2018: case 0x2019: case 0x201A: case 0x2032: s = "'"; break;
            case 0x201C: case 0x201D: case 0x201E: case 0x2033: s = "\""; break;
            case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2212: s = "-"; break;
            case 0x2014: case 0x2015: s = "--"; break;
            case 0x2026: s = "..."; break;
            case 0x2022: case 0x25CF: case 0x25E6: case 0x2023: case 0x2043: s = "*"; break;
            case 0x00A0: case 0x2002: case 0x2003: case 0x2009: case 0x202F: s = " "; break;
            case 0x00D7: s = "x"; break;
            case 0x00F7: s = "/"; break;
            case 0x2192: s = "->"; break;
            case 0x2190: s = "<-"; break;
            case 0x2264: s = "<="; break;
            case 0x2265: s = ">="; break;
            case 0x2260: s = "!="; break;
            case 0x00B0: s = " deg"; break;
            case 0x00A9: s = "(c)"; break;
            case 0x00AE: s = "(R)"; break;
            case 0x2122: s = "(TM)"; break;
            case 0x20AC: s = "EUR"; break;
            case 0x00A3: s = "GBP"; break;
            case 0x200B: case 0xFEFF: s = ""; break;
            default:
                if (cp >= 0xC0 && cp <= 0x17F) {
                    /* Latin-1/Extended-A letters: strip the accent. */
                    static const char map[] =
                        "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty"
                        "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
                    static char one[2];
                    unsigned idx = cp - 0xC0;
                    one[0] = idx < sizeof map - 1 ? map[idx] : '?'; one[1] = 0;
                    s = one;
                }
        }
        if (!put(out, cap, &o, s)) break;
    }
    out[o] = 0;
    return o;
}

void cc_wrap(const char *text, int cols, void (*emit)(void *, const char *, int), void *u)
{
    if (cols < 1) cols = 1;
    const char *p = text;
    while (1) {
        const char *nl = strchr(p, '\n');
        size_t seg = nl ? (size_t)(nl - p) : strlen(p);
        if (!seg) emit(u, "", 0);
        while (seg) {
            if (seg <= (size_t)cols) { emit(u, p, (int)seg); p += seg; seg = 0; break; }
            int cut = cols;
            while (cut > 0 && p[cut] != ' ') cut--;
            int take = cut > 0 ? cut : cols;
            emit(u, p, take);
            p += take; seg -= (size_t)take;
            while (seg && *p == ' ') { p++; seg--; }
        }
        if (!nl) break;
        p = nl + 1;
    }
}

struct line_ctx { struct cc_lines *L; int kind; };

static int lines_push(struct cc_lines *L, int kind, const char *s, int n)
{
    if (L->n >= CC_LINES_MAX) { L->truncated = 1; return 0; }
    if (L->n >= L->cap) {
        int ncap = L->cap ? L->cap * 2 : 256;
        if (ncap > CC_LINES_MAX) ncap = CC_LINES_MAX;
        void *ns = realloc(L->s, (size_t)ncap * sizeof *L->s);
        if (!ns) { L->truncated = 1; return 0; }
        L->s = ns;
        void *nk = realloc(L->kind, (size_t)ncap);
        if (!nk) { L->truncated = 1; return 0; }
        L->kind = nk;
        L->cap = ncap;
    }
    if (n > CC_LINE_MAX) n = CC_LINE_MAX;
    memcpy(L->s[L->n], s, (size_t)n);
    L->s[L->n][n] = 0;
    L->kind[L->n++] = (unsigned char)kind;
    return 1;
}

static void lines_emit(void *u, const char *s, int n)
{
    struct line_ctx *x = u;
    lines_push(x->L, x->kind, s, n);
}

static void lines_add_text(struct cc_lines *L, int kind, const char *utf8, size_t n)
{
    size_t cap = n * 4 + 8;
    char *a = malloc(cap);
    if (!a) { lines_push(L, CC_LINE_NOTE, "[out of memory]", 15); return; }
    cc_ascii(utf8, n, a, cap);
    struct line_ctx x = { L, kind };
    cc_wrap(a, L->cols, lines_emit, &x);
    free(a);
}

int cc_lines_build(struct cc_lines *L, const struct cc_convo *c, int cols, const char *pending_note)
{
    L->n = 0; L->truncated = 0;
    L->cols = cols < 1 ? 1 : cols > CC_LINE_MAX ? CC_LINE_MAX : cols;
    for (int i = 0; i < c->n; i++) {
        const struct cc_turn *t = &c->t[i];
        if (i) lines_push(L, CC_LINE_TEXT, "", 0);
        if (t->role == CC_ROLE_USER) {
            lines_push(L, CC_LINE_USER_HDR, "YOU", 3);
            lines_add_text(L, CC_LINE_TEXT, t->data, t->len);
        } else {
            lines_push(L, CC_LINE_CLAUDE_HDR, "CLAUDE", 6);
            const char *s = t->shown ? t->shown : "";
            lines_add_text(L, CC_LINE_TEXT, s, strlen(s));
        }
    }
    if (pending_note && *pending_note) {
        if (L->n) lines_push(L, CC_LINE_TEXT, "", 0);
        lines_add_text(L, CC_LINE_NOTE, pending_note, strlen(pending_note));
    }
    return L->n;
}

void cc_lines_free(struct cc_lines *L)
{
    free(L->s); free(L->kind);
    memset(L, 0, sizeof *L);
}

/* ------------------------------------------------------------------ osk */

static const char *osk_rows[3][CC_OSK_CHAR_ROWS] = {
    {"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.?"},
    {"1234567890", "QWERTYUIOP", "ASDFGHJKL\"", "ZXCVBNM;:!"},
    {"!@#$%^&*()", "-_=+[]{}\\|", "/<>`~;:'\"?", "*#%&+=-.,!"},
};

char cc_osk_char(const struct cc_osk *k, int row, int col)
{
    if (row < 0 || row >= CC_OSK_CHAR_ROWS || col < 0 || col >= CC_OSK_COLS) return 0;
    int page = k->page < 0 || k->page > 2 ? 0 : k->page;
    return osk_rows[page][row][col];
}

const char *cc_osk_special_label(int index, int page)
{
    switch (index) {
        case CC_SK_SHIFT: return page == 1 ? "abc" : "ABC";
        case CC_SK_SYMBOLS: return page == 2 ? "abc" : "#+=";
        case CC_SK_SPACE: return "SPACE";
        case CC_SK_DEL: return "DEL";
        case CC_SK_SEND: return "SEND";
        case CC_SK_PRESET: return "IDEAS";
        case CC_SK_NEW: return "NEW CHAT";
    }
    return "";
}

void cc_osk_move(struct cc_osk *k, int drow, int dcol)
{
    if (drow) {
        int from = k->row, to = from + drow;
        if (to < 0) to = 0;
        if (to > CC_OSK_CHAR_ROWS) to = CC_OSK_CHAR_ROWS;
        if (from < CC_OSK_CHAR_ROWS && to == CC_OSK_CHAR_ROWS) k->col = k->col * CC_OSK_SPECIALS / CC_OSK_COLS;
        else if (from == CC_OSK_CHAR_ROWS && to < CC_OSK_CHAR_ROWS) {
            k->col = (k->col * CC_OSK_COLS + CC_OSK_COLS / 2) / CC_OSK_SPECIALS;
            if (k->col >= CC_OSK_COLS) k->col = CC_OSK_COLS - 1;
        }
        k->row = to;
    }
    if (dcol) {
        int width = k->row == CC_OSK_CHAR_ROWS ? CC_OSK_SPECIALS : CC_OSK_COLS;
        k->col = ((k->col + dcol) % width + width) % width;
    }
}

/* --------------------------------------------------------------- worker */

cc_exchange_fn cc_exchange = claude_net_exchange;

uint64_t cc_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

int cc_job_active(const struct cc_job *j) { return j->pid > 0; }

static int write_all(int fd, const void *p, size_t n)
{
    const unsigned char *b = p;
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w > 0) { b += w; n -= (size_t)w; }
        else if (w < 0 && errno == EINTR) continue;
        else return -1;
    }
    return 0;
}

static int put_u32(int fd, uint32_t v) { return write_all(fd, &v, 4); }
static int put_str(int fd, const char *s, size_t n)
{
    if (n > 0x7fffffff) return -1;
    return put_u32(fd, (uint32_t)n) || (n && write_all(fd, s, n));
}

static void child_run(int wfd, const struct cc_settings *s, const char *key, size_t keylen, const struct cc_convo *c)
{
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGHUP, SIG_DFL);
    /* Drop the Wayland socket and any other inherited descriptor. */
    for (int fd = 3; fd < 1024; fd++) if (fd != wfd) close(fd);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) { dup2(devnull, 0); if (devnull > 2) close(devnull); }
    static struct cc_net_turn turns[CC_CONVO_MAX_TURNS];
    for (int i = 0; i < c->n; i++) {
        turns[i].role = (uint8_t)c->t[i].role;
        turns[i].data = c->t[i].data;
        turns[i].len = c->t[i].len;
    }
    struct cc_net_request rq = {
        s->url, s->ca_file, key, keylen, s->model, s->system, s->effort, s->beta,
        s->max_tokens, turns, (size_t)c->n, s->max_response
    };
    struct cc_net_result res;
    memset(&res, 0, sizeof res);
    cc_exchange(&rq, &res);
    int bad = write_all(wfd, "CCR1", 4) || put_u32(wfd, (uint32_t)res.status) || put_u32(wfd, (uint32_t)res.http_status) ||
              put_u32(wfd, res.input_tokens) || put_u32(wfd, res.output_tokens) ||
              put_str(wfd, res.stop_reason, strnlen(res.stop_reason, sizeof res.stop_reason)) ||
              put_str(wfd, res.model, strnlen(res.model, sizeof res.model)) ||
              put_str(wfd, res.message, strnlen(res.message, sizeof res.message)) ||
              put_str(wfd, res.text ? res.text : "", res.text ? res.text_len : 0) ||
              put_str(wfd, res.content ? res.content : "", res.content ? res.content_len : 0);
    _exit(bad ? 3 : 0);
}

int cc_job_start(struct cc_job *j, const struct cc_settings *s, const char *key, size_t keylen,
                 const struct cc_convo *c, char *why, size_t whycap)
{
    if (j->pid > 0) { snprintf(why, whycap, "a request is already running"); return -1; }
    memset(j, 0, sizeof *j);
    j->fd = -1;
    j->cap = s->max_response * 2 + 4096;
    j->buf = malloc(j->cap);
    if (!j->buf) { snprintf(why, whycap, "out of memory"); return -1; }
    int p[2];
    if (pipe2(p, O_CLOEXEC)) { snprintf(why, whycap, "pipe: %s", strerror(errno)); free(j->buf); j->buf = NULL; return -1; }
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) {
        snprintf(why, whycap, "fork: %s", strerror(errno));
        close(p[0]); close(p[1]); free(j->buf); j->buf = NULL; return -1;
    }
    if (!pid) { close(p[0]); child_run(p[1], s, key, keylen, c); }
    close(p[1]);
    fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);
    j->pid = pid; j->fd = p[0];
    j->start_ms = cc_now_ms();
    j->deadline_ms = j->start_ms + (uint64_t)(s->timeout_s ? s->timeout_s : 120) * 1000u;
    return 0;
}

static void reply_init(struct cc_reply *r, int status, const char *msg)
{
    memset(r, 0, sizeof *r);
    r->status = status;
    snprintf(r->message, sizeof r->message, "%s", msg);
}

static void job_end(struct cc_job *j)
{
    if (j->pid > 0) {
        kill(j->pid, SIGKILL);
        while (waitpid(j->pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (j->fd >= 0) close(j->fd);
    free(j->buf);
    j->buf = NULL; j->fd = -1; j->pid = 0;
}

void cc_job_cancel(struct cc_job *j, struct cc_reply *r)
{
    job_end(j);
    if (r) reply_init(r, CC_JOB_CANCELLED, "request cancelled");
}

static int get_u32(const unsigned char **p, const unsigned char *e, uint32_t *v)
{
    if ((size_t)(e - *p) < 4) return -1;
    memcpy(v, *p, 4); *p += 4; return 0;
}

static int get_str(const unsigned char **p, const unsigned char *e, char *fixed, size_t fcap, char **heap, size_t *hlen)
{
    uint32_t n;
    if (get_u32(p, e, &n) || (size_t)(e - *p) < n) return -1;
    if (fixed) { size_t k = n < fcap - 1 ? n : fcap - 1; memcpy(fixed, *p, k); fixed[k] = 0; }
    else {
        *heap = malloc((size_t)n + 1);
        if (!*heap) return -1;
        memcpy(*heap, *p, n); (*heap)[n] = 0; *hlen = n;
    }
    *p += n;
    return 0;
}

static int parse_frame(const unsigned char *b, size_t n, struct cc_reply *r)
{
    const unsigned char *p = b, *e = b + n;
    uint32_t st, hs, in, out;
    memset(r, 0, sizeof *r);
    if (n < 4 || memcmp(p, "CCR1", 4)) return -1;
    p += 4;
    if (get_u32(&p, e, &st) || get_u32(&p, e, &hs) || get_u32(&p, e, &in) || get_u32(&p, e, &out)) return -1;
    r->status = (int)st; r->http_status = (int)hs; r->input_tokens = in; r->output_tokens = out;
    if (get_str(&p, e, r->stop_reason, sizeof r->stop_reason, NULL, NULL) ||
        get_str(&p, e, r->model, sizeof r->model, NULL, NULL) ||
        get_str(&p, e, r->message, sizeof r->message, NULL, NULL) ||
        get_str(&p, e, NULL, 0, &r->text, &r->text_len) ||
        get_str(&p, e, NULL, 0, &r->content, &r->content_len) || p != e) {
        cc_reply_free(r);
        return -1;
    }
    return 0;
}

int cc_job_poll(struct cc_job *j, struct cc_reply *r)
{
    if (j->pid <= 0) return 0;
    for (int rounds = 0; rounds < 64 && !j->eof; rounds++) {
        if (j->len == j->cap) { job_end(j); reply_init(r, CC_NET_TOO_LARGE, "worker reply too large"); return 1; }
        ssize_t got = read(j->fd, j->buf + j->len, j->cap - j->len);
        if (got > 0) j->len += (size_t)got;
        else if (!got) j->eof = 1;
        else if (errno == EINTR) continue;
        else break;
    }
    int status = 0;
    pid_t w = j->eof ? waitpid(j->pid, &status, WNOHANG) : 0;
    if (w == j->pid) {
        j->pid = 0;
        int ok = WIFEXITED(status) && WEXITSTATUS(status) == 0 && !parse_frame(j->buf, j->len, r);
        if (!ok) {
            char msg[96];
            if (WIFSIGNALED(status)) snprintf(msg, sizeof msg, "request worker stopped by signal %d", WTERMSIG(status));
            else snprintf(msg, sizeof msg, "request worker failed (exit %d)", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            reply_init(r, CC_JOB_CRASHED, msg);
        }
        job_end(j);
        return 1;
    }
    if (cc_now_ms() >= j->deadline_ms) {
        unsigned secs = (unsigned)((j->deadline_ms - j->start_ms) / 1000u);
        job_end(j);
        char msg[64];
        snprintf(msg, sizeof msg, "no reply within %u seconds", secs);
        reply_init(r, CC_JOB_TIMEOUT, msg);
        return 1;
    }
    return 0;
}

void cc_reply_free(struct cc_reply *r)
{
    free(r->text); free(r->content);
    r->text = r->content = NULL;
    r->text_len = r->content_len = 0;
}

void cc_reply_explain(const struct cc_reply *r, char *out, size_t cap)
{
    switch (r->status) {
        case CC_NET_OK: snprintf(out, cap, "ok"); return;
        case CC_NET_CA: snprintf(out, cap, "Certificate bundle problem: %s", r->message); return;
        case CC_NET_NET: snprintf(out, cap, "Network or TLS error (check Wi-Fi and the TV clock): %s", r->message); return;
        case CC_NET_TOO_LARGE: snprintf(out, cap, "Reply too large: %s", r->message); return;
        case CC_NET_JSON: snprintf(out, cap, "Unexpected reply from the API: %s", r->message); return;
        case CC_NET_MEMORY: snprintf(out, cap, "Out of memory while handling the reply."); return;
        case CC_NET_ARGS: snprintf(out, cap, "Request could not be built: %s", r->message); return;
        case CC_JOB_TIMEOUT: snprintf(out, cap, "Timed out: %s.", r->message); return;
        case CC_JOB_CANCELLED: snprintf(out, cap, "Request cancelled."); return;
        case CC_JOB_CRASHED: snprintf(out, cap, "Request failed: %s.", r->message); return;
        case CC_NET_HTTP:
            if (r->http_status == 401) snprintf(out, cap, "API key was rejected (401). Check the key file. %s", r->message);
            else if (r->http_status == 403) snprintf(out, cap, "Not permitted (403): %s", r->message);
            else if (r->http_status == 429) snprintf(out, cap, "Rate limited (429); wait and send again. %s", r->message);
            else if (r->http_status == 529) snprintf(out, cap, "Claude is overloaded (529); try again shortly.");
            else if (r->http_status >= 500) snprintf(out, cap, "API server error (%d); try again. %s", r->http_status, r->message);
            else snprintf(out, cap, "API error %d: %s", r->http_status, r->message);
            return;
    }
    snprintf(out, cap, "Error %d: %s", r->status, r->message);
}
