/*
 * appctl-tvui.h — adapter from the AUC1 control protocol to the existing
 * AU8000 UI: the real PTY terminal (tvui-terminal.h) and app catalog
 * (tvui-apps.h). No second shell subsystem: commands go through
 * term_pty_write() into the same interactive shell the TV screen shows.
 *
 * Include after tvui-terminal.h. Before including tvui-terminal.h, the
 * includer defines TERM_OUTPUT_HOOK(b, n) as appctl_tvui_observe(b, n) so
 * that every byte the shell produces is also appended to the output stream.
 *
 * Output model: an absolute byte offset counts all PTY output since start.
 * The newest APPCTL_TVUI_RING bytes are kept. SUBMIT returns the offset at
 * the moment of submission, so "output since that offset" is exactly the
 * output produced after the command was submitted (it starts with the
 * shell's echo of the command). OUTPUT reports when requested bytes are no
 * longer retained. Nothing here infers an exit status.
 */
#ifndef APPCTL_TVUI_H
#define APPCTL_TVUI_H

#include "appctl.h"
#include <termios.h>

#define APPCTL_TVUI_RING        65536
#define APPCTL_TVUI_MAX_COMMAND 2048
#define APPCTL_OUTPUT_HEADER    24

static unsigned char appctl_ring[APPCTL_TVUI_RING];
static uint64_t appctl_out_total;          /* bytes observed since start */
static unsigned long appctl_tvui_ticks;    /* main-loop iterations, for liveness checks */

static void appctl_tvui_observe(const char *buf, size_t n)
{
    for (size_t i = 0; i < n; i++)
        appctl_ring[(appctl_out_total + i) % APPCTL_TVUI_RING] = (unsigned char)buf[i];
    appctl_out_total += n;
}

static uint64_t appctl_out_oldest(void)
{
    return appctl_out_total > APPCTL_TVUI_RING ? appctl_out_total - APPCTL_TVUI_RING : 0;
}

static void appctl_wr64(unsigned char *p, uint64_t v)
{
    appctl_wr32(p, (uint32_t)v);
    appctl_wr32(p + 4, (uint32_t)(v >> 32));
}

static uint64_t appctl_rd64(const unsigned char *p)
{
    return (uint64_t)appctl_rd32(p) | (uint64_t)appctl_rd32(p + 4) << 32;
}

/* Foreground process group of the PTY differs from the shell's own group
 * while a foreground job runs (job control). Returns that pgid, else 0. */
static pid_t appctl_tvui_busy(void)
{
    if (term_master < 0 || term_child <= 0) return 0;
    pid_t fg = tcgetpgrp(term_master), shell = getpgid(term_child);
    return fg > 0 && shell > 0 && fg != shell ? fg : 0;
}

static const char *appctl_tvui_panel_name(void)
{
    static const char *names[] = {"overview", "console", "network", "system", "apps", "files"};
    if (panel == 1 && term_is_active()) return "terminal";
    return panel >= 0 && panel <= 5 ? names[panel] : "unknown";
}

/* Appends key=value with control characters replaced, bounded by cap. */
static size_t appctl_kv(unsigned char *out, size_t used, size_t cap, const char *key, const char *value)
{
    int n = snprintf((char *)out + used, cap - used, "%s=", key);
    if (n < 0 || (size_t)n >= cap - used) return used;
    used += (size_t)n;
    for (const unsigned char *v = (const unsigned char *)value; *v && used + 2 < cap; v++)
        out[used++] = *v >= 32 && *v < 127 ? *v : '?';
    if (used + 1 < cap) out[used++] = '\n';
    return used;
}

static size_t appctl_kvn(unsigned char *out, size_t used, size_t cap, const char *key, unsigned long long v)
{
    char num[32];
    snprintf(num, sizeof num, "%llu", v);
    return appctl_kv(out, used, cap, key, num);
}

