/*
 * tvui-terminal.h — bounded terminal buffer, minimal ANSI parser and a
 * PTY-backed shell for the AU8000 native UI.
 *
 * Design notes
 *  - Line-oriented, not a full screen grid: a bounded ring of finished lines
 *    plus one active line. This keeps scrollback cheap and predictable.
 *  - ANSI: ESC sequences are consumed and discarded, with a small subset
 *    interpreted: CR, BS, TAB, CSI K/J, CSI C/D/G/H, CSI P/X/@ and SGR is
 *    stripped. Full-screen programs (vi, top) are not supported.
 *  - PTY: posix_openpt + fork + setsid + TIOCSCTTY + /bin/sh -i. The child
 *    execs a signed stock binary, which UEP allows.
 *  - Keyboard: Linux input keycodes to terminal bytes, including arrows,
 *    Home/End/Delete, Backspace, Tab, Enter and Ctrl combinations.
 *
 * Include this after the UI globals and drawing helpers. Include with
 * -DTERM_TEST_ONLY for a host-side parser/PTY test with no UI symbols.
 */
#ifndef TVUI_TERMINAL_H
#define TVUI_TERMINAL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <dirent.h>

#define TERM_COLS        100
#define TERM_LINES       400
#define TERM_ROWS         36
#define TERM_LINE_HEIGHT  20
#define TERM_TEXT_SCALE    2

typedef struct {
    char lines[TERM_LINES][TERM_COLS + 1];
    int head;                 /* next ring slot to write */
    int count;                /* stored lines, 0..TERM_LINES */
    char active[TERM_COLS + 1];
    int active_len;
    int cursor_col;
    int offset;               /* 0 = follow bottom; >0 = lines scrolled back */
    int esc;                  /* 0 normal, 1 ESC, 2 CSI, 3 OSC, 4 OSC-ESC, 5 ESC-intermediate */
    char csi[32];
    int csi_len;
} term_buffer;

static term_buffer term;

#ifndef TERM_TEST_ONLY
static int term_active;
static int term_shift, term_ctrl, term_alt;
static int term_remote = 1, term_preset;
static const char *term_presets[] = {"uname -sr", "uptime", "free -m", "df -h /opt", "cat /proc/net/wireless"};
#define TERM_PRESET_COUNT ((int)(sizeof term_presets / sizeof term_presets[0]))
#endif
static int term_master = -1;
static pid_t term_child = -1;

static void term_buffer_init(term_buffer *t)
{
    memset(t, 0, sizeof *t);
    t->active[0] = 0;
}

static int term_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void term_push_line(term_buffer *t)
{
    char *slot = t->lines[t->head];
    int len = t->active_len;
    if (len > TERM_COLS) len = TERM_COLS;
    memcpy(slot, t->active, (size_t)len);
    slot[len] = 0;
    /* Trim trailing blanks so scrollback stays readable. */
    while (len > 0 && slot[len - 1] == ' ') slot[--len] = 0;
    t->head = (t->head + 1) % TERM_LINES;
    if (t->count < TERM_LINES) t->count++;
    t->active_len = 0;
    t->cursor_col = 0;
    t->active[0] = 0;
}

/* i = 0 oldest visible line; i == count is the active line; NULL past that. */
static const char *term_line_at(term_buffer *t, int i)
{
    if (i < 0) return NULL;
    if (i < t->count) {
        int idx = (t->head - t->count + i + TERM_LINES) % TERM_LINES;
        return t->lines[idx];
    }
    if (i == t->count) return t->active;
    return NULL;
}

static int term_total_lines(term_buffer *t)
{
    return t->count + 1;
}

static void term_put(term_buffer *t, char c)
{
    if (t->cursor_col >= TERM_COLS)
        term_push_line(t);
    if (t->cursor_col >= t->active_len) {
        while (t->active_len < t->cursor_col)
            t->active[t->active_len++] = ' ';
        t->active[t->active_len++] = c;
    } else {
        t->active[t->cursor_col] = c;
        if (t->cursor_col + 1 > t->active_len)
            t->active_len = t->cursor_col + 1;
    }
    t->cursor_col++;
    if (t->active_len < t->cursor_col) t->active_len = t->cursor_col;
    t->active[t->active_len] = 0;
}

