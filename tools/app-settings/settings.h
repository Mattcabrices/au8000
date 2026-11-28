/* AU8000 bounded application settings (schema_version 1).
 * Dependency-free C99 + POSIX. Header-only so the single-translation-unit
 * prototype can #include it: define AU8_SETTINGS_IMPL before including in
 * exactly one translation unit.  Schema and API: tools/app-settings/SCHEMA.md */
#ifndef AU8_SETTINGS_H
#define AU8_SETTINGS_H
#include <stddef.h>

#define AU8_SETTINGS_SCHEMA      1
#define AU8_SETTINGS_MAX_BYTES   4096   /* whole file; larger is rejected */
#define AU8_SETTINGS_MAX_LINE    256    /* bytes incl. newline */
#define AU8_SETTINGS_TZ_MAX      64
#define AU8_SETTINGS_APP_MAX     32
#define AU8_SETTINGS_DIR_MAX     256
#define AU8_SETTINGS_MAGIC       "# au8000-settings"

struct au8_settings {
    char timezone[AU8_SETTINGS_TZ_MAX];         /* POSIX TZ string */
    int  clock_24h;                             /* 0 = 12-hour (default), 1 = 24-hour */
    char initial_app[AU8_SETTINGS_APP_MAX];     /* "" = clock home (default) */
    char files_start_dir[AU8_SETTINGS_DIR_MAX]; /* canonical absolute, default "/" */
    int  max_seconds;                           /* 1..300, default 300 */
};

/* Optional validator for initial_app (e.g. catalog lookup); nonzero = valid. */
typedef int (*au8_app_validator)(const char *id);

void au8_settings_defaults(struct au8_settings *s);
/* Parse buf[0..len). Success: writes *out, returns 0. Failure: returns -1,
 * leaves *out untouched, writes "line N: key: reason" into err. */
int au8_settings_parse(const char *buf, size_t len, struct au8_settings *out,
                       au8_app_validator v, char *err, size_t errlen);
/* Load path (regular file, not a symlink, <= MAX_BYTES). Same contract. */
int au8_settings_load(const char *path, struct au8_settings *out,
                      au8_app_validator v, char *err, size_t errlen);
/* Canonical serialization; returns bytes or -1 if it would not fit. */
int au8_settings_format(const struct au8_settings *s, char *buf, size_t size);
/* Atomic save: temp file in the destination directory, fsync, rename, fsync dir.
 * Refuses a symlink target, a non-regular target, an existing regular file that
 * does not begin with AU8_SETTINGS_MAGIC (unrelated file), and invalid settings.
 * On any failure the existing target is unchanged and the temp file removed. */
int au8_settings_save(const char *path, const struct au8_settings *s,
                      au8_app_validator v, char *err, size_t errlen);
#endif

#ifdef AU8_SETTINGS_IMPL
#ifndef AU8_SETTINGS_IMPL_DONE
#define AU8_SETTINGS_IMPL_DONE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef AU8_SETTINGS_TEST_HOOKS
/* Test-only fault injection: fail the Nth stage (1=write, 2=fsync, 3=rename). */
static int au8_settings_fail_stage;
#define AU8__FAIL(st) (au8_settings_fail_stage == (st) ? (errno = EIO, 1) : 0)
#else
#define AU8__FAIL(st) 0
#endif

static void au8__err(char *err, size_t n, const char *fmt, ...)
{
    if (!err || !n) return;
    va_list ap; va_start(ap, fmt); vsnprintf(err, n, fmt, ap); va_end(ap);
}

void au8_settings_defaults(struct au8_settings *s)
{
    memset(s, 0, sizeof *s);
    strcpy(s->timezone, "EST5EDT,M3.2.0,M11.1.0");  /* matches the prototype's hardcoded TZ */
    s->clock_24h = 0;
    strcpy(s->files_start_dir, "/");
    s->max_seconds = 300;
}

static int au8__alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