static void appctl_status(struct appctl_reply *r)
{
    size_t u = 0, cap = 4096;
    unsigned char *o = r->data;
    u = appctl_kvn(o, u, cap, "version", APPCTL_VERSION);
    u = appctl_kv(o, u, cap, "panel", appctl_tvui_panel_name());
    u = appctl_kvn(o, u, cap, "direct_input_requested", (unsigned)direct_input);
    u = appctl_kvn(o, u, cap, "direct_input_active", (unsigned)direct_active);
    u = appctl_kvn(o, u, cap, "direct_gui_handoff", (unsigned)direct_gui_handoff);
    u = appctl_kvn(o,u,cap,"keyboard_focus",(unsigned)kbd_focus);
    u = appctl_kvn(o,u,cap,"direct_keys_unfocused",direct_keys_unfocused);
    u = appctl_kvn(o,u,cap,"app_shortcuts_requested",(unsigned)block_app_shortcuts);
    u = appctl_kvn(o,u,cap,"app_shortcuts_reply_mask",shortcut_reply_mask);
    u = appctl_kvn(o,u,cap,"app_shortcuts_blocked_mask",shortcut_grab_mask);
    u = appctl_kvn(o,u,cap,"app_shortcuts_ignored",shortcut_events);
    u = appctl_kvn(o,u,cap,"gui_running",gui_child>0);
    u = appctl_kv(o,u,cap,"gui_app",gui_app_id);
    u = appctl_kvn(o,u,cap,"gui_has_exit_status",(unsigned)gui_have_status);
    u = appctl_kvn(o,u,cap,"gui_exit_status",(unsigned)gui_last_status);
    u = appctl_kv(o, u, cap, "direct_input_path", direct_path);
    u = appctl_kvn(o, u, cap, "direct_key_events", direct_key_events);
    u = appctl_kvn(o, u, cap, "wayland_keys_ignored", wayland_keys_ignored);
    u = appctl_kvn(o, u, cap, "panel_id", (unsigned)panel);
    u = appctl_kv(o, u, cap, "app_focus", app_catalog[app_focus].id);
    u = appctl_kvn(o, u, cap, "terminal_active", (unsigned)term_is_active());
    u = appctl_kvn(o, u, cap, "terminal_running", term_master >= 0);
    u = appctl_kvn(o, u, cap, "shell_pid", term_child > 0 ? (unsigned)term_child : 0);
    u = appctl_kvn(o, u, cap, "foreground_busy", appctl_tvui_busy() != 0);
    u = appctl_kvn(o, u, cap, "remote_mode", (unsigned)term_remote);
    u = appctl_kv(o, u, cap, "remote_preset", term_presets[term_preset]);
    u = appctl_kvn(o, u, cap, "output_offset", appctl_out_total);
    u = appctl_kvn(o, u, cap, "output_oldest", appctl_out_oldest());
    char path[201];
    snprintf(path, sizeof path, "%s", file_path);
    u = appctl_kv(o, u, cap, "files_path", path);
    u = appctl_kvn(o, u, cap, "files_preview", (unsigned)file_preview);
    u = appctl_kvn(o, u, cap, "files_preview_offset", (unsigned)file_preview_offset);
    u = appctl_kvn(o, u, cap, "browser_launching", browser_child > 0);
    u = appctl_kv(o, u, cap, "notice", app_notice);
    u = appctl_kvn(o, u, cap, "frames", frames_committed);
    u = appctl_kvn(o, u, cap, "loop_ticks", appctl_tvui_ticks);
    u = appctl_kvn(o, u, cap, "requests", appctl.requests);
    r->len = (uint32_t)u;
    r->result = APPCTL_OK;
}

static int appctl_valid_id(const unsigned char *p, uint32_t len)
{
    if (len < 1 || len > 40 || p[0]=='-' || p[len-1]=='-') return 0;
    for (uint32_t i=0;i<len;i++)
        if (!((p[i]>='a'&&p[i]<='z') || (p[i]>='0'&&p[i]<='9') || p[i]=='-')) return 0;
    return 1;
}