static void term_params(const char *s, int *p, int n)
{
    int i = 0;
    for (int k = 0; k < n; k++) p[k] = 0;
    while (*s && i < n) {
        int v = 0, seen = 0;
        while (*s >= '0' && *s <= '9') { if (v < 10000) v = term_clamp(v * 10 + (*s - '0'), 0, 10000); s++; seen = 1; }
        p[i++] = seen ? v : 0;
        if (*s == ';') { s++; continue; }
        break;
    }
}

static void term_csi(term_buffer *t, const char *params, char final)
{
    int p[4];
    /* Private (<=>?) and intermediate (SP..'/') forms are different
     * commands; none of them is supported, so never alias them. */
    if (strchr("<=>?", params[0]) && params[0]) return;
    for (const char *s = params; *s; s++) if (*s >= 0x20 && *s <= 0x2f) return;
    term_params(params, p, 4);
    switch (final) {
        case 'm':                       /* SGR: accepted and discarded */
            break;
        case 'K': {                     /* erase in line */
            int mode = p[0];
            if (mode == 1) {
                int end = t->cursor_col;
                if (end >= TERM_COLS) end = TERM_COLS - 1;
                for (int i = 0; i <= end; i++) t->active[i] = ' ';
                if (t->active_len < end + 1) t->active_len = end + 1;
                t->active[t->active_len] = 0;
            } else if (mode == 2) {     /* cursor does not move */
                t->active_len = 0;
                t->active[0] = 0;
            } else {
                if (t->cursor_col < t->active_len)
                    t->active_len = t->cursor_col;
                t->active[t->active_len] = 0;
            }
            break;
        }
        case 'J': {                     /* erase in display */
            if (p[0] == 2 || p[0] == 3) {
                t->count = 0;
                t->head = 0;
                t->active_len = 0;
                t->cursor_col = 0;
                t->active[0] = 0;
                t->offset = 0;
            } else if (p[0] == 0) {
                if (t->cursor_col < t->active_len)
                    t->active_len = t->cursor_col;
                t->active[t->active_len] = 0;
            }
            break;
        }
        case 'C': {                     /* cursor forward */
            int n = p[0] ? p[0] : 1;
            t->cursor_col = term_clamp(t->cursor_col + n, 0, TERM_COLS - 1);
            break;
        }
        case 'D': {                     /* cursor back */
            int n = p[0] ? p[0] : 1;
            t->cursor_col = term_clamp(t->cursor_col - n, 0, TERM_COLS - 1);
            break;
        }
        case 'G':                       /* column absolute */
            t->cursor_col = term_clamp((p[0] ? p[0] : 1) - 1, 0, TERM_COLS - 1);
            break;
        case 'H':
        case 'f':                       /* position: row ignored, column kept */
            t->cursor_col = term_clamp((p[1] ? p[1] : 1) - 1, 0, TERM_COLS - 1);
            break;
        case 'P': {                     /* delete characters */
            int n = p[0] ? p[0] : 1;
            if (t->cursor_col < t->active_len) {
                int tail = t->active_len - t->cursor_col;
                if (n > tail) n = tail;
                memmove(t->active + t->cursor_col, t->active + t->cursor_col + n,
                        (size_t)(tail - n));
                t->active_len -= n;
                t->active[t->active_len] = 0;
            }
            break;
        }
        case 'X': {                     /* erase characters */
            int n = p[0] ? p[0] : 1;
            int end = t->cursor_col + n;
            if (end > TERM_COLS) end = TERM_COLS;
            for (int i = t->cursor_col; i < end && i < t->active_len; i++)
                t->active[i] = ' ';
            break;
        }
        case '@': {                     /* insert characters */
            int n = p[0] ? p[0] : 1;
            if (t->cursor_col < TERM_COLS && n > 0) {
                while (t->active_len < t->cursor_col) t->active[t->active_len++] = ' ';
                int room = TERM_COLS - t->cursor_col;
                if (n > room) n = room;
                /* Shift right; text pushed past the last column is lost. */
                int keep = t->active_len - t->cursor_col;
                if (keep > room - n) keep = room - n;
                memmove(t->active + t->cursor_col + n, t->active + t->cursor_col,
                        (size_t)keep);
                memset(t->active + t->cursor_col, ' ', (size_t)n);
                t->active_len = t->cursor_col + n + keep;
                t->active[t->active_len] = 0;
            }
            break;
        }
        default:                        /* A B E F S T L M h l n c etc.: ignored */
            break;
    }
}

