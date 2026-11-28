/*
 * Regression tests for the Files app in tools/tvui-apps.h, built against the
 * real prototype like tools/test-tvui-apps.c. Fixtures live under a fresh
 * mkdtemp() directory in /tmp and are removed at the end.
 *
 * check() = supported behaviour (always fatal on failure).
 * known() = reported defect (userspace/component-review.md); asserts the
 *           correct behaviour, reported as KNOWN unless built with -DSTRICT.
 *
 * Build (Arch WSL, from /mnt/c/AU8000):
 *   local/toolchains/zig-0.17.1/zig cc -target x86_64-linux-musl -static -O1 \
 *     -Wall -UNDEBUG -o local/build/files-regress tools/tests/files-regress.c
 */
#define main tvui_program_main
#include "../tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>

static int failures, known_open, known_fixed;
static char fixture[] = "/tmp/au8000-files-regress-XXXXXX";

static void check(int cond, const char *what)
{
    if (!cond) { printf("FAIL: %s (note='%s')\n", what, file_note); failures++; }
}

static void known(const char *id, int fixed, const char *what)
{
    if (fixed) { printf("FIXED %s: %s\n", id, what); known_fixed++; return; }
    known_open++;
#ifdef STRICT
    printf("FAIL %s (strict): %s\n", id, what);
    failures++;
#else
    printf("KNOWN %s: %s\n", id, what);
#endif
}

static void fixture_path(char *out, const char *rel)
{
    assert(files_join(out, PATH_MAX, fixture, rel));
}

static void make_file(const char *path, const void *data, size_t size)
{
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(fd >= 0);
    assert(write(fd, data, size) == (ssize_t)size);
    close(fd);
}

static void make_dir(const char *path) { assert(!mkdir(path, 0700)); }

static int choose(const char *name)
{
    for (int i = 0; i < file_count; i++)
        if (!strcmp(file_entries[i].name, name)) { file_focus = i; return 1; }
    return 0;
}

static int sorted(void)
{
    for (int i = 1; i < file_count; i++)
        if (file_entry_compare(&file_entries[i - 1], &file_entries[i]) > 0) return 0;
    return 1;
}

/* fd-relative removal, so paths longer than PATH_MAX are also cleaned. */
static void rm_at(int parent, const char *name)
{
    struct stat st;
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW)) return;
    if (S_ISDIR(st.st_mode)) {
        int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            DIR *d = fdopendir(fd);
            if (d) {
                struct dirent *e;
                while ((e = readdir(d))) {
                    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                    rm_at(dirfd(d), e->d_name);
                    rewinddir(d);
                }
                closedir(d);
            } else close(fd);
        }
        unlinkat(parent, name, AT_REMOVEDIR);
    } else unlinkat(parent, name, 0);
}

static void rm_tree(const char *path) { rm_at(AT_FDCWD, path); }

static void test_directory_limits(void)
{
    char dir[PATH_MAX], path[PATH_MAX], name[32];
    fixture_path(dir, "exact512");
    make_dir(dir);
    for (int i = 0; i < FILES_MAX; i++) {
        snprintf(name, sizeof name, "f%04d", i);
        assert(files_join(path, sizeof path, dir, name));
        make_file(path, "", 0);
    }
    check(files_load(dir) && file_count == FILES_MAX && !file_more, "exactly 512 entries: all shown, no 'more'");
    check(sorted(), "512 entries sorted");

    /* Paging keys at the limit. */
    int saved_panel = panel; panel = 5;
    for (int i = 0; i < 100; i++) apps_key(106, 1);
    check(file_focus == FILES_MAX - 1, "RIGHT paging clamps at last entry");
    apps_key(108, 1);
    check(file_focus == 0, "DOWN wraps to first entry");
    apps_key(103, 1);
    check(file_focus == FILES_MAX - 1, "UP wraps to last entry");
    for (int i = 0; i < 100; i++) apps_key(105, 1);
    check(file_focus == 0, "LEFT paging clamps at first entry");

    assert(files_join(path, sizeof path, dir, "f9999"));
    make_file(path, "", 0);
    check(files_load(dir) && file_count == FILES_MAX && file_more, "513 entries: capped with 'more' flag");
    check(sorted(), "capped list sorted");

    /* The cap is applied in readdir order, before sorting: a folder can be
     * dropped although the UI says "Folders first". Informational. */
    assert(files_join(path, sizeof path, dir, "zz-folder"));
    make_dir(path);
    files_load(dir);
    int has_folder = file_count && file_entries[0].kind == 'd';
    printf("  info: with 514 entries, the folder is %s the first 512 shown\n", has_folder ? "in" : "NOT in");
    panel = saved_panel;

    /* Empty directory: keys must not crash. */
    fixture_path(dir, "empty");
    make_dir(dir);
    check(files_load(dir) && file_count == 0, "empty folder loads");
    panel = 5; apps_key(108, 1); apps_key(106, 1); apps_key(28, 1); panel = saved_panel;
    check(file_count == 0 && !file_preview, "keys in empty folder are harmless");
}