static int au8__tz_ok(const char *v)
{
    size_t n = strlen(v);
    if (n < 3 || n >= AU8_SETTINGS_TZ_MAX) return 0;
    if (v[0] == ':' || v[0] == '/') return 0;   /* no zoneinfo file references */
    for (size_t i = 0; i < n; i++) {
        char c = v[i];
        if (!(au8__alpha(c) || (c >= '0' && c <= '9') || c == ',' || c == '.' || c == '+' ||
              c == '-' || c == ':' || c == '<' || c == '>' || c == '/')) return 0;
    }
    if (v[0] == '<') return strchr(v, '>') != NULL;
    size_t a = 0; while (a < n && au8__alpha(v[a])) a++;
    return a >= 3 && a < n;   /* std name >= 3 letters followed by an offset */
}

static int au8__app_ok(const char *v, au8_app_validator val)
{
    size_t n = strlen(v);
    if (n == 0) return 1;
    if (n >= AU8_SETTINGS_APP_MAX) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((v[i] >= 'a' && v[i] <= 'z') || (v[i] >= '0' && v[i] <= '9') || v[i] == '-')) return 0;
    return val ? val(v) : 1;
}

static int au8__dir_ok(const char *v)
{
    size_t n = strlen(v);
    if (n == 0 || n >= AU8_SETTINGS_DIR_MAX || v[0] != '/') return 0;
    for (size_t i = 0; i < n; i++) if ((unsigned char)v[i] < 0x20 || v[i] == 0x7f) return 0;
    if (n == 1) return 1;
    if (v[n - 1] == '/') return 0;
    for (const char *p = v; p && *p; p = strchr(p + 1, '/')) {
        const char *q = p + 1;
        if (*q == '/' || *q == 0) return 0;
        if (q[0] == '.' && (q[1] == '/' || q[1] == 0)) return 0;
        if (q[0] == '.' && q[1] == '.' && (q[2] == '/' || q[2] == 0)) return 0;
    }
    return 1;
}

static int au8__validate(const struct au8_settings *s, au8_app_validator v, char *err, size_t n)
{
    if (!memchr(s->timezone, 0, sizeof s->timezone) || !au8__tz_ok(s->timezone)) { au8__err(err, n, "timezone: invalid POSIX TZ string"); return -1; }
    if (s->clock_24h != 0 && s->clock_24h != 1) { au8__err(err, n, "clock: must be 12h or 24h"); return -1; }
    if (!memchr(s->initial_app, 0, sizeof s->initial_app) || !au8__app_ok(s->initial_app, v)) { au8__err(err, n, "initial_app: unknown or invalid app id"); return -1; }
    if (!memchr(s->files_start_dir, 0, sizeof s->files_start_dir) || !au8__dir_ok(s->files_start_dir)) { au8__err(err, n, "files_start_dir: must be a canonical absolute path"); return -1; }
    if (s->max_seconds < 1 || s->max_seconds > 300) { au8__err(err, n, "max_seconds: must be 1..300"); return -1; }
    return 0;
}

static int au8__int(const char *v, int lo, int hi, int *out)
{
    size_t n = strlen(v);
    if (!n || n > 4) return 0;
    int r = 0;
    for (const char *p = v; *p; p++) { if (*p < '0' || *p > '9') return 0; r = r * 10 + (*p - '0'); }
    if (r < lo || r > hi) return 0;
    *out = r; return 1;
}

static void au8__trim(char **s, char **e)
{
    while (*s < *e && (**s == ' ' || **s == '\t')) (*s)++;
    while (*e > *s && ((*e)[-1] == ' ' || (*e)[-1] == '\t' || (*e)[-1] == '\r')) (*e)--;
}