static void term_char(term_buffer *t, unsigned char c)
{
    if (c == '\r') { t->cursor_col = 0; return; }
    if (c == '\n') { term_push_line(t); return; }
    if (c == '\b') { if (t->cursor_col > 0) t->cursor_col--; return; }
    if (c == '\t') {
        int next = (t->cursor_col + 8) & ~7;
        while (t->cursor_col < next && t->cursor_col < TERM_COLS)
            term_put(t, ' ');
        return;
    }
    if (c == 0x07) return;              /* bell */
    if (c < 32 || c == 127) return;
    term_put(t, (char)c);
}

static void term_feed(term_buffer *t, const char *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)data[i];
        /* VT rules: CAN/SUB abort any sequence; ESC always starts a new one. */
        if (t->esc && (c == 0x18 || c == 0x1a)) { t->esc = 0; continue; }
        if (t->esc == 4 && c == '\\') { t->esc = 0; continue; }   /* ST */
        if (c == 0x1b && t->esc != 3) { t->esc = 1; t->csi_len = 0; t->csi[0] = 0; continue; }
        if (t->esc == 4) { t->esc = 1; t->csi_len = 0; t->csi[0] = 0; }  /* ESC x after OSC */
        if (t->esc == 0) {
            term_char(t, c);
        } else if (t->esc == 1) {
            if (c < 0x20) term_char(t, c);              /* C0 executes, sequence continues */
            else if (c == '[') { t->esc = 2; t->csi_len = 0; t->csi[0] = 0; }
            else if (c == ']' || c == 'P' || c == '^' || c == '_' || c == 'X') t->esc = 3;
            else if (c >= 0x20 && c <= 0x2f) t->esc = 5;
            else t->esc = 0;
        } else if (t->esc == 2) {
            if (c < 0x20) {
                term_char(t, c);                        /* e.g. CR/LF/BS inside CSI */
            } else if (c >= 0x40 && c <= 0x7e) {
                term_csi(t, t->csi, (char)c);
                t->esc = 0;
            } else if (t->csi_len < (int)sizeof t->csi - 1) {
                t->csi[t->csi_len++] = (char)c;
                t->csi[t->csi_len] = 0;
            }
        } else if (t->esc == 3) {
            if (c == 0x07) t->esc = 0;
            else if (c == 0x1b) t->esc = 4;
        } else {                        /* 5: ESC + intermediate(s), then one final */
            if (c < 0x20) term_char(t, c);
            else if (c > 0x2f) t->esc = 0;
        }
    }
}

/* Scrollback movement, clamped so the top row is the oldest stored line. */
static int term_max_offset(term_buffer *t)
{
    int m = term_total_lines(t) - TERM_ROWS;
    return m > 0 ? m : 0;
}

static void term_scroll_back(term_buffer *t, int n)
{
    t->offset = term_clamp(t->offset + n, 0, term_max_offset(t));
}

static void term_scroll_forward(term_buffer *t, int n)
{
    t->offset = term_clamp(t->offset - n, 0, term_max_offset(t));
}

/* ---------------------------------------------------------------- PTY --- */

static int term_pty_write(const char *data, size_t len)
{
    if (term_master < 0) return -1;
    size_t sent = 0;
    int waits = 0;
    while (sent < len) {
        ssize_t n = write(term_master, data + sent, len - sent);
        if (n > 0) { sent += (size_t)n; waits = 0; continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (++waits > 50) return -1;   /* bounded: at most ~100 ms */
            struct timespec ts = { 0, 2000000 };
            nanosleep(&ts, NULL);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return -1;
    }
    return 0;
}

/* Jobs started with `cmd &` get their own process group, so killing the
 * shell's group leaves them running after the terminal is closed. Send SIGHUP
 * to every process in the shell's session first, as a terminal hangup would;
 * processes started with nohup keep running, as they would elsewhere. */
static void term_hangup_session(pid_t sid)
{
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        pid_t pid = (pid_t)atoi(e->d_name);
        if (pid > 0 && pid != getpid() && getsid(pid) == sid) kill(pid, SIGHUP);
    }
    closedir(d);
}

