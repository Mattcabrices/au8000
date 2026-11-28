/* Tests for settings.h using real temporary files. Run as non-root
 * (the read-only-directory case is skipped as root and reported). */
#define AU8_SETTINGS_IMPL
#define AU8_SETTINGS_TEST_HOOKS
#include "settings.h"
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static char dir[256];
static const char *P(const char *name) { static char b[4][512]; static int i; i = (i + 1) % 4; snprintf(b[i], sizeof b[i], "%s/%s", dir, name); return b[i]; }
static void put(const char *path, const char *data, size_t n) { FILE *f = fopen(path, "wb"); CHECK(f); CHECK(fwrite(data, 1, n, f) == n); CHECK(!fclose(f)); }
static size_t get(const char *path, char *buf, size_t cap) { FILE *f = fopen(path, "rb"); CHECK(f); size_t n = fread(buf, 1, cap, f); fclose(f); return n; }
static int same(const struct au8_settings *a, const struct au8_settings *b) { return !memcmp(a, b, sizeof *a); }
static int catalog(const char *id) { static const char *ids[] = { "apps", "files", "browser", "console", "terminal", "network", "system" }; for (size_t i = 0; i < sizeof ids / sizeof *ids; i++) if (!strcmp(id, ids[i])) return 1; return 0; }
static int count_entries(void) { int n = 0; DIR *d = opendir(dir); struct dirent *e; while ((e = readdir(d))) if (e->d_name[0] != '.') n++; closedir(d); return n; }

static void expect_fail(const char *text, const char *needle)
{
    struct au8_settings s, before; char err[256];
    au8_settings_defaults(&s); strcpy(s.timezone, "UTC0"); before = s;
    int rc = au8_settings_parse(text, strlen(text), &s, catalog, err, sizeof err);
    if (rc != -1 || !strstr(err, needle)) { fprintf(stderr, "FAIL expect_fail(%s): rc=%d err=%s\n", needle, rc, err); exit(1); }
    CHECK(same(&s, &before));   /* last valid state retained */
    printf("  reject ok: %s\n", err);
}

