/*
 * Regression tests for tools/tvui-terminal.h (host-side, no TV access).
 *
 * Two kinds of check:
 *   check()  supported behaviour; a failure always fails the run.
 *   known()  a reported defect (see userspace/component-review.md). The check
 *            asserts the CORRECT behaviour. While the defect is present it is
 *            reported as KNOWN and does not fail the run, unless built with
 *            -DSTRICT, which is how a fix is verified.
 *
 * Build (Arch WSL, from /mnt/c/AU8000):
 *   local/toolchains/zig-0.17.1/zig cc -target x86_64-linux-musl -static -O1 \
 *     -Wall -UNDEBUG -o local/build/term-regress tools/tests/term-regress.c
 */
#define _GNU_SOURCE
#define TERM_TEST_ONLY
#include "../tvui-terminal.h"
#undef NDEBUG
#include <assert.h>

static int failures, known_open, known_fixed;

static void check(int cond, const char *what)
{
    if (!cond) { printf("FAIL: %s\n", what); failures++; }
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

static void feed(const char *s) { term_feed(&term, s, strlen(s)); }
static void reset(void) { term_buffer_init(&term); }
static const char *line(int i) { const char *l = term_line_at(&term, i); return l ? l : "(null)"; }
static int line_is(int i, const char *want) { return !strcmp(line(i), want); }

/* Structural invariants that must hold after any input. */
static void invariants(const char *ctx)
{
    term_buffer *t = &term;
    int ok = t->count >= 0 && t->count <= TERM_LINES &&
             t->head >= 0 && t->head < TERM_LINES &&
             t->active_len >= 0 && t->active_len <= TERM_COLS &&
             t->cursor_col >= 0 && t->cursor_col <= TERM_COLS &&
             t->active[t->active_len] == 0 &&
             (int)strlen(t->active) == t->active_len &&
             t->csi_len >= 0 && t->csi_len < (int)sizeof t->csi &&
             t->esc >= 0 && t->esc <= 5 &&
             t->offset >= 0 && t->offset <= t->count;
    for (int i = 0; ok && i < t->count; i++)
        ok = strlen(term_line_at(t, i)) <= TERM_COLS;
    if (!ok) {
        printf("FAIL invariants after %s: count=%d head=%d len=%d col=%d csi=%d esc=%d off=%d\n",
               ctx, t->count, t->head, t->active_len, t->cursor_col, t->csi_len, t->esc, t->offset);
        failures++;
    }
}

/* Feed s split at every position, then byte by byte; result must match. */
static void split_feed_equals(const char *s, const char *want_line0, const char *what)
{
    size_t n = strlen(s);
    int bad = 0;
    for (size_t cut = 0; cut <= n; cut++) {
        reset();
        term_feed(&term, s, cut);
        term_feed(&term, s + cut, n - cut);
        if (!line_is(0, want_line0)) bad++;
    }
    reset();
    for (size_t i = 0; i < n; i++) term_feed(&term, s + i, 1);
    if (!line_is(0, want_line0)) bad++;
    if (bad) printf("  split case '%s': %d bad splits, last line0='%s'\n", what, bad, line(0));
    check(!bad, what);
}

static void test_split_sequences(void)
{
    split_feed_equals("\x1b[31mred\x1b[0m\n", "red", "SGR split across reads");
    split_feed_equals("ab\x1b[2Dxy\n", "xy", "CSI D split across reads");
    split_feed_equals("\x1b]0;title\x07ok\n", "ok", "OSC/BEL split across reads");
    split_feed_equals("\x1b]0;title\x1b\\ok\n", "ok", "OSC/ST split across reads");
    split_feed_equals("\x1b(Bok\n", "ok", "charset designation split");
    split_feed_equals("\x1b[?25l\x1b[?2004hok\x1b[?25h\n", "ok", "private modes split");
    split_feed_equals("abc\x1b[1;2Hz\n", "azc", "CSI H column split");
}

static void test_cursor_movement(void)
{
    reset(); feed("ab\x1b[5CX\n");
    check(line_is(0, "ab     X"), "CSI C past text pads with blanks");

    reset(); feed("\x1b[999CZ");
    check(term.cursor_col == TERM_COLS && term.active_len == TERM_COLS && term.active[TERM_COLS - 1] == 'Z',
          "CSI C saturates at last column");
    feed("Q");
    check(term.count == 1 && line(0)[TERM_COLS - 1] == 'Z' && line_is(1, "Q"), "write after last column wraps");

    reset(); feed("abc\x1b[80G\x1b[K");
    check(term.active_len == 3 && term.cursor_col == 79, "CSI K past text keeps text, cursor stays");
    feed("\x1b[1K");
    check(term.active_len == 80 && strspn(term.active, " ") == 80, "CSI 1K past text blanks through cursor");

    reset(); feed("abc\x1b[80G\x1b[5X\x1b[5P");
    check(term.active_len == 3 && line_is(0, "abc"), "CSI X/P past text are no-ops");

    reset(); feed("abc\x1b[0G\x1b[0DQ\n");
    check(line_is(0, "Qbc"), "zero parameters mean 1 / column 1");

    reset(); feed("abcdef\x1b[3D\x1b[1P\n");
    check(line_is(0, "abcef"), "CSI P deletes at cursor");

    reset(); feed("abc\x1b[2D\x1b[2@\n");
    check(line_is(0, "a  bc"), "CSI @ inserts blanks");

    /* 100 chars then a newline is one row, not a row plus a blank row. */
    reset(); for (int i = 0; i < TERM_COLS; i++) feed("w");
    feed("\n");
    check(term.count == 1 && strlen(line(0)) == TERM_COLS && line_is(1, ""), "exact-width line does not double-wrap");

    reset(); feed("\x1b[97G\tX");
    check(term.count == 1 && line_is(1, "X"), "tab near right edge fills to edge then wraps");

    reset(); feed("trail   \n");
    check(line_is(0, "trail"), "trailing blanks trimmed in scrollback");

    reset(); feed("\b\b\bA\x1b[5DB\n");
    check(line_is(0, "B"), "BS/CUB at column 0 clamp");
}

static void test_oversized_parameters(void)
{
    const char *big = "99999999999999999999999999999999999999";
    const char finals[] = "CDGHfPX@KJm";
    for (const char *f = finals; *f; f++) {
        char seq[160];
        reset(); feed("abcdef");
        snprintf(seq, sizeof seq, "\x1b[%s;%s%c", big, big, *f);
        feed(seq);
        invariants(seq + 1);
    }
    reset(); feed("abcdef\x1b[3D\x1b[99999P\n");
    check(line_is(0, "abc"), "huge CSI P deletes to end only");
    reset(); feed("abcdef\x1b[3D\x1b[99999X\n");
    check(line_is(0, "abc"), "huge CSI X blanks to end only");
    reset(); feed("abc\x1b[2D\x1b[99999@");
    check(term.active[0] == 'a' && term.cursor_col == 1, "huge CSI @ stays bounded, cursor unchanged");
    reset(); feed("x\x1b[1;99999Hy");
    check(term.cursor_col == TERM_COLS, "huge CSI H column saturates");

    /* Parameter string longer than the 32-byte CSI buffer. */
    reset(); feed("x\x1b[");
    for (int i = 0; i < 200; i++) feed("1");
    feed("Dy\n");
    check(line_is(0, "y") && term.esc == 0, "over-long CSI parameters return to ground");
    reset(); feed("\x1b[");
    for (int i = 0; i < 200; i++) feed(";");
    feed("mok\n");
    check(line_is(0, "ok"), "many empty parameters tolerated");
}

static void test_ring_boundaries(void)
{
    char buf[32];
    reset();
    for (int i = 0; i < TERM_LINES - 1; i++) { snprintf(buf, sizeof buf, "L%d\n", i); feed(buf); }
    check(term.count == TERM_LINES - 1 && term.head == TERM_LINES - 1, "ring at capacity-1");
    check(line_is(0, "L0") && line_is(TERM_LINES - 2, "L398"), "ring order at capacity-1");
    feed("L399\n");
    check(term.count == TERM_LINES && term.head == 0, "ring exactly full, head wraps to 0");
    check(line_is(0, "L0") && line_is(TERM_LINES - 1, "L399"), "ring order when exactly full");
    feed("L400\n");
    check(term.count == TERM_LINES && term.head == 1 && line_is(0, "L1") && line_is(TERM_LINES - 1, "L400"),
          "first overwrite drops oldest");
    check(term_line_at(&term, -1) == NULL && term_line_at(&term, TERM_LINES) == term.active &&
          term_line_at(&term, TERM_LINES + 1) == NULL, "line_at bounds");
    for (int i = 401; i < 401 + 3 * TERM_LINES + 7; i++) { snprintf(buf, sizeof buf, "L%d\n", i); feed(buf); }
    snprintf(buf, sizeof buf, "L%d", 401 + 3 * TERM_LINES + 6);
    check(line_is(TERM_LINES - 1, buf), "ring order after several wraps");
    invariants("ring wraps");

    feed("\x1b[2J");
    check(term.count == 0 && term.head == 0 && line_is(0, ""), "ED 2 resets ring");
    feed("after\n");
    check(term.count == 1 && line_is(0, "after"), "ring usable after ED 2");

    /* Scroll clamps never exceed stored history. */
    term.offset = 0;
    term_scroll_back(&term, 1000);
    check(term.offset <= term.count, "scroll offset bounded by history");
}

/* Behaviour that is intentionally absent per the header: verify it degrades
 * without losing or corrupting output. */
static void test_absent_features(void)
{
    reset(); feed("line1\n\x1b[Aover\n");
    check(line_is(0, "line1") && line_is(1, "over"), "CSI A ignored: no edit of previous line");
    reset(); feed("\x1b[5;1Hxy\n");
    check(line_is(0, "xy"), "CSI H row ignored");
    reset(); feed("\x1b[?1049h\x1b[1;24r\x1b[Lok\x1b[?1049l\n");
    check(line_is(0, "ok"), "alt screen / scroll region / IL ignored");
    reset(); feed("\x1b" "7a\x1b" "8b\x1b" "c\x1b" "Mz\n");
    check(line_is(0, "abz"), "ESC 7/8/c/M ignored");
    reset(); feed("\xc3\xa9t\xc3\xa9\n");
    check(strlen(line(0)) == 5, "UTF-8 stored bytewise (one column per byte)");
}

static void test_known_parser_defects(void)
{
    /* T1: ESC / CAN / SUB inside CSI do not abort the sequence. */
    reset(); feed("\x1b[\x1b[31mred\n");
    known("T1a", line_is(0, "red"), "ESC inside CSI should start a new sequence (shows '31mred')");
    reset(); feed("\x1b[12\x18ok\n");
    known("T1b", line_is(0, "ok"), "CAN inside CSI should abort the sequence (eats 'o')");

    /* T2: ESC inside OSC does not end the string; output vanishes until BEL. */
    reset(); feed("\x1b]0;unterminated title");
    feed("\x1b[0mvisible\nmore\n");
    known("T2", term.count == 2 && line_is(0, "visible"),
          "ESC after unterminated OSC should end it (all later output is swallowed)");
    feed("\x07" "back\n");
    check(term.count >= 1, "BEL eventually recovers from OSC");

    /* T3: EL 2 / ED 2 move the cursor to column 0. */
    reset(); feed("abc\x1b[2KX\n");
    known("T3", line_is(0, "   X"), "CSI 2K should not move the cursor");

    /* T4: ICH on a full line inserts nothing. */
    reset();
    for (int i = 0; i < 10; i++) feed("0123456789");
    feed("\r\x1b[3C\x1b[2@");
    known("T4", !strncmp(term.active, "012  3456", 9) && term.active_len == TERM_COLS,
          "CSI @ on a full line should shift right and drop overflow");

    /* T4b: ICH larger than the space right of the cursor pushes the tail off
     * the line (VT semantics) instead of keeping it. */
    reset(); feed("abc\x1b[2D\x1b[99999@");
    known("T4b", strspn(term.active + 1, " ") == (size_t)term.active_len - 1,
          "huge CSI @ should blank everything right of the cursor");

    /* T5: intermediate bytes are not considered when dispatching. */
    reset(); feed("abc\r\x1b[1 @\n");
    known("T5", line_is(0, "abc"), "CSI 1 SP @ (scroll left) should be ignored, not treated as ICH");
}

static void test_scroll_range(void)
{
    char buf[32];
    reset();
    for (int i = 0; i < 5; i++) { snprintf(buf, sizeof buf, "s%d\n", i); feed(buf); }
    term_scroll_back(&term, 1);
    known("T6a", term.offset == 0, "scrollback with history shorter than the screen should not move");

    reset();
    for (int i = 0; i < 1000; i++) { snprintf(buf, sizeof buf, "s%d\n", i); feed(buf); }
    term_scroll_back(&term, 100000);
    int top = term.count + 1 - TERM_ROWS;
    known("T6b", term.offset == top, "max scrollback should be count+1-TERM_ROWS (dead zone of 35 presses)");
    term_scroll_forward(&term, 1);
    int first = term_total_lines(&term) - TERM_ROWS - term.offset;
    known("T6c", first > 0, "one DOWN press from the top should move the view");
}

static unsigned rng_state = 0x12345678u;
static unsigned rng(void) { rng_state = rng_state * 1103515245u + 12345u; return rng_state >> 8; }

static void test_fuzz(void)
{
    static const char alphabet[] = "\x1b\x1b\x1b[[[]]P^_()#%?;;;;0123456789"
                                   "ABCDGHJKPX@fmhlr \t\r\n\b\x07\x18\x7f\\az\x80\xff";
    reset();
    char chunk[64];
    for (int round = 0; round < 40000; round++) {
        int n = (int)(rng() % sizeof chunk);
        for (int i = 0; i < n; i++) {
            unsigned r = rng();
            chunk[i] = (r & 0x700) ? alphabet[r % (sizeof alphabet - 1)] : (char)(r & 0xff);
        }
        term_feed(&term, chunk, (size_t)n);
        if (round % 7 == 0) term_scroll_back(&term, (int)(rng() % 50));
        if (round % 11 == 0) term_scroll_forward(&term, (int)(rng() % 50));
        if ((round & 1023) == 0) invariants("fuzz");
    }
    invariants("fuzz end");
}

/* ---------------------------------------------------------------- PTY --- */

static int wait_for(int (*pred)(void), int ms, size_t *max_chunk)
{
    for (int i = 0; i < ms / 5; i++) {
        int n = term_pty_read();
        if (max_chunk && (size_t)n > *max_chunk) *max_chunk = (size_t)n;
        if (pred()) return 1;
        struct timespec ts = { 0, 5000000 };
        nanosleep(&ts, NULL);
    }
    return pred();
}

static int has_line_exact(const char *want)
{
    for (int i = 0; i <= term.count; i++) if (line_is(i, want)) return 1;
    return 0;
}
static int flood_done(void) { return has_line_exact("FLOOD_DONE"); }
static int lines_done(void) { return has_line_exact("LINES_DONE"); }
static int sigign_seen(void)
{
    for (int i = 0; i <= term.count; i++) {
        const char *p = strstr(line(i), "SIGIGN=");
        if (p && strchr("0123456789abcdef", p[7]) && p[7]) return 1;
    }
    return 0;
}
static int master_closed(void) { return term_master < 0; }

static unsigned long long sigign_mask(void)
{
    for (int i = 0; i <= term.count; i++) {
        const char *p = strstr(line(i), "SIGIGN=");
        if (p && p[7] && strchr("0123456789abcdef", p[7])) return strtoull(p + 7, NULL, 16);
    }
    return 0;
}

static int start_shell(void)
{
    term_master = -1; term_child = -1;
    reset();
    return term_pty_start("/bin/sh");
}

static void test_pty(void)
{
    /* Sustained output with no newlines: 1 MB through the PTY. */
    check(start_shell() == 0, "pty starts");
    if (term_master < 0) return;
    const char flood[] = "head -c 1000000 /dev/zero | tr '\\000' x; echo; printf 'FLOOD_%s\\n' DONE\n";
    check(term_pty_write(flood, sizeof flood - 1) == 0, "pty write of command");
    size_t max_chunk = 0;
    int ok = wait_for(flood_done, 30000, &max_chunk);
    check(ok, "1 MB unbroken output drains and marker arrives");
    check(max_chunk <= 32768 + 2048, "per-tick read is bounded");
    check(term.count == TERM_LINES, "scrollback stays bounded under flood");
    invariants("pty flood");
    printf("  flood: max bytes per read call=%zu, stored lines=%d\n", max_chunk, term.count);

    /* Sustained many-line output. */
    const char lines[] = "i=0; while [ $i -lt 20000 ]; do echo \"row $i\"; i=$((i+1)); done; printf 'LINES_%s\\n' DONE\n";
    term_pty_write(lines, sizeof lines - 1);
    check(wait_for(lines_done, 60000, &max_chunk), "20000 lines drain");
    int saw_last = 0;
    for (int i = 0; i <= term.count; i++) if (line_is(i, "row 19999")) saw_last = 1;
    check(saw_last && term_contains("row 19999"), "last flood row retained in ring");

    /* T7: SIGPIPE disposition leaks from the UI into the shell's children. */
    const char probe[] = "printf 'SIGIGN=%s\\n' \"$(sed -n 's/^SigIgn:[[:space:]]*//p' /proc/self/status)\"\n";
    term_pty_write(probe, sizeof probe - 1);
    if (wait_for(sigign_seen, 5000, NULL)) {
        unsigned long long mask = sigign_mask();
        printf("  child SigIgn mask=%016llx\n", mask);
        known("T7", !(mask & (1ull << (SIGPIPE - 1))), "shell children should not inherit SIGPIPE=SIG_IGN");
    } else {
        printf("  SKIP T7: could not read /proc/self/status through the shell\n");
    }

    /* T8: normal shell exit is reported via the read-error path (EIO). */
    term_pty_write("exit\n", 5);
    check(wait_for(master_closed, 5000, NULL), "master closes after exit");
    int read_failed = 0, closed_or_exited = 0;
    for (int i = 0; i <= term.count; i++) {
        if (strstr(line(i), "[pty read failed]")) read_failed = 1;
        if (strstr(line(i), "[shell closed]") || strstr(line(i), "[shell exited]")) closed_or_exited = 1;
    }
    printf("  exit messages: read_failed=%d closed_or_exited=%d child=%d\n",
           read_failed, closed_or_exited, (int)term_child);
    known("T8a", !read_failed, "normal exit (EIO on Linux) should not print [pty read failed]");
    term_pty_stop();

    /* T8b: once the master is closed, an unreaped child is never collected. */
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) _exit(0);
    struct timespec ts = { 0, 50000000 };
    nanosleep(&ts, NULL);
    term_master = -1; term_child = pid;
    term_pty_read();
    known("T8b", term_child == -1, "term_pty_read should reap the child even after the master closed");
    if (term_child > 0) { waitpid(term_child, NULL, 0); term_child = -1; }
}

int main(void)
{
    test_split_sequences();
    test_cursor_movement();
    test_oversized_parameters();
    test_ring_boundaries();
    test_absent_features();
    test_known_parser_defects();
    test_scroll_range();
    test_fuzz();
    test_pty();
    printf("%s: %d failure(s), %d known defect(s) open, %d fixed\n",
           failures ? "FAIL" : "PASS", failures, known_open, known_fixed);
    return failures ? 1 : 0;
}