int au8_settings_parse(const char *buf, size_t len, struct au8_settings *out,
                       au8_app_validator val, char *err, size_t errlen)
{
    struct au8_settings tmp; au8_settings_defaults(&tmp);
    enum { K_SCHEMA, K_TZ, K_CLOCK, K_APP, K_DIR, K_MAX, K_N };
    static const char *const names[K_N] = { "schema_version", "timezone", "clock",
                                            "initial_app", "files_start_dir", "max_seconds" };
    int seen[K_N] = { 0 };
    if (len > AU8_SETTINGS_MAX_BYTES) { au8__err(err, errlen, "file: larger than %d bytes", AU8_SETTINGS_MAX_BYTES); return -1; }
    if (len && memchr(buf, 0, len)) { au8__err(err, errlen, "file: contains NUL byte"); return -1; }
    if (len && buf[len - 1] != '\n') { au8__err(err, errlen, "file: truncated (no final newline)"); return -1; }
    size_t pos = 0; int lineno = 0;
    while (pos < len) {
        const char *nl = memchr(buf + pos, '\n', len - pos);
        size_t ll = (size_t)(nl - (buf + pos)) + 1;
        lineno++;
        if (ll > AU8_SETTINGS_MAX_LINE) { au8__err(err, errlen, "line %d: longer than %d bytes", lineno, AU8_SETTINGS_MAX_LINE); return -1; }
        char line[AU8_SETTINGS_MAX_LINE];
        memcpy(line, buf + pos, ll - 1); line[ll - 1] = 0;
        pos += ll;
        char *s = line, *e = line + strlen(line);
        au8__trim(&s, &e); *e = 0;
        if (!*s || *s == '#') continue;
        char *eq = strchr(s, '=');
        if (!eq) { au8__err(err, errlen, "line %d: expected key = value", lineno); return -1; }
        char *ks = s, *ke = eq, *vs = eq + 1, *ve = e;
        au8__trim(&ks, &ke); au8__trim(&vs, &ve); *ke = 0; *ve = 0;
        int k = -1;
        for (int i = 0; i < K_N; i++) if (!strcmp(ks, names[i])) k = i;
        if (k < 0) { au8__err(err, errlen, "line %d: %.40s: unknown key", lineno, ks); return -1; }
        if (seen[k]) { au8__err(err, errlen, "line %d: %s: duplicate key (first on line %d)", lineno, ks, seen[k]); return -1; }
        if (k != K_SCHEMA && !seen[K_SCHEMA]) { au8__err(err, errlen, "line %d: %s: schema_version must be the first key", lineno, ks); return -1; }
        seen[k] = lineno;
        int iv;
        switch (k) {
        case K_SCHEMA:
            if (!au8__int(vs, 0, 9999, &iv)) { au8__err(err, errlen, "line %d: schema_version: not an integer", lineno); return -1; }
            if (iv != AU8_SETTINGS_SCHEMA) { au8__err(err, errlen, "line %d: schema_version: unsupported %d (want %d)", lineno, iv, AU8_SETTINGS_SCHEMA); return -1; }
            break;
        case K_TZ:
            if (!au8__tz_ok(vs)) { au8__err(err, errlen, "line %d: timezone: invalid POSIX TZ string", lineno); return -1; }
            strcpy(tmp.timezone, vs); break;
        case K_CLOCK:
            if (!strcmp(vs, "12h")) tmp.clock_24h = 0;
            else if (!strcmp(vs, "24h")) tmp.clock_24h = 1;
            else { au8__err(err, errlen, "line %d: clock: must be 12h or 24h", lineno); return -1; }
            break;
        case K_APP:
            if (!au8__app_ok(vs, val)) { au8__err(err, errlen, "line %d: initial_app: unknown or invalid app id", lineno); return -1; }
            strcpy(tmp.initial_app, vs); break;
        case K_DIR:
            if (!au8__dir_ok(vs)) { au8__err(err, errlen, "line %d: files_start_dir: must be a canonical absolute path", lineno); return -1; }
            strcpy(tmp.files_start_dir, vs); break;
        case K_MAX:
            if (!au8__int(vs, 1, 300, &iv)) { au8__err(err, errlen, "line %d: max_seconds: must be an integer 1..300", lineno); return -1; }
            tmp.max_seconds = iv; break;
        }
    }
    if (!seen[K_SCHEMA]) { au8__err(err, errlen, "file: missing schema_version"); return -1; }
    *out = tmp;
    if (err && errlen) err[0] = 0;
    return 0;
}

static int au8__read_bounded(int fd, char *buf, size_t cap, size_t *got)
{
    size_t n = 0;
    while (n < cap) {
        ssize_t r = read(fd, buf + n, cap - n);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) break;
        n += (size_t)r;
    }
    *got = n; return 0;
}

