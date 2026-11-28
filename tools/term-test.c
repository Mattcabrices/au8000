/*
 * Host-side checks for tvui-terminal.h. Does not touch the TV.
 * Build: gcc -O2 -Wall -o /tmp/term-test term-test.c
 */
#define _GNU_SOURCE
#define TERM_TEST_ONLY
#include "tvui-terminal.h"

static int failures;

static void check(int cond, const char *what)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void check_line(int idx, const char *want)
{
    const char *got = term_line_at(&term, idx);
    if (!got || strcmp(got, want)) {
        printf("FAIL line %d: want '%s' got '%s'\n", idx, want, got ? got : "(null)");
        failures++;
    }
}

static void feed(const char *s)
{
    term_feed(&term, s, strlen(s));
}

int main(void)
{
    term_buffer_init(&term);
    feed("hello\nworld\n");
    check(term.count == 2, "two completed lines");
    check(term_total_lines(&term) == term.count + 1, "total includes the active line");
    check_line(0, "hello");
    check_line(1, "world");
    check_line(2, "");

    term_buffer_init(&term);
    feed("abc\rXY\n");
    check_line(0, "XYc");

    term_buffer_init(&term);
    feed("\x1b[31mred\x1b[0m\n");
    check_line(0, "red");

    term_buffer_init(&term);
    feed("abcdef\r\x1b[K\n");
    check_line(0, "");

    term_buffer_init(&term);
    feed("abcdef\r\x1b[2K\n");
    check_line(0, "");

    term_buffer_init(&term);
    feed("abc\x1b[2DXY\n");
    check_line(0, "aXY");

    term_buffer_init(&term);
    for (int i = 0; i < 250; i++) feed("a");
    feed("\n");
    check(term.count == 3, "long line wraps into 3 rows");
    check(strlen(term_line_at(&term, 0)) == 100, "wrap row 1 is full width");
    check(strlen(term_line_at(&term, 1)) == 100, "wrap row 2 is full width");
    check(strlen(term_line_at(&term, 2)) == 50, "wrap row 3 holds the remainder");

    term_buffer_init(&term);
    for (int i = 0; i < 450; i++) {
        char buf[32];
        int n = snprintf(buf, sizeof buf, "line%d\n", i);
        term_feed(&term, buf, (size_t)n);
    }
    check(term.count == TERM_LINES, "scrollback bounded at TERM_LINES");
    check_line(0, "line50");
    check_line(TERM_LINES - 1, "line449");

    term.offset = 0;
    term_scroll_back(&term, 10);
    check(term.offset == 10, "scroll back moves offset");
    term_scroll_back(&term, 10000);
    check(term.offset == TERM_LINES + 1 - TERM_ROWS, "scroll back clamps to history");
    term_scroll_forward(&term, 10000);
    check(term.offset == 0, "scroll forward clamps to bottom");

    term_buffer_init(&term);
    feed("\x1b[50G\x1b[@X");
    check(term.active_len == 50 && term.active[49] == 'X', "insert beyond active text pads the gap");
    feed("\x1b[99999999999999999999999999D");
    check(term.cursor_col == 0, "large CSI arguments saturate");

    term_buffer_init(&term);
    term_master = -1;
    term_child = -1;
    int started = term_pty_start("/bin/sh");
    check(started == 0, "pty starts /bin/sh");
    if (started == 0) {
        const char request[] = "printf 'TERM_%s\\n' 'PTY_OK'\n";
        term_pty_write(request, sizeof request - 1);
        int seen = 0;
        for (int i = 0; i < 300 && !seen; i++) {
            term_pty_read();
            seen = term_contains("TERM_PTY_OK");
            if (!seen) {
                struct timespec ts = { 0, 10000000 };
                nanosleep(&ts, NULL);
            }
        }
        check(seen, "pty roundtrip returned marker");
        term_pty_stop();
    }

    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