static void test_long_names_and_paths(void)
{
    char dir[PATH_MAX], path[PATH_MAX], name[256];
    fixture_path(dir, "long");
    make_dir(dir);
    memset(name, 'n', 255); name[255] = 0;
    assert(files_join(path, sizeof path, dir, name));
    make_file(path, "hello\n", 6);
    check(files_load(dir) && file_count == 1 && strlen(file_entries[0].name) == 255, "255-byte filename stored whole");
    file_focus = 0; files_open();
    check(file_preview && !strcmp(file_text, "hello\n"), "255-byte filename previews");
    file_preview = 0;

    /* Build a chain of 200-byte directory names up to the PATH_MAX limit. */
    char deep[PATH_MAX];
    snprintf(deep, sizeof deep, "%s", dir);
    memset(name, 'd', 200); name[200] = 0;
    int depth = 0;
    while (strlen(deep) + 1 + 200 < PATH_MAX - 1) {
        char next[PATH_MAX];
        assert(files_join(next, sizeof next, deep, name));
        snprintf(deep, sizeof deep, "%s", next);
        make_dir(deep);
        depth++;
    }
    size_t deep_len = strlen(deep);
    /* One entry whose full path still fits, one that does not. */
    size_t room = PATH_MAX - 1 - deep_len - 1;
    char fits[256], over[256];
    size_t fit_len = room < 255 ? room : 255;
    memset(fits, 'a', fit_len); fits[fit_len] = 0;
    assert(files_join(path, sizeof path, deep, fits));
    make_dir(path);
    int have_over = room < 255;
    if (have_over) {
        memset(over, 'b', 255); over[255] = 0;
        /* Created via a relative path because the absolute one is too long. */
        int dfd = open(deep, O_RDONLY | O_DIRECTORY);
        assert(dfd >= 0);
        assert(!mkdirat(dfd, over, 0700));
        close(dfd);
    }
    check(files_load(deep) && !strcmp(file_path, deep), "folder at depth near PATH_MAX loads");
    printf("  info: depth=%d path_len=%zu room=%zu entries=%d\n", depth, deep_len, room, file_count);
    if (have_over) {
        assert(choose(over));
        printf("  info: over-long entry kind='%c'\n", file_entries[file_focus].kind);
        files_open();
        check(strstr(file_note, "too long") && !strcmp(file_path, deep), "over-long child path refused, state kept");
    }
    assert(choose(fits));
    check(file_entries[file_focus].kind == 'd', "child that fits is typed correctly");
    files_open();
    check(strlen(file_path) == deep_len + 1 + fit_len, "can enter child at exactly PATH_MAX-1");
    for (int i = 0; i <= depth; i++) files_back();
    check(!strcmp(file_path, dir), "BACK walks up a deep chain correctly");

    /* Control characters in names are kept and rendered as '?'. */
    fixture_path(dir, "ctl");
    make_dir(dir);
    assert(files_join(path, sizeof path, dir, "a\nb\x1b[31m\xff"));
    make_file(path, "x", 1);
    check(files_load(dir) && file_count == 1, "control-character filename listed");

    /* Long symlink target is shown whole. */
    fixture_path(dir, "lnk");
    make_dir(dir);
    char target[PATH_MAX];
    memset(target, 't', PATH_MAX - 1); target[PATH_MAX - 1] = 0;
    for (int i = 200; i < PATH_MAX - 1; i += 200) target[i] = '/';
    assert(files_join(path, sizeof path, dir, "biglink"));
    if (!symlink(target, path)) {
        files_load(dir); assert(choose("biglink"));
        files_open();
        check(file_preview && strstr(file_text, target), "4095-byte link target shown whole");
        file_preview = 0;
    } else printf("  SKIP long symlink: %s\n", strerror(errno));

    /* Render smoke test over long path, long names and control characters. */
    uint32_t *fb = malloc((size_t)WIDTH * HEIGHT * sizeof *fb);
    assert(fb);
    int saved = panel; panel = 5;
    files_load(deep); apps_render(fb);
    fixture_path(dir, "ctl"); files_load(dir); file_focus = 0; apps_render(fb);
    files_open(); apps_render(fb);
    panel = saved; file_preview = 0;
    free(fb);
}

static void test_preview_bounds(void)
{
    char dir[PATH_MAX], path[PATH_MAX];
    static char data[4097];
    memset(data, 'y', sizeof data);
    fixture_path(dir, "sizes");
    make_dir(dir);
    assert(files_join(path, sizeof path, dir, "s4095")); make_file(path, data, 4095);
    assert(files_join(path, sizeof path, dir, "s4096")); make_file(path, data, 4096);
    assert(files_join(path, sizeof path, dir, "s4097")); make_file(path, data, 4097);
    files_load(dir);
    assert(choose("s4095")); files_open();
    check(file_preview && !strstr(file_text, "limited"), "4095-byte file: no truncation notice");
    file_preview = 0;
    assert(choose("s4097")); files_open();
    check(file_preview && strstr(file_text, "limited"), "4097-byte file: truncation notice");
    file_preview = 0;
    assert(choose("s4096")); files_open();
    known("F1", file_preview && !strstr(file_text, "limited"), "exactly 4096-byte file should not claim truncation");
    file_preview = 0;

    /* Worst-case expansion: 4096 printable bytes plus notice fits in file_text. */
    check(strlen(file_text) < sizeof file_text, "preview text bounded");
}