static int appctl_open(uint32_t flags, const unsigned char *p, uint32_t len, struct appctl_reply *r)
{
    char id[41];
    if (!appctl_valid_id(p, len)) { r->result = APPCTL_BAD_PAYLOAD; return 0; }
    memcpy(id, p, len); id[len] = 0;
    int known = !strcmp(id, "overview") || !strcmp(id, "apps");
    for (int i = 0; i < APP_COUNT; i++) if (!strcmp(id, app_catalog[i].id)) known = 1;
    if (!known) { r->result = APPCTL_UNKNOWN_APP; return 0; }
    if (gui_child) { r->result=APPCTL_BUSY; return 0; }
    if (browser_child) {               /* a browser handoff is in progress; do not race it */
        r->result = APPCTL_BUSY;
        r->len = (uint32_t)snprintf((char *)r->data, 64, "reason=browser_launching\n");
        return 0;
    }
    if (term_is_active() && strcmp(id, "terminal")) {
        /* Console and Terminal share panel 1; leaving the shell is required to
         * show another app, exactly as BACK does on the remote. */
        pid_t fg = appctl_tvui_busy();
        if (fg && !(flags & APPCTL_F_FORCE)) {
            r->result = APPCTL_BUSY;
            r->len = (uint32_t)snprintf((char *)r->data, 64, "foreground_pgid=%d\n", (int)fg);
            return 0;
        }
        terminal_leave();
    }
    if (!strcmp(id, "overview")) { panel = 0; dirty = 1; }
    else if (!apps_start(id)) { r->result = APPCTL_INTERNAL; return 1; }
    r->result = APPCTL_OK;
    r->len = (uint32_t)snprintf((char *)r->data, 128, "opened=%s\npanel=%s\n", id, appctl_tvui_panel_name());
    return 1;
}

static int appctl_submit(uint32_t flags, const unsigned char *p, uint32_t len, struct appctl_reply *r)
{
    if (len < 1 || len > APPCTL_TVUI_MAX_COMMAND || memchr(p, 0, len)) {
        r->result = APPCTL_BAD_PAYLOAD;
        r->len = (uint32_t)snprintf((char *)r->data, 96, "reason=%s\n",
                                    len < 1 ? "empty" : len > APPCTL_TVUI_MAX_COMMAND ? "too_long" : "nul_byte");
        return 0;
    }
    if (gui_child) { r->result=APPCTL_BUSY; return 0; }
    if (browser_child) { r->result = APPCTL_BUSY; r->len = (uint32_t)snprintf((char *)r->data, 64, "reason=browser_launching\n"); return 0; }
    int changed = 0;
    if (term_is_active() && term_master < 0) {
        if (!(flags & APPCTL_F_RESTART)) {
            r->result = APPCTL_NO_TERMINAL;
            r->len = (uint32_t)snprintf((char *)r->data, 64, "reason=shell_exited\n");
            return 0;
        }
        terminal_leave();
    }
    if (!term_is_active()) { apps_start("terminal"); changed = 1; }
    else if (panel != 1) {
        panel = 1;
        for (int i = 0; i < APP_COUNT; i++) if (!strcmp(app_catalog[i].id, "terminal")) app_focus = i;
        changed = 1;
    }
    if (term_master < 0) {
        r->result = APPCTL_NO_TERMINAL;
        r->len = (uint32_t)snprintf((char *)r->data, 64, "reason=pty_unavailable\n");
        return 1;
    }
    pid_t fg = appctl_tvui_busy();
    if (fg && !(flags & APPCTL_F_FORCE)) {
        r->result = APPCTL_BUSY;
        r->len = (uint32_t)snprintf((char *)r->data, 64, "foreground_pgid=%d\n", (int)fg);
        return changed;
    }
    uint64_t offset = appctl_out_total;
    /* ^U clears half-typed shell input, as the remote presets do; never sent
     * into a forced foreground program. The text itself is written verbatim. */
    int ok = 1;
    if (!fg && !(flags & APPCTL_F_NO_CLEAR)) ok = term_pty_write("\x15", 1) == 0;
    if (ok) ok = term_pty_write((const char *)p, len) == 0;
    if (ok) ok = term_pty_write("\r", 1) == 0;
    term.offset = 0;
    dirty = 1;
    if (!ok) { r->result = APPCTL_WRITE_FAILED; return 1; }
    r->result = APPCTL_OK;
    r->len = (uint32_t)snprintf((char *)r->data, 160, "submitted=1\noutput_offset=%llu\nbytes=%u\nforced=%d\n",
                                (unsigned long long)offset, (unsigned)len, fg != 0);
    return 1;
}

