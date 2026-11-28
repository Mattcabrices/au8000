/* Host-side behavioral checks of the actual Files implementation. */
#define main tvui_program_main
#include "tvui-prototype.c"
#undef main
#undef NDEBUG
#include <assert.h>

static void write_test_file(const char *path, const void *content, size_t size)
{
    int output = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(output >= 0);
    assert(write(output, content, size) == (ssize_t)size);
    close(output);
}
static int choose(const char *name)
{
    for (int i = 0; i < file_count; i++) if (!strcmp(file_entries[i].name, name)) { file_focus = i; return 1; }
    return 0;
}
int main(void)
{
    char fixture[] = "/tmp/au8000-files-test-XXXXXX";
    assert(mkdtemp(fixture));
    char path[PATH_MAX], childdir[PATH_MAX];
    assert(files_join(childdir, sizeof childdir, fixture, "folder"));
    assert(!mkdir(childdir, 0700));
    assert(files_join(path, sizeof path, fixture, "text"));
    write_test_file(path, "first\r\nsecond\tline\n", sizeof "first\r\nsecond\tline\n" - 1);
    assert(files_join(path, sizeof path, fixture, "binary"));
    write_test_file(path, "a\0b", 3);
    assert(files_join(path, sizeof path, fixture, "link"));
    assert(!symlink("text", path));
    assert(files_join(path, sizeof path, fixture, "pipe"));
    assert(!mkfifo(path, 0600));
    assert(files_join(path, sizeof path, fixture, "long"));
    char large[6000]; memset(large, 'x', sizeof large);
    write_test_file(path, large, sizeof large);
    assert(files_load(fixture));
    assert(file_count == 6 && !file_more && file_entries[0].kind == 'd');
    assert(choose("text")); files_open();
    assert(file_preview && !strcmp(file_text, "first\nsecond line\n"));
    files_back(); assert(!file_preview && !strcmp(file_path, fixture));
    assert(choose("binary")); files_open(); assert(strstr(file_text, "Binary content")); files_back();
    assert(choose("link")); files_open(); assert(strstr(file_text, "not followed") && strstr(file_text, "text")); files_back();
    assert(choose("pipe")); files_open(); assert(!file_preview && strstr(file_note, "special"));
    assert(choose("long")); files_open(); assert(strstr(file_text, "first 4096 bytes")); files_back();
    assert(choose("folder")); files_open(); assert(!strcmp(file_path, childdir) && !file_count);
    files_back(); assert(!strcmp(file_path, fixture));
    assert(!files_load("/this-au8000-test-path-does-not-exist") && !strcmp(file_path, fixture));
    assert(choose("text"));
    /* A file replaced by a symlink after enumeration must not be followed. */
    assert(files_join(path, sizeof path, fixture, "text"));
    assert(!unlink(path) && !symlink("long", path));
    files_open(); assert(!file_preview && strstr(file_note, "Cannot read"));
    const char *names[] = {"text", "binary", "link", "pipe", "long"};
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        assert(files_join(path, sizeof path, fixture, names[i])); assert(!unlink(path));
    }
    assert(!rmdir(childdir) && !rmdir(fixture));
    assert(!apps_selftest());
    assert(apps_start("terminal") && panel == 1 && term_is_active());
    terminal_key(105, 1); assert(term_preset == TERM_PRESET_COUNT - 1);
    terminal_key(106, 1); assert(term_preset == 0);
    terminal_key(28, 1);
    int seen_linux = 0;
    for (int attempt = 0; attempt < 200 && !seen_linux; attempt++) {
        term_pty_read();
        for (int row = 0; row <= term.count; row++) {
            const char *line = term_line_at(&term, row);
            if (line && strstr(line, "Linux ")) seen_linux = 1;
        }
        if (!seen_linux) { struct timespec pause = {0, 10000000}; nanosleep(&pause, NULL); }
    }
    assert(seen_linux);
    terminal_key(158, 1); assert(!term_is_active() && term_master == -1);
    puts("REMOTE_TERMINAL_OK selection execution cleanup");
    puts("FILES_TEST_OK text binary link special-file truncation navigation replacement-race");
    return 0;
}