static void term_pty_stop(void)
{
    if (term_child > 0) {
        term_hangup_session(term_child);
        kill(-term_child, SIGKILL);
        kill(term_child, SIGKILL);
        for (int i = 0; i < 20; i++) {
            if (waitpid(term_child, NULL, WNOHANG) == term_child) break;
            struct timespec ts = { 0, 10000000 };
            nanosleep(&ts, NULL);
        }
        term_child = -1;
    }
    if (term_master >= 0) {
        close(term_master);
        term_master = -1;
    }
}

static void term_pty_message(const char *text)
{
    term_feed(&term, "\n", 1);
    term_feed(&term, text, strlen(text));
    term_feed(&term, "\n", 1);
}

static int term_pty_start(const char *shell)
{
    if (term_master >= 0) return 0;

    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) { term_pty_message("[pty: posix_openpt failed]"); return -1; }
    if (grantpt(master) < 0 || unlockpt(master) < 0) {
        close(master);
        term_pty_message("[pty: grantpt/unlockpt failed]");
        return -1;
    }
    char slave_name[128];
    const char *name = ptsname(master);
    if (!name) { close(master); term_pty_message("[pty: ptsname failed]"); return -1; }
    snprintf(slave_name, sizeof slave_name, "%s", name);

    signal(SIGPIPE, SIG_IGN);

    pid_t pid = fork();
    if (pid < 0) {
        close(master);
        term_pty_message("[pty: fork failed]");
        return -1;
    }
    if (pid == 0) {
        if (setsid() < 0) _exit(126);
        int slave = open(slave_name, O_RDWR);
        if (slave < 0) _exit(126);
        ioctl(slave, TIOCSCTTY, 0);
        dup2(slave, STDIN_FILENO);
        dup2(slave, STDOUT_FILENO);
        dup2(slave, STDERR_FILENO);
        if (slave > STDERR_FILENO) close(slave);
        close(master);
        /* The UI ignores SIGPIPE; exec keeps SIG_IGN, so restore defaults
         * or `producer | head` pipelines in the shell never terminate. */
        signal(SIGPIPE, SIG_DFL);
        signal(SIGHUP, SIG_DFL);   /* the launcher may ignore it; jobs must see hangups */
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        setenv("TERM", "dumb", 1);
        execl(shell, "sh", "-i", (char *)NULL);
        _exit(127);
    }

    struct winsize size = { .ws_row = TERM_ROWS, .ws_col = TERM_COLS };
    ioctl(master, TIOCSWINSZ, &size);
    fcntl(master, F_SETFL, O_NONBLOCK);
    fcntl(master, F_SETFD, FD_CLOEXEC);
    term_master = master;
    term_child = pid;
    return 0;
}