static void appctl_output(const unsigned char *p, uint32_t len, struct appctl_reply *r)
{
    if (len != 12) { r->result = APPCTL_BAD_PAYLOAD; return; }
    uint64_t since = appctl_rd64(p);
    uint32_t max = appctl_rd32(p + 8);
    uint32_t cap = APPCTL_MAX_REPLY - APPCTL_OUTPUT_HEADER;
    if (!max || max > cap) max = cap;
    if (since > appctl_out_total) { r->result = APPCTL_BAD_PAYLOAD; return; }
    uint64_t start = since, oldest = appctl_out_oldest();
    uint32_t lost = 0;
    if (start < oldest) { start = oldest; lost = 1; }
    uint64_t end = appctl_out_total;
    if (end - start > max) end = start + max;
    appctl_wr64(r->data, start);
    appctl_wr64(r->data + 8, end);
    appctl_wr32(r->data + 16, lost | (end < appctl_out_total ? 2u : 0u)); /* bit0 lost, bit1 more */
    appctl_wr32(r->data + 20, 0);
    for (uint64_t i = start; i < end; i++)
        r->data[APPCTL_OUTPUT_HEADER + (i - start)] = appctl_ring[i % APPCTL_TVUI_RING];
    r->len = APPCTL_OUTPUT_HEADER + (uint32_t)(end - start);
    r->result = APPCTL_OK;
}

static void appctl_screen(const unsigned char *p, uint32_t len, struct appctl_reply *r)
{
    uint32_t want = TERM_ROWS;
    if (len == 4) want = appctl_rd32(p);
    else if (len) { r->result = APPCTL_BAD_PAYLOAD; return; }
    if (want < 1 || want > TERM_LINES + 1) { r->result = APPCTL_BAD_PAYLOAD; return; }
    int total = term_total_lines(&term), first = total - (int)want;
    if (first < 0) first = 0;
    size_t u = 0;
    for (int i = first; i < total; i++) {
        const char *line = term_line_at(&term, i);
        for (const unsigned char *c = (const unsigned char *)line; c && *c && u + 2 < APPCTL_MAX_REPLY; c++)
            r->data[u++] = *c >= 32 && *c < 127 ? *c : '?';
        if (u + 1 < APPCTL_MAX_REPLY) r->data[u++] = '\n';
    }
    r->len = (uint32_t)u;
    r->result = APPCTL_OK;
}

static int appctl_dispatch(uint32_t op, uint32_t flags, const unsigned char *payload, uint32_t len,
                           struct appctl_reply *r)
{
    r->len = 0;
    switch (op) {
    case APPCTL_OP_STATUS:
        if (len) { r->result = APPCTL_BAD_PAYLOAD; return 0; }
        appctl_status(r); return 0;
    case APPCTL_OP_SUBMIT:
        return appctl_submit(flags, payload, len, r);
    case APPCTL_OP_OUTPUT:
        appctl_output(payload, len, r); return 0;
    case APPCTL_OP_INTERRUPT: {
        if(gui_child) { kill(-gui_child,SIGINT); r->result=APPCTL_OK; return 0; }
        if (len) { r->result = APPCTL_BAD_PAYLOAD; return 0; }
        if (term_master < 0) { r->result = APPCTL_NO_TERMINAL; return 0; }
        pid_t fg = appctl_tvui_busy();
        r->result = term_pty_write("\x03", 1) == 0 ? APPCTL_OK : APPCTL_WRITE_FAILED;
        r->len = (uint32_t)snprintf((char *)r->data, 96, "interrupt_sent=%d\nforeground_busy_before=%d\n",
                                    r->result == APPCTL_OK, fg != 0);
        return 0;
    }
    case APPCTL_OP_OPEN:
        return appctl_open(flags, payload, len, r);
    case APPCTL_OP_SCREEN:
        appctl_screen(payload, len, r); return 0;
    default:
        r->result = APPCTL_BAD_OP; return 0;
    }
}

#endif /* APPCTL_TVUI_H */