static void test_replacement_races(void)
{
    char dir[PATH_MAX], path[PATH_MAX], other[PATH_MAX];
    fixture_path(dir, "race");
    make_dir(dir);
    fixture_path(other, "race-target");
    make_dir(other);
    assert(files_join(path, sizeof path, other, "MARKER-OUTSIDE"));
    make_file(path, "secret\n", 7);

    const char *files[] = {"to-dirlink", "to-dangling", "to-fifo", "to-dir", "to-devzero"};
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) {
        assert(files_join(path, sizeof path, dir, files[i]));
        make_file(path, "plain\n", 6);
    }
    assert(files_join(path, sizeof path, dir, "sub")); make_dir(path);
    assert(files_join(path, sizeof path, dir, "sub2file")); make_dir(path);
    files_load(dir);

    /* Regular file replaced after enumeration. */
    assert(files_join(path, sizeof path, dir, "to-dirlink"));
    assert(!unlink(path) && !symlink(other, path));
    assert(choose("to-dirlink")); files_open();
    check(!file_preview && strstr(file_note, "Cannot read"), "file->symlink(dir) refused");

    assert(files_join(path, sizeof path, dir, "to-dangling"));
    assert(!unlink(path) && !symlink("/nonexistent-au8000", path));
    assert(choose("to-dangling")); files_open();
    check(!file_preview && strstr(file_note, "Cannot read"), "file->dangling symlink refused");

    assert(files_join(path, sizeof path, dir, "to-devzero"));
    assert(!unlink(path) && !symlink("/dev/zero", path));
    assert(choose("to-devzero")); files_open();
    check(!file_preview && strstr(file_note, "Cannot read"), "file->symlink(/dev/zero) refused");

    assert(files_join(path, sizeof path, dir, "to-fifo"));
    assert(!unlink(path) && !mkfifo(path, 0600));
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    assert(choose("to-fifo")); files_open();
    clock_gettime(CLOCK_MONOTONIC, &t1);
    check(!file_preview && strstr(file_note, "changed") && t1.tv_sec - t0.tv_sec < 2,
          "file->FIFO refused without blocking");

    assert(files_join(path, sizeof path, dir, "to-dir"));
    assert(!unlink(path)); make_dir(path);
    assert(choose("to-dir")); files_open();
    check(!file_preview && strstr(file_note, "changed"), "file->directory refused");

    /* Directory replaced by a file: opendir fails, state kept. */
    assert(files_join(path, sizeof path, dir, "sub2file"));
    assert(!rmdir(path)); make_file(path, "", 0);
    assert(choose("sub2file")); files_open();
    check(!strcmp(file_path, dir) && strstr(file_note, "Cannot open"), "dir->file refused, state kept");

    /* Directory replaced by a symlink to another directory. */
    files_load(dir);
    assert(files_join(path, sizeof path, dir, "sub"));
    assert(!rmdir(path) && !symlink(other, path));
    assert(choose("sub")); files_open();
    int followed = choose("MARKER-OUTSIDE");
    known("F2", !followed, "dir->symlink after listing should not be followed (shows target under the old path)");
    files_load(dir);
}

static void test_back_after_removal(void)
{
    char a[PATH_MAX], b[PATH_MAX];
    fixture_path(a, "gone");
    make_dir(a);
    assert(files_join(b, sizeof b, a, "child"));
    make_dir(b);
    assert(files_load(b));
    assert(!rmdir(b) && !rmdir(a));
    files_back();
    known("F3", strcmp(file_path, b) != 0,
          "BACK should reach the nearest existing ancestor after the folder is removed");
    printf("  info: after BACK, path=%s note='%s'\n",
           !strcmp(file_path, b) ? "<unchanged>" : file_path, file_note);
    files_back();
    known("F3b", strcmp(file_path, b) != 0, "repeated BACK should not stay stuck");
}

int main(void)
{
    assert(mkdtemp(fixture));
    test_directory_limits();
    test_long_names_and_paths();
    test_preview_bounds();
    test_replacement_races();
    test_back_after_removal();
    rm_tree(fixture);
    struct stat st;
    check(lstat(fixture, &st) != 0, "fixture removed");
    printf("%s: %d failure(s), %d known defect(s) open, %d fixed\n",
           failures ? "FAIL" : "PASS", failures, known_open, known_fixed);
    return failures ? 1 : 0;
}