/* Returns bytes consumed; feeds everything into the terminal buffer. */
static int term_pty_read(void)
{
    int total = 0;
    while (term_master >= 0 && total < 32768) {
        char buf[2048];
        ssize_t n = read(term_master, buf, sizeof buf);
        if (n > 0) {
            term_feed(&term, buf, (size_t)n);
#ifdef TERM_OUTPUT_HOOK
            TERM_OUTPUT_HOOK(buf, (size_t)n);   /* e.g. the optional control socket's output stream */
#endif
            total += (int)n;
            continue;
        }
        /* Linux reports a hung-up slave as EIO rather than EOF. */
        if (n == 0 || errno == EIO) {
            term_pty_message("[shell closed]");
            close(term_master);
            term_master = -1;
            break;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        if (errno == EINTR) continue;
        term_pty_message("[pty read failed]");
        close(term_master);
        term_master = -1;
        break;
    }
    if (term_child > 0) {
        int status;
        pid_t r = waitpid(term_child, &status, WNOHANG);
        if (r == term_child) {
            term_pty_message("[shell exited]");
            term_child = -1;
            if (term_master >= 0) { close(term_master); term_master = -1; }
        }
    }
    return total;
}

#ifdef TERM_TEST_ONLY
static int term_contains(const char *needle)
{
    for (int i = 0; i <= term.count; i++) {
        const char *line = term_line_at(&term, i);
        if (line && strstr(line, needle)) return 1;
    }
    return 0;
}
#endif

/* --------------------------------------------------------------- keys --- */

#ifndef TERM_TEST_ONLY
static int term_modifier(uint32_t key, uint32_t state)
{
    switch (key) {
        case 42: case 54: term_shift = !!state; return 1;
        case 29: case 97: term_ctrl = !!state; return 1;
        case 56: case 100: term_alt = !!state; return 1;
    }
    return 0;
}

/* US layout, mirrors key_character() in tvui-overview.h. */
static char term_key_char(uint32_t key)
{
    const char *row;
    char c = 0;
    if (key >= 16 && key <= 25) { row = "qwertyuiop"; c = row[key - 16]; }
    if (key >= 30 && key <= 38) { row = "asdfghjkl"; c = row[key - 30]; }
    if (key >= 44 && key <= 50) { row = "zxcvbnm"; c = row[key - 44]; }
    if (key >= 2 && key <= 11) { row = term_shift ? "!@#$%^&*()" : "1234567890"; return row[key - 2]; }
    if (c) return term_shift ? (char)(c - 'a' + 'A') : c;
    switch (key) {
        case 57: return ' '; case 12: return term_shift ? '_' : '-';
        case 13: return term_shift ? '+' : '='; case 53: return term_shift ? '?' : '/';
        case 52: return term_shift ? '>' : '.'; case 51: return term_shift ? '<' : ',';
        case 39: return term_shift ? ':' : ';'; case 40: return term_shift ? '"' : '\'';
        case 26: return term_shift ? '{' : '['; case 27: return term_shift ? '}' : ']';
        case 43: return term_shift ? '|' : '\\'; case 41: return term_shift ? '~' : '`';
    }
    return 0;
}

static int term_is_active(void)
{
    return term_active;
}

static void terminal_leave(void)
{
    term_pty_stop();
    term_active = 0;
}

static void terminal_enter(void)
{
    if (term_active) return;
    static const char intro[] =
        "Interactive /bin/sh on a PTY. BACK leaves the terminal.\n"
        "LEFT/RIGHT chooses a command; ENTER runs it. UP/DOWN scrolls.\n"
        "Typing on a USB keyboard switches to editing; F3 restores remote mode.\n\n";
    term_buffer_init(&term);
    term_feed(&term, intro, sizeof intro - 1);
    term_active = 1;
    term_remote = 1; term_preset = 0;
    term_shift = term_ctrl = term_alt = 0;
    term.offset = 0;
    if (term_pty_start("/bin/sh") < 0)
        term_pty_message("[no PTY; check /dev/ptmx on the TV]");
    dirty = 1;
}

static int terminal_tick(void)
{
    if (!term_active) return 0;
    return term_pty_read() > 0;
}

/* A foreground job (not the shell itself) owns the terminal. */
static int term_foreground_busy(void)
{
    if (term_master < 0 || term_child <= 0) return 0;
    pid_t fg = tcgetpgrp(term_master), shell = getpgid(term_child);
    return fg > 0 && shell > 0 && fg != shell;
}

static int terminal_key(uint32_t key, uint32_t state)
{
    if (term_modifier(key, state)) return 1;
    if (!state) return 1;

    /* Preserve the existing exit keys and return-to-overview behavior. */
    if (key == 102 || key == 172 || key == 116) {
        terminal_leave();
        running = 0;
        return 1;
    }
    if (key == 158 || key == 174 || key == 1) {
        terminal_leave();
        dirty = 1;
        return 1;
    }

    switch (key) {
        case 104: term_scroll_back(&term, TERM_ROWS - 1); dirty = 1; return 1;   /* PageUp */
        case 109: term_scroll_forward(&term, TERM_ROWS - 1); dirty = 1; return 1;/* PageDown */
        case 103: term_scroll_back(&term, 1); dirty = 1; return 1;               /* Up */
        case 108:                                                                /* Down */
            if (term.offset > 0) { term_scroll_forward(&term, 1); dirty = 1; }
            return 1;
        case 61: term_remote = !term_remote; dirty = 1; return 1;              /* F3 */
        case 105: case 106:                                                      /* Left/Right */
            if (term_remote) {
                term_preset = (term_preset + (key == 105 ? TERM_PRESET_COUNT - 1 : 1)) % TERM_PRESET_COUNT;
                dirty = 1;
            } else { term_pty_write(key == 105 ? "\x1b[D" : "\x1b[C", 3); term.offset = 0; }
            return 1;
        case 28: case 96:                                                        /* Enter */
            /* While a foreground program owns the terminal, Enter is passed
             * through; typing the preset into it would be wrong. */
            if (term_remote && !term_foreground_busy()) {
                term_pty_write("\x15", 1); /* clear any pending prompt input */
                term_pty_write(term_presets[term_preset], strlen(term_presets[term_preset]));
            }
            term_pty_write("\r", 1);
            term.offset = 0;
            dirty = 1;
            return 1;
        case 14: term_pty_write("\x7f", 1); term.offset = 0; return 1;           /* Backspace */
        case 15: term_pty_write("\t", 1); return 1;                              /* Tab */
        case 111: term_pty_write("\x1b[3~", 4); return 1;                        /* Delete */
        case 107: term_pty_write("\x1b[F", 3); return 1;                         /* End */
        case 110: return 1;                                                      /* Insert */
    }

    char c = term_key_char(key);
    if (!c) return 1;
    term_remote = 0;
    if (term_ctrl) {
        char lower = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        if (lower >= 'a' && lower <= 'z') c = (char)(lower - 'a' + 1);
        else if (c == '[') c = 27;
        else if (c == '\\') c = 28;
        else if (c == ']') c = 29;
        else if (c == '^') c = 30;
        else if (c == '_') c = 31;
        else return 1;
    }
    char out = c;
    term_pty_write(&out, 1);
    term.offset = 0;
    dirty = 1;
    return 1;
}

static void terminal_render(uint32_t *fb)
{
    fill_rect(fb, 0, 0, WIDTH, HEIGHT, C_BG);
    draw_text(fb, 90, 60, 4, "ROOT CONSOLE", C_FOCUS);

    char status[160];
    snprintf(status, sizeof status, "interactive /bin/sh%s%s",
             term_master >= 0 ? "  [running]" : "  [stopped]",
             term.offset ? "  [scrollback: DOWN to return]" : "");
    draw_text(fb, 90, 120, 2, status, C_DIM);

    int total = term_total_lines(&term);
    int first = total - TERM_ROWS - term.offset;
    if (first < 0) first = 0;
    int y = 168;
    for (int r = 0; r < TERM_ROWS; r++) {
        const char *line = term_line_at(&term, first + r);
        if (!line) break;
        draw_text(fb, 90, y + r * TERM_LINE_HEIGHT, TERM_TEXT_SCALE, line, C_TEXT);
    }

    if (term.offset == 0) {
        int row = total - 1 - first;
        if (row >= 0 && row < TERM_ROWS) {
            int x = 90 + term.cursor_col * 8 * TERM_TEXT_SCALE;
            int cy = y + row * TERM_LINE_HEIGHT + 8 * TERM_TEXT_SCALE;
            fill_rect(fb, x, cy, 8 * TERM_TEXT_SCALE, 3, C_FOCUS);
        }
    }

    if (term_remote) {
        char command[160];
        if (term_foreground_busy()) snprintf(command, sizeof command, "PROGRAM RUNNING: ENTER SENDS ENTER");
        else snprintf(command, sizeof command, "COMMAND: %s", term_presets[term_preset]);
        draw_text(fb, 90, HEIGHT - 120, 2, command, C_FOCUS);
        draw_text(fb, 90, HEIGHT - 65, 2,
            "LEFT/RIGHT: COMMAND   ENTER: RUN   UP/DOWN: SCROLL   BACK: LEAVE", C_DIM);
    } else {
        draw_text(fb, 90, HEIGHT - 120, 2, "KEYBOARD EDITING   F3: REMOTE COMMANDS", C_DIM);
        draw_text(fb, 90, HEIGHT - 65, 2,
            "BACK: LEAVE   HOME: EXIT   UP/DOWN + PGUP/PGDN: SCROLL", C_DIM);
    }
}
#endif /* TERM_TEST_ONLY */

#endif /* TVUI_TERMINAL_H */
