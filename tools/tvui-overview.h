/* Native overview panels and bounded local command console. */
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "tvui-apps.h"
#include "system-panels/syspanels-ui.h"

static const char *presets[] = {"uname -a", "uptime", "free -m", "df -h /opt", "cat /proc/net/wireless"};
static char command_line[256] = "uname -a";
static char console_output[8192] = "Enter runs a command. Left/Right chooses a preset.\nA USB keyboard can edit commands. Commands run as root.\nEach command is limited to four seconds.";
static int preset_index, editing, shift_down;

static void console_run(void)
{
    int p[2];
    if (pipe(p)) { snprintf(console_output, sizeof console_output, "pipe: %s", strerror(errno)); return; }
    pid_t child = fork();
    if (child == 0) {
        setpgid(0, 0);
        close(p[0]);
        dup2(p[1], STDOUT_FILENO); dup2(p[1], STDERR_FILENO); close(p[1]);
        execl("/bin/sh", "sh", "-c", command_line, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (child < 0) { close(p[0]); snprintf(console_output, sizeof console_output, "fork: %s", strerror(errno)); return; }
    setpgid(child, child);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    size_t used = 0;
    int status = 0, reaped = 0, eof = 0, expired = 0;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    while (!eof || !reaped) {
        char chunk[512];
        ssize_t n = read(p[0], chunk, sizeof chunk);
        if (n > 0) {
            for (ssize_t i = 0; i < n && used < sizeof console_output - 128; ++i) {
                unsigned char c = (unsigned char)chunk[i];
                if (c == '\n' || (c >= 32 && c < 127)) console_output[used++] = (char)c;
                else if (c == '\t') console_output[used++] = ' ';
            }
        } else if (n == 0) eof = 1;
        if (!reaped && waitpid(child, &status, WNOHANG) == child) reaped = 1;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec - start.tv_sec >= 4) { expired = 1; break; }
        if (eof && reaped) break;
        struct pollfd f = {p[0], POLLIN, 0};
        poll(&f, 1, 30);
    }
    close(p[0]);
    if (expired) { kill(-child, SIGKILL); kill(child, SIGKILL); }
    if (!reaped) waitpid(child, &status, 0);
    console_output[used] = 0;
    snprintf(console_output + used, sizeof console_output - used, "\n[%s %d]",
        expired ? "time limit" : "exit", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
}

static char key_character(uint32_t key)
{
    const char *row;
    char c = 0;
    if (key >= 16 && key <= 25) { row = "qwertyuiop"; c = row[key - 16]; }
    if (key >= 30 && key <= 38) { row = "asdfghjkl"; c = row[key - 30]; }
    if (key >= 44 && key <= 50) { row = "zxcvbnm"; c = row[key - 44]; }
    if (key >= 2 && key <= 11) { row = shift_down ? "!@#$%^&*()" : "1234567890"; return row[key - 2]; }
    if (c) return shift_down ? (char)(c - 'a' + 'A') : c;
    switch (key) {
        case 57: return ' '; case 12: return shift_down ? '_' : '-';
        case 13: return shift_down ? '+' : '='; case 53: return shift_down ? '?' : '/';
        case 52: return shift_down ? '>' : '.'; case 51: return shift_down ? '<' : ',';
        case 39: return shift_down ? ':' : ';'; case 40: return shift_down ? '"' : '\'';
        case 26: return shift_down ? '{' : '['; case 27: return shift_down ? '}' : ']';
        case 43: return shift_down ? '|' : '\\'; case 41: return shift_down ? '~' : '`';
    }
    return 0;
}

static int overview_key(uint32_t key, uint32_t state)
{
    if (key == 42 || key == 54) { shift_down = !!state; return 1; }
    if (!panel) return 0;
    if (apps_key(key, state)) return 1;
    if (!state) return 1;
    if (key == 158 || key == 174 || key == 1) { panel = 0; dirty = 1; return 1; }
    if (key == 102 || key == 172 || key == 116) { running = 0; return 1; }
    if (panel == 2 || panel == 3) { sysp_key(key); dirty = 1; return 1; }
    if (panel != 1) return 1;
    if (key == 105 || key == 106 || key == 103 || key == 108) {
        preset_index = (preset_index + ((key == 105 || key == 103) ? 4 : 1)) % 5;
        snprintf(command_line, sizeof command_line, "%s", presets[preset_index]); editing = 0;
    } else if (key == 28 || key == 96) {
        console_run(); editing = 0;
    } else if (key == 14) {
        size_t n = strlen(command_line); if (n) command_line[n-1] = 0; editing = 1;
    } else {
        char c = key_character(key);
        if (c) {
            if (!editing) command_line[0] = 0;
            size_t n = strlen(command_line);
            if (n < sizeof command_line - 1) { command_line[n] = c; command_line[n+1] = 0; }
            editing = 1;
        }
    }
    dirty = 1;
    return 1;
}

static void panel_lines(uint32_t *fb, const char *text, int y)
{
    char line[101]; size_t n = 0;
    for (const char *p = text; ; ++p) {
        if (*p == '\n' || !*p || n == 100) {
            line[n] = 0;
            draw_text(fb, 90, y, 2, line, C_TEXT); y += 26; n = 0;
            /* Stop before a 16 px row would reach the hint row at HEIGHT-110. */
            if (!*p || y + 16 > HEIGHT - 114) break;
            if (*p == '\n') continue;
        }
        line[n++] = *p;
    }
}

static void render_overview(uint32_t *fb)
{
    if (panel >= 4) { apps_render(fb); return; }
    static const char *titles[] = {"", "ROOT CONSOLE", "NETWORK", "SYSTEM", "APP PORTING"};
    fill_rect(fb, 0, 0, WIDTH, HEIGHT, C_BG);
    draw_text(fb, 90, 70, 4, titles[panel], C_FOCUS);
    draw_text(fb, 90, HEIGHT - 65, 2, "BACK: OVERVIEW    HOME: EXIT", C_DIM);
    if (panel == 1) {
        /* Show the end of a long typed command (where editing happens) so the
         * prompt fits in 108 columns instead of running off the screen. */
        size_t cmd_len = strlen(command_line);
        const char *shown_cmd = cmd_len > 100 ? command_line + cmd_len - 100 : command_line;
        char prompt[280]; snprintf(prompt, sizeof prompt, "au8000# %s", shown_cmd);
        draw_text(fb, 90, 145, 2, prompt, C_WHITE);
        panel_lines(fb, console_output, 205);
        draw_text(fb, 90, HEIGHT - 110, 2, "ARROWS: PRESET   ENTER: RUN   USB KEYBOARD: EDIT", C_DIM);
    } else if (panel == 2 || panel == 3) {
        sysp_render(fb);
    } else {
        panel_lines(fb, "First app target: terminal and system utilities.\n\nWorking: static ARMv7 Linux executables via loader.\nWorking: native Wayland rendering and remote input.\nWorking: current Wi-Fi connection through host kernel.\n\nNot yet: general dynamic libraries or distro packages.\nUnsigned child executables still require the loader.\nPorts must account for this boundary.\n\nNo app store or package manager installed.", 170);
    }
}