int main(void)
{
    char err[256], buf[8192];
    struct au8_settings d, s, t;
    snprintf(dir, sizeof dir, "%s/au8set.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    CHECK(mkdtemp(dir));
    printf("tempdir %s\n", dir);

    /* 1. defaults unchanged (must match the live prototype's hardcoded behavior) */
    au8_settings_defaults(&d);
    CHECK(!strcmp(d.timezone, "EST5EDT,M3.2.0,M11.1.0"));
    CHECK(d.clock_24h == 0 && d.initial_app[0] == 0 && !strcmp(d.files_start_dir, "/") && d.max_seconds == 300);
    CHECK(!au8_settings_parse("schema_version = 1\n", 19, &s, catalog, err, sizeof err) && same(&s, &d));
    CHECK(!au8_settings_parse("# c\n\n  schema_version=1  \r\n", 27, &s, catalog, err, sizeof err) && same(&s, &d));
    printf("defaults ok\n");

    /* 2. round trip through a real file */
    au8_settings_defaults(&s);
    strcpy(s.timezone, "CET-1CEST,M3.5.0,M10.5.0/3"); s.clock_24h = 1;
    strcpy(s.initial_app, "files"); strcpy(s.files_start_dir, "/opt/usr/home"); s.max_seconds = 120;
    CHECK(!au8_settings_save(P("a.conf"), &s, catalog, err, sizeof err));
    CHECK(!au8_settings_load(P("a.conf"), &t, catalog, err, sizeof err));
    CHECK(same(&s, &t));
    size_t n = get(P("a.conf"), buf, sizeof buf); buf[n] = 0;
    CHECK(!strncmp(buf, AU8_SETTINGS_MAGIC, strlen(AU8_SETTINGS_MAGIC)));
    CHECK(count_entries() == 1);   /* no stray temp file */
    /* second save over our own file succeeds (overwrite of AU8000 file) */
    s.max_seconds = 30; CHECK(!au8_settings_save(P("a.conf"), &s, catalog, err, sizeof err));
    CHECK(!au8_settings_load(P("a.conf"), &t, catalog, err, sizeof err) && t.max_seconds == 30);
    struct stat st; CHECK(!stat(P("a.conf"), &st) && (st.st_mode & 0777) == 0600);
    printf("round trip ok (%zu bytes)\n", n);

    /* 3. parse diagnostics + non-mutation */
    expect_fail("timezone = UTC0\n", "line 1: timezone: schema_version must be the first key");
    expect_fail("schema_version = 2\n", "unsupported 2");
    expect_fail("schema_version = x\n", "not an integer");
    expect_fail("schema_version = 1\ncolour = red\n", "line 2: colour: unknown key");
    expect_fail("schema_version = 1\nclock = 24h\nclock = 12h\n", "line 3: clock: duplicate key (first on line 2)");
    expect_fail("schema_version = 1\nclock = 25h\n", "line 2: clock");
    expect_fail("schema_version = 1\nmax_seconds = 0\n", "max_seconds");
    expect_fail("schema_version = 1\nmax_seconds = 301\n", "max_seconds");
    expect_fail("schema_version = 1\nmax_seconds = 99999\n", "max_seconds");
    expect_fail("schema_version = 1\nmax_seconds = -5\n", "max_seconds");
    expect_fail("schema_version = 1\ninitial_app = settings\n", "initial_app");
    expect_fail("schema_version = 1\ninitial_app = Files\n", "initial_app");
    expect_fail("schema_version = 1\nfiles_start_dir = opt\n", "files_start_dir");
    expect_fail("schema_version = 1\nfiles_start_dir = /opt/../etc\n", "files_start_dir");
    expect_fail("schema_version = 1\nfiles_start_dir = /opt/\n", "files_start_dir");
    expect_fail("schema_version = 1\nfiles_start_dir = /a//b\n", "files_start_dir");
    expect_fail("schema_version = 1\ntimezone = $(reboot)\n", "timezone");
    expect_fail("schema_version = 1\ntimezone = :/etc/passwd\n", "timezone");
    expect_fail("schema_version = 1\ntimezone = EST\n", "timezone");
    expect_fail("schema_version = 1\njust words\n", "line 2: expected key = value");
    expect_fail("schema_version = 1\nclock = 24h", "truncated");
    expect_fail("", "missing schema_version");
    expect_fail("# only comment\n", "missing schema_version");
    { char nul[] = "schema_version = 1\n\0\n"; struct au8_settings x = d;
      CHECK(au8_settings_parse(nul, sizeof nul - 1, &x, catalog, err, sizeof err) == -1 && strstr(err, "NUL") && same(&x, &d)); }
    { static char longl[400]; memset(longl, 'a', sizeof longl); memcpy(longl, "schema_version = 1\ntimezone = ", 30); longl[399] = '\n';
      struct au8_settings x = d; CHECK(au8_settings_parse(longl, sizeof longl, &x, catalog, err, sizeof err) == -1 && strstr(err, "line 2: longer than") && same(&x, &d)); }
    { static char big[AU8_SETTINGS_MAX_BYTES + 100]; memset(big, '#', sizeof big);
      for (size_t i = 80; i < sizeof big; i += 80) big[i] = '\n';
      memcpy(big, "schema_version = 1\n", 19); big[sizeof big - 1] = '\n';
      put(P("big.conf"), big, sizeof big);
      struct au8_settings x = d; CHECK(au8_settings_load(P("big.conf"), &x, catalog, err, sizeof err) == -1 && strstr(err, "larger than") && same(&x, &d));
      unlink(P("big.conf")); printf("  reject ok: %s\n", err); }
    /* parse without validator accepts any well-formed id (validator is caller policy) */
    CHECK(!au8_settings_parse("schema_version = 1\ninitial_app = settings\n", 42, &s, NULL, err, sizeof err));
    printf("diagnostics ok\n");

    /* 4. invalid file does not mutate the file or the in-memory state */
    const char *bad = "schema_version = 1\nclock = 24h\nmax_seconds = 999\n";
    put(P("bad.conf"), bad, strlen(bad));
    t = d; CHECK(au8_settings_load(P("bad.conf"), &t, catalog, err, sizeof err) == -1 && same(&t, &d));
    CHECK(strstr(err, "line 3: max_seconds"));
    n = get(P("bad.conf"), buf, sizeof buf); CHECK(n == strlen(bad) && !memcmp(buf, bad, n));
    /* invalid in-memory settings are never written */
    s = d; s.max_seconds = 0; CHECK(au8_settings_save(P("a.conf"), &s, catalog, err, sizeof err) == -1);
    CHECK(!au8_settings_load(P("a.conf"), &t, catalog, err, sizeof err) && t.max_seconds == 30);
    printf("invalid non-mutation ok\n");

    /* 5. unrelated pre-existing target, non-regular target, missing file */
    put(P("notes.txt"), "important\n", 10);
    CHECK(au8_settings_save(P("notes.txt"), &d, catalog, err, sizeof err) == -1 && strstr(err, "not an AU8000 settings file"));
    n = get(P("notes.txt"), buf, sizeof buf); CHECK(n == 10 && !memcmp(buf, "important\n", 10));
    CHECK(!mkdir(P("sub"), 0700));
    CHECK(au8_settings_save(P("sub"), &d, catalog, err, sizeof err) == -1 && strstr(err, "not a regular file"));
    CHECK(au8_settings_load(P("sub"), &t, catalog, err, sizeof err) == -1);
    CHECK(au8_settings_load(P("missing.conf"), &t, catalog, err, sizeof err) == -1 && strstr(err, "No such file"));
    CHECK(au8_settings_save(P("nodir/x.conf"), &d, catalog, err, sizeof err) == -1);
    printf("unrelated/non-regular refusal ok\n");

    /* 6. symlink target refusal: neither the link nor the file it points to changes */
    CHECK(!symlink(P("notes.txt"), P("link.conf")));
    CHECK(au8_settings_save(P("link.conf"), &d, catalog, err, sizeof err) == -1 && strstr(err, "symlink"));
    CHECK(au8_settings_load(P("link.conf"), &t, catalog, err, sizeof err) == -1 && strstr(err, "symlink"));
    CHECK(!symlink(P("a.conf"), P("link2.conf")));   /* even when it points at a valid settings file */
    CHECK(au8_settings_save(P("link2.conf"), &d, catalog, err, sizeof err) == -1 && strstr(err, "symlink"));
    struct stat lst; CHECK(!lstat(P("link2.conf"), &lst) && S_ISLNK(lst.st_mode));
    n = get(P("notes.txt"), buf, sizeof buf); CHECK(n == 10);
    CHECK(!au8_settings_load(P("a.conf"), &t, catalog, err, sizeof err) && t.max_seconds == 30);
    printf("symlink refusal ok\n");

    /* 7. atomic save failure at each stage: target unchanged, temp removed */
    int entries = count_entries();
    n = get(P("a.conf"), buf, sizeof buf); char orig[8192]; memcpy(orig, buf, n); size_t on = n;
    s = d; s.max_seconds = 77;
    for (int stage = 1; stage <= 3; stage++) {
        au8_settings_fail_stage = stage;
        CHECK(au8_settings_save(P("a.conf"), &s, catalog, err, sizeof err) == -1);
        au8_settings_fail_stage = 0;
        printf("  injected stage %d: %s\n", stage, err);
        n = get(P("a.conf"), buf, sizeof buf); CHECK(n == on && !memcmp(buf, orig, n));
        CHECK(count_entries() == entries);
    }
    /* real failure: read-only directory (skipped as root, which bypasses modes) */
    CHECK(!mkdir(P("ro"), 0700));
    CHECK(!au8_settings_save(P("ro/x.conf"), &d, catalog, err, sizeof err));
    CHECK(!chmod(P("ro"), 0500));
    if (geteuid() != 0) {
        CHECK(au8_settings_save(P("ro/x.conf"), &s, catalog, err, sizeof err) == -1 && strstr(err, "temp file"));
        printf("  read-only dir: %s\n", err);
        CHECK(!au8_settings_load(P("ro/x.conf"), &t, catalog, err, sizeof err) && same(&t, &d));
    } else printf("  read-only dir: SKIPPED (running as root)\n");
    chmod(P("ro"), 0700);
    printf("atomic failure ok\n");

    /* cleanup */
    const char *rm[] = { "a.conf", "bad.conf", "notes.txt", "link.conf", "link2.conf", "ro/x.conf" };
    for (size_t i = 0; i < sizeof rm / sizeof *rm; i++) unlink(P(rm[i]));
    rmdir(P("ro")); rmdir(P("sub")); CHECK(!rmdir(dir));
    printf("SETTINGS_TESTS_OK checks=%d\n", checks);
    return 0;
}
