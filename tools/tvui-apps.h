/* App registry, bounded browser handoff, and read-only native Files app.
 * Depends only on the drawing helpers and the shared UI state above it. */
#include <dirent.h>
#include <sys/stat.h>
#include <limits.h>
#include "tvui-packages.h"

struct native_app {
    const char *id, *label, *description;
    int panel_id;
};
#define BUILTIN_APP_COUNT 6
static struct native_app app_catalog[BUILTIN_APP_COUNT + PKG_LIMIT] = {
    {"files", "FILES", "Browse folders and preview text files.", 5},
    {"browser", "INTERNET", "Open the installed Samsung browser. Leaves this interface.", 0},
    {"console", "CONSOLE", "Commands and system utilities.", 1},
    {"terminal", "TERMINAL", "Interactive shell with remote command shortcuts.", 1},
    {"network", "NETWORK", "Connection status and interface addresses.", 2},
    {"system", "SYSTEM", "Kernel and memory overview.", 3},
};
static int app_count = BUILTIN_APP_COUNT;
#define APP_COUNT app_count
static int terminal_launch_package(int package_index);
static void apps_load_packages(const char *directory)
{
    pkg_load(directory);
    app_count = BUILTIN_APP_COUNT;
    for (int p=0;p<installed_package_count;p++) {
        struct installed_package *value=&installed_packages[p];
        int duplicate=0;
        for (int i=0;i<app_count;i++) if (!strcmp(app_catalog[i].id,value->id)) duplicate=1;
        if (duplicate) continue;
        app_catalog[app_count++] = (struct native_app){
            value->id,value->name,value->description,1
        };
    }
}
static int app_focus;
static char app_notice[180] = "";
static pid_t browser_child;
static struct timespec browser_start;

/* Read-only Files panel: bounded model, toolbar, locations, previews.
 * State names (file_path, file_preview, file_preview_offset, ...) are kept. */
#include "files-workspace/files-app.h"

static void browser_open(void)
{
    if (browser_child) return;
    browser_child = fork();
    if (browser_child == 0) {
        setpgid(0, 0);
        /* Do not inherit the session output pipes into a long-lived browser. */
        int sink = open("/dev/null", O_RDWR);
        if (sink >= 0) { dup2(sink, 0); dup2(sink, 1); dup2(sink, 2); if (sink > 2) close(sink); }
        execl("/usr/bin/app_launcher", "app_launcher", "-u", "5001", "-s", "org.tizen.browser", (char *)NULL);
        _exit(127);
    }
    if (browser_child < 0) { browser_child = 0; snprintf(app_notice, sizeof app_notice, "Could not start browser: %s", strerror(errno)); return; }
    setpgid(browser_child, browser_child);
    clock_gettime(CLOCK_MONOTONIC, &browser_start);
    snprintf(app_notice, sizeof app_notice, "Opening Internet...");
}

static void apps_tick(void)
{
    if (!browser_child) return;
    int status = 0;
    pid_t result = waitpid(browser_child, &status, WNOHANG);
    if (result == browser_child) {
        browser_child = 0;
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            /* Release our fullscreen surface so the browser can take focus. */
            printf("APP_HANDOFF browser launch accepted\n"); fflush(stdout); running = 0;
        } else snprintf(app_notice, sizeof app_notice, "Browser launch failed. Press Enter to retry.");
        dirty = 1;
    } else if (result < 0) {
        browser_child = 0; snprintf(app_notice, sizeof app_notice, "Browser launcher status unavailable."); dirty = 1;
    } else {
        struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec - browser_start.tv_sec >= 8) {
            kill(-browser_child, SIGKILL); kill(browser_child, SIGKILL);
            waitpid(browser_child, NULL, 0); browser_child = 0;
            snprintf(app_notice, sizeof app_notice, "Browser launcher timed out."); dirty = 1;
        }
    }
}

static void apps_cleanup(void)
{
    if (browser_child) {
        kill(-browser_child, SIGKILL); kill(browser_child, SIGKILL);
        waitpid(browser_child, NULL, 0); browser_child = 0;
    }
}

static int apps_start(const char *id)
{
    if(gui_child) { snprintf(app_notice,sizeof app_notice,"Close the current app first.");return 0; }
    if (!strcmp(id, "apps")) { panel = 4; dirty = 1; return 1; }
    for (int i = 0; i < APP_COUNT; i++) if (!strcmp(id, app_catalog[i].id)) {
        app_focus = i;
        if (i >= BUILTIN_APP_COUNT) {
            for (int p=0;p<installed_package_count;p++)
                if (!strcmp(installed_packages[p].id,id)) {
                    int launched = terminal_launch_package(p);
                    dirty = 1; return launched;
                }
            return 0;
        }
        if (!app_catalog[i].panel_id) { panel = 4; browser_open(); }
        else { panel = app_catalog[i].panel_id; if (panel == 5 && !files_load(files_start_dir)) files_load("/"); if (!strcmp(id, "terminal")) terminal_enter(); }
        dirty = 1; return 1;
    }
    return 0;
}