int au8_settings_load(const char *path, struct au8_settings *out,
                      au8_app_validator val, char *err, size_t errlen)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) { int e = errno; au8__err(err, errlen, "%s: %s", path, e == ELOOP ? "is a symlink (refused)" : strerror(e)); return -1; }
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); au8__err(err, errlen, "%s: not a regular file", path); return -1; }
    char buf[AU8_SETTINGS_MAX_BYTES + 1]; size_t n;
    int rc = au8__read_bounded(fd, buf, sizeof buf, &n);
    close(fd);
    if (rc) { au8__err(err, errlen, "%s: read failed", path); return -1; }
    return au8_settings_parse(buf, n, out, val, err, errlen);
}

int au8_settings_format(const struct au8_settings *s, char *buf, size_t size)
{
    int n = snprintf(buf, size,
        AU8_SETTINGS_MAGIC " v%d (data only, never executed)\n"
        "schema_version = %d\ntimezone = %s\nclock = %s\ninitial_app = %s\n"
        "files_start_dir = %s\nmax_seconds = %d\n",
        AU8_SETTINGS_SCHEMA, AU8_SETTINGS_SCHEMA, s->timezone, s->clock_24h ? "24h" : "12h",
        s->initial_app, s->files_start_dir, s->max_seconds);
    return (n < 0 || (size_t)n >= size) ? -1 : n;
}

int au8_settings_save(const char *path, const struct au8_settings *s,
                      au8_app_validator val, char *err, size_t errlen)
{
    char data[AU8_SETTINGS_MAX_BYTES], tmpl[1024], dir[1024];
    if (au8__validate(s, val, err, errlen)) return -1;
    int len = au8_settings_format(s, data, sizeof data);
    if (len < 0) { au8__err(err, errlen, "format overflow"); return -1; }
    size_t pl = strlen(path);
    if (!pl || pl + 16 >= sizeof tmpl || path[pl - 1] == '/') { au8__err(err, errlen, "%s: bad path", path); return -1; }
    struct stat st;
    if (!lstat(path, &st)) {
        if (S_ISLNK(st.st_mode)) { au8__err(err, errlen, "%s: is a symlink (refused)", path); return -1; }
        if (!S_ISREG(st.st_mode)) { au8__err(err, errlen, "%s: exists and is not a regular file", path); return -1; }
        int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        char head[sizeof AU8_SETTINGS_MAGIC]; size_t got = 0;
        if (fd < 0 || au8__read_bounded(fd, head, sizeof head - 1, &got)) {
            if (fd >= 0) close(fd);
            au8__err(err, errlen, "%s: cannot inspect existing file", path); return -1;
        }
        close(fd);
        if (got != sizeof head - 1 || memcmp(head, AU8_SETTINGS_MAGIC, got)) {
            au8__err(err, errlen, "%s: existing file is not an AU8000 settings file (refused)", path); return -1;
        }
    } else if (errno != ENOENT) { int e = errno; au8__err(err, errlen, "%s: %s", path, strerror(e)); return -1; }
    const char *slash = strrchr(path, '/');
    if (slash) { size_t dl = slash == path ? 1 : (size_t)(slash - path); memcpy(dir, path, dl); dir[dl] = 0; }
    else strcpy(dir, ".");
    snprintf(tmpl, sizeof tmpl, "%s.tmp.XXXXXX", path);
    int fd = mkstemp(tmpl);   /* O_EXCL in the destination directory: same filesystem for rename */
    if (fd < 0) { int e = errno; au8__err(err, errlen, "%s: cannot create temp file: %s", path, strerror(e)); return -1; }
    const char *p = data; size_t left = (size_t)len; int ok = 1, e = 0;
    while (left) {
        ssize_t w = AU8__FAIL(1) ? -1 : write(fd, p, left);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { ok = 0; e = errno; break; }
        p += w; left -= (size_t)w;
    }
    if (ok && (AU8__FAIL(2) || fsync(fd))) { ok = 0; e = errno; }
    if (close(fd) && ok) { ok = 0; e = errno; }
    if (!ok) { unlink(tmpl); au8__err(err, errlen, "%s: write failed: %s", path, strerror(e)); return -1; }
    if (AU8__FAIL(3) || rename(tmpl, path)) { e = errno; unlink(tmpl); au8__err(err, errlen, "%s: rename failed: %s", path, strerror(e)); return -1; }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) { fsync(dfd); close(dfd); }
    if (err && errlen) err[0] = 0;
    return 0;
}
#endif
#endif