static int apps_key(uint32_t key, uint32_t state)
{
    if (panel != 4 && panel != 5) return 0;
    if (!state) return 1;
    if (key == 102 || key == 172 || key == 116) { running = 0; return 1; }
    if (panel == 4) {
        if (key == 158 || key == 174 || key == 1) panel = 0;
        else if (!browser_child && (key == 103 || key == 105)) app_focus = (app_focus + APP_COUNT - 1) % APP_COUNT;
        else if (!browser_child && (key == 108 || key == 106)) app_focus = (app_focus + 1) % APP_COUNT;
        else if (!browser_child && (key == 28 || key == 96)) apps_start(app_catalog[app_focus].id);
    } else {
        files_key(key);
    }
    dirty = 1; return 1;
}

/* Shared wrapping for rendering and remote scroll limits. Every call consumes
 * input, including a newline, so even empty lines make bounded progress. */
static const char *apps_text_line(const char *text, char line[105])
{
    size_t used = 0;
    while (*text && *text != '\n' && used < 104) {
        unsigned char c = (unsigned char)*text++;
        line[used++] = c >= 32 && c < 127 ? (char)c : '?';
    }
    if (*text == '\n') text++;
    line[used] = 0;
    return text;
}

static int file_preview_lines(void)
{
    const char *text = file_text;
    char line[105]; int total = 0;
    while (*text) { text = apps_text_line(text, line); total++; }
    return total ? total : 1;
}

static void apps_text_at(uint32_t *fb, const char *text, int y, int max_lines, int skip)
{
    char line[105];
    while (*text && skip-- > 0) text = apps_text_line(text, line);
    for (int row = 0; row < max_lines && *text; row++) {
        text = apps_text_line(text, line);
        draw_text(fb, 90, y, 2, line, C_TEXT); y += 27;
    }
}

static void apps_text(uint32_t *fb, const char *text, int y, int max_lines)
{
    apps_text_at(fb, text, y, max_lines, 0);
}

static void apps_render(uint32_t *fb)
{
    fill_rect(fb, 0, 0, WIDTH, HEIGHT, C_BG);
    draw_text(fb, 90, 70, 4, panel == 4 ? "APPS" : "FILES", C_FOCUS);
    if (panel == 4) {
        int page_start = (app_focus / BUILTIN_APP_COUNT) * BUILTIN_APP_COUNT;
        if (APP_COUNT > BUILTIN_APP_COUNT) {
            char page[64];
            int last=page_start+BUILTIN_APP_COUNT;
            if (last>APP_COUNT) last=APP_COUNT;
            snprintf(page,sizeof page,"%d-%d OF %d",page_start+1,last,APP_COUNT);
            draw_text(fb,1400,85,2,page,C_DIM);
        }
        for (int i = page_start; i < APP_COUNT && i < page_start + BUILTIN_APP_COUNT; i++) {
            int y = 170 + (i-page_start) * 110, chosen = i == app_focus;
            fill_rect(fb, 75, y - 15, WIDTH - 150, 90, chosen ? C_FOCUS : C_PANEL);
            draw_text(fb, 100, y, 3, app_catalog[i].label, chosen ? C_ON_FOCUS : C_TEXT);
            draw_text(fb, 100, y + 38, 2, app_catalog[i].description, chosen ? C_ON_FOCUS : C_DIM);
        }
        draw_text(fb, 90, 800, 2, app_notice, C_TEXT);
        draw_text(fb, 90, HEIGHT - 65, 2, "ARROWS: CHOOSE   ENTER: OPEN   BACK: OVERVIEW   HOME: EXIT", C_DIM);
    } else {
        files_render(fb);
    }
}

static void apps_list(void)
{
    for (int i = 0; i < APP_COUNT; i++)
        printf("%s\t%s\t%s\n", app_catalog[i].id, app_catalog[i].label,
            app_catalog[i].panel_id ? "native" : "tizen-bridge");
}

static int apps_selftest(void)
{
    if (!files_load("/") || file_count < 1) return 1;
    char full[16];
    if (!files_join(full, sizeof full, "/", "opt") || strcmp(full, "/opt")) return 2;
    if (files_join(full, 3, "/", "opt")) return 3;
    for (int i = 1; i < file_count; i++)
        if (file_entry_compare(&file_entries[i-1], &file_entries[i]) > 0) return 4;
    if (apps_start("missing-app")) return 5;
    if (!apps_start("system") || panel != 3) return 6;
    panel = 0;
    printf("APPS_OK catalog=%d root_entries=%d path_bounds=OK sorting=OK\n", APP_COUNT, file_count);
    apps_list();
    return 0;
}
