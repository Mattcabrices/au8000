/*
 * syspanels-ui.h - native System (panel 3) and Network (panel 2) panels for
 * the AU8000 TV UI (A2). Included once from tools/tvui-overview.h inside the
 * single tvui-prototype.c translation unit; uses its panel, dirty,
 * fill_rect(), draw_text(), WIDTH/HEIGHT and C_* palette.
 *
 * Data comes from the in-process collector in sysdata.c (derived from
 * tools/core-utils/au-system.c). Refresh happens only in sysp_tick(), which
 * the main loop calls once per iteration; rendering only reads the last
 * completed (stable) snapshot and pre-built text lines.
 *   - Work is done only while panel 2 or 3 is shown; leaving the panel
 *     abandons any process pass (closes the /proc handle).
 *   - Network: one full collection per >= SYSP_NET_PERIOD_MS.
 *   - System: a new pass starts >= SYSP_SYS_PERIOD_MS after the previous
 *     one started, and each tick examines at most SYSP_PROCS_PER_TICK
 *     processes and stops after SYSP_TICK_BUDGET_US, so input, IPC and
 *     Wayland events keep being served between steps.
 * Read-only monitor: no process signals, no network changes.
 *
 * Keys on these panels (Back/Home handled by overview_key as before):
 *   Up/Down       scroll one row      Left/Right, PgUp/PgDn  scroll a page
 *   Enter/OK      System: cycle process sort (CPU, memory, PID)
 */
#ifndef AU_SYSPANELS_UI_H
#define AU_SYSPANELS_UI_H

#define SYSDATA_API static __attribute__((unused))
#include "sysdata.c"

#define SYSP_SYS_PERIOD_MS   2000u
#define SYSP_NET_PERIOD_MS   1000u
#define SYSP_PROCS_PER_TICK  64u
#define SYSP_TICK_BUDGET_US  8000u
#define SYSP_COLS            104       /* 16 px cells from x=90; keeps clear of the scroll bar */
#define SYSP_ROW_H           26
#define SYSP_TOP             140
#define SYSP_BOTTOM          (HEIGHT - 124)   /* last row ends above the hint row at HEIGHT-110 */
#define SYSP_NET_LINES       640
#define SYSP_SYS_HEAD        7

struct sysp_line { char t[SYSP_COLS + 1]; uint32_t c; };

static struct sp_sampler sysp_sampler;
static struct sp_system sysp_sys;
static struct sp_network sysp_net;
static int sysp_ready, sysp_have_sys, sysp_have_net;
static uint64_t sysp_net_at;
static const char *sysp_root;           /* NULL = live; tests/previews may point at a fixture */
static int sysp_sort;                   /* 0 CPU, 1 memory, 2 PID */
static int sysp_scroll_sys, sysp_scroll_net;
static uint16_t sysp_order[SP_PROC_MAX];
static struct sysp_line sysp_head[SYSP_SYS_HEAD];
static struct sysp_line sysp_body[SP_PROC_MAX + 8];
static int sysp_nbody;
static struct sysp_line sysp_netl[SYSP_NET_LINES];
static int sysp_nnet, sysp_net_dropped;

static const char *const sysp_sort_names[] = {"CPU", "MEMORY", "PID"};

static void sysp_set(struct sysp_line *l, uint32_t c, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void sysp_set(struct sysp_line *l, uint32_t c, const char *fmt, ...)
{
    char tmp[256];
    va_list ap; va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    sp_sanitize(l->t, sizeof l->t, tmp);
    l->c = c;
}

#define SYSP_NET(c, ...) do { \
        if (sysp_nnet < SYSP_NET_LINES) sysp_set(&sysp_netl[sysp_nnet++], (c), __VA_ARGS__); \
        else sysp_net_dropped++; } while (0)

static int sysp_rows_sys(void) { return (SYSP_BOTTOM - (SYSP_TOP + (SYSP_SYS_HEAD + 1) * SYSP_ROW_H)) / SYSP_ROW_H; }
static int sysp_rows_net(void) { return (SYSP_BOTTOM - SYSP_TOP) / SYSP_ROW_H; }

static void sysp_clamp(void)
{
    int m = sysp_nbody - sysp_rows_sys(); if (m < 0) m = 0;
    if (sysp_scroll_sys > m) sysp_scroll_sys = m;
    if (sysp_scroll_sys < 0) sysp_scroll_sys = 0;
    m = sysp_nnet - sysp_rows_net(); if (m < 0) m = 0;
    if (sysp_scroll_net > m) sysp_scroll_net = m;
    if (sysp_scroll_net < 0) sysp_scroll_net = 0;
}

/* ------------------------------------------------------- System lines --- */

static int sysp_cmp_order(const void *a, const void *b)
{
    const struct sp_proc *x = &sysp_sys.procs[*(const uint16_t *)a], *y = &sysp_sys.procs[*(const uint16_t *)b];
    if (sysp_sort == 0 && x->cpu_permille != y->cpu_permille) return x->cpu_permille < y->cpu_permille ? 1 : -1;
    if (sysp_sort == 1) {
        uint64_t rx = x->rss_bytes.ok ? x->rss_bytes.v + 1 : 0, ry = y->rss_bytes.ok ? y->rss_bytes.v + 1 : 0;
        if (rx != ry) return rx < ry ? 1 : -1;
    }
    return (x->pid > y->pid) - (x->pid < y->pid);
}

static void sysp_build_sys(void)
{
    const struct sp_system *y = &sysp_sys;
    char a[40], b[40], c[40], d[40];
    if (y->uname_ok) sysp_set(&sysp_head[0], C_TEXT, "Kernel    %s %s %s        Uptime %s", y->sysname, y->release, y->machine, sp_fmt_uptime(y->uptime_ms, a, sizeof a));
    else sysp_set(&sysp_head[0], C_DIM, "Kernel    n/a        Uptime %s", sp_fmt_uptime(y->uptime_ms, a, sizeof a));
    sysp_set(&sysp_head[1], C_TEXT, "CPU       %s busy%s    Load %s %s %s    Tasks %s runnable / %s",
             sp_fmt_permille(y->cpu_permille, a, sizeof a), y->cpu_reset ? " (counter reset)" : "",
             y->load_ok ? y->load[0] : "n/a", y->load_ok ? y->load[1] : "", y->load_ok ? y->load[2] : "",
             sp_fmt_u64(y->tasks_runnable, b, sizeof b), sp_fmt_u64(y->tasks_total, c, sizeof c));
    char used[24] = "n/a";
    if (y->mem_total.ok && y->mem_avail.ok && y->mem_total.v && y->mem_avail.v <= y->mem_total.v)
        snprintf(used, sizeof used, "%d%% used", (int)((y->mem_total.v - y->mem_avail.v) * 100 / y->mem_total.v));
    sysp_set(&sysp_head[2], y->mem_total.ok ? C_TEXT : C_DIM, "Memory    %s available of %s (%s)    Free %s",
             sp_fmt_bytes(y->mem_avail, a, sizeof a), sp_fmt_bytes(y->mem_total, b, sizeof b), used, sp_fmt_bytes(y->mem_free, c, sizeof c));
    sysp_set(&sysp_head[3], C_TEXT, "          Cached %s    Buffers %s    Swap %s free of %s",
             sp_fmt_bytes(y->cached, a, sizeof a), sp_fmt_bytes(y->buffers, b, sizeof b),
             sp_fmt_bytes(y->swap_free, c, sizeof c), sp_fmt_bytes(y->swap_total, d, sizeof d));
    if (y->proc_dir_status != SP_SRC_OK)
        sysp_set(&sysp_head[4], C_DIM, "Processes unavailable: /proc %s", sp_src_name(y->proc_dir_status));
    else
        sysp_set(&sysp_head[4], C_TEXT, "Processes %u: %u running, %u sleeping, %u disk, %u zombie, %u stopped, %u other",
                 y->proc_seen, y->n_running, y->n_sleeping, y->n_disk, y->n_zombie, y->n_stopped, y->n_other);
    sysp_set(&sysp_head[5], C_DIM, "          listed %u, exited during scan %u, denied %u, malformed %u, not listed %u%s",
             y->nproc, y->proc_vanished, y->proc_denied, y->proc_malformed, y->proc_omitted, y->proc_scan_truncated ? ", scan cut" : "");
    if (y->nwarn) sysp_set(&sysp_head[6], C_FOCUS, "Note: %s%s", y->warn[0], y->nwarn > 1 ? " (+more)" : "");
    else sysp_set(&sysp_head[6], C_DIM, "Read-only monitor. Sample %u, refresh every %u s.", y->seq, SYSP_SYS_PERIOD_MS / 1000);

    for (uint32_t i = 0; i < y->nproc; i++) sysp_order[i] = (uint16_t)i;
    qsort(sysp_order, y->nproc, sizeof sysp_order[0], sysp_cmp_order);
    sysp_nbody = 0;
    for (uint32_t i = 0; i < y->nproc; i++) {
        const struct sp_proc *p = &y->procs[sysp_order[i]];
        char pp[16] = "n/a";
        if (p->ppid >= 0) snprintf(pp, sizeof pp, "%d", (int)p->ppid);
        sysp_set(&sysp_body[sysp_nbody++], p->state == 'R' ? C_WHITE : C_TEXT, "%7d %7s  %c %7s %10s %5s  %s",
                 (int)p->pid, pp, p->state, sp_fmt_permille(p->cpu_permille, a, sizeof a),
                 sp_fmt_bytes(p->rss_bytes, b, sizeof b), sp_fmt_u64(p->threads, c, sizeof c), p->name);
    }
    if (!y->nproc) sysp_set(&sysp_body[sysp_nbody++], C_DIM, "No processes could be read.");
    sysp_clamp();
}

/* ------------------------------------------------------ Network lines --- */

static void sysp_build_net(void)
{
    const struct sp_network *N = &sysp_net;
    char a[40], b[40], c[40], d[40];
    sysp_nnet = 0; sysp_net_dropped = 0;
    if (N->dev_status != SP_SRC_OK)
        SYSP_NET(C_FOCUS, "Interface counters unavailable: /proc/net/dev %s", sp_src_name(N->dev_status));
    SYSP_NET(C_FOCUS, "INTERFACES (%u%s)", N->nif, N->if_omit ? ", more not listed" : "");
    for (uint32_t i = 0; i < N->nif; i++) {
        const struct sp_iface *I = &N->ifs[i];
        char st[24];
        snprintf(st, sizeof st, "%s", I->operstate[0] ? I->operstate : "state n/a");
        for (char *p = st; *p; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
        char idx[24] = "n/a", mtu[24] = "n/a";
        if (I->ifindex.ok) snprintf(idx, sizeof idx, "%llu", (unsigned long long)I->ifindex.v);
        if (I->mtu.ok) snprintf(mtu, sizeof mtu, "%llu", (unsigned long long)I->mtu.v);
        int up = I->flags.ok && (I->flags.v & SP_IFF_UP);
        SYSP_NET(C_WHITE, "%-12s %-9s %s  carrier %s  index %s  mtu %s  mac %s", I->name, st,
                 !I->flags.ok ? "admin n/a" : up ? "admin up" : "admin down",
                 I->carrier < 0 ? "n/a" : I->carrier ? "yes" : "no", idx, mtu, I->mac[0] ? I->mac : "n/a");
        SYSP_NET(C_TEXT, "    RX %-13s total %-11s packets %s  errors %s  dropped %s%s",
                 sp_fmt_rate(I->rx_bps, a, sizeof a), sp_fmt_bytes(I->rx_bytes, b, sizeof b),
                 sp_fmt_u64(I->rx_packets, c, sizeof c), sp_fmt_u64(I->rx_errs, d, sizeof d),
                 sp_fmt_u64(I->rx_drop, st, sizeof st), I->rx_reset ? "  (counter reset)" : "");
        SYSP_NET(C_TEXT, "    TX %-13s total %-11s packets %s  errors %s  dropped %s%s",
                 sp_fmt_rate(I->tx_bps, a, sizeof a), sp_fmt_bytes(I->tx_bytes, b, sizeof b),
                 sp_fmt_u64(I->tx_packets, c, sizeof c), sp_fmt_u64(I->tx_errs, d, sizeof d),
                 sp_fmt_u64(I->tx_drop, st, sizeof st), I->tx_reset ? "  (counter reset)" : "");
        for (uint32_t k = 0; k < N->naddr; k++) {
            const struct sp_addr *A = &N->addrs[k];
            if (strcmp(A->ifname, I->name)) continue;
            char pf[8] = "";
            if (A->prefix_ok) snprintf(pf, sizeof pf, "/%u", A->prefix);
            SYSP_NET(C_TEXT, "    IPv%u %s%s%s%s", A->family, A->text, pf, A->scope[0] ? "  scope " : "", A->scope);
        }
        if (I->wireless) {
            char lk[16] = "n/a", lv[24] = "n/a";
            if (I->wl_link_ok) snprintf(lk, sizeof lk, "%d", (int)I->wl_link);
            if (I->wl_level_ok) snprintf(lv, sizeof lv, I->wl_level < 0 ? "%d dBm" : "%d (raw)", (int)I->wl_level);
            SYSP_NET(C_TEXT, "    Wi-Fi link quality %s  signal %s  (existing Samsung kernel driver)", lk, lv);
        }
    }
    /* Addresses on interfaces missing from /proc/net/dev are still shown. */
    for (uint32_t k = 0; k < N->naddr; k++) {
        const struct sp_addr *A = &N->addrs[k];
        int known = 0;
        for (uint32_t i = 0; i < N->nif; i++) if (!strcmp(A->ifname, N->ifs[i].name)) known = 1;
        if (!known) SYSP_NET(C_TEXT, "%-12s IPv%u %s%s%u", A->ifname, A->family, A->text, A->prefix_ok ? "/" : "", A->prefix_ok ? A->prefix : 0);
    }
    if (N->ipv4_status != SP_SRC_OK) SYSP_NET(C_DIM, "IPv4 addresses unavailable (%s)", sp_src_name(N->ipv4_status));
    if (N->inet6_status != SP_SRC_OK) SYSP_NET(C_DIM, "IPv6 addresses unavailable (/proc/net/if_inet6 %s)", sp_src_name(N->inet6_status));
    SYSP_NET(C_TEXT, "%s", "");
    if (N->route_status != SP_SRC_OK) SYSP_NET(C_FOCUS, "IPv4 routes unavailable: /proc/net/route %s", sp_src_name(N->route_status));
    else {
        SYSP_NET(C_FOCUS, "IPV4 ROUTES (%u%s)", N->nroute, N->route_omit ? ", more not listed" : "");
        for (uint32_t i = 0; i < N->nroute; i++) {
            const struct sp_route *R = &N->routes[i];
            char dst[40], met[24];
            if (!strcmp(R->dest, "0.0.0.0") && R->prefix == 0) snprintf(dst, sizeof dst, "default");
            else if (R->prefix <= 32) snprintf(dst, sizeof dst, "%s/%u", R->dest, R->prefix);
            else snprintf(dst, sizeof dst, "%s mask %s", R->dest, R->mask);
            SYSP_NET((R->flags & 1) ? C_TEXT : C_DIM, "    %-20s %s%-15s dev %-10s metric %s%s", dst,
                     (R->flags & 2) ? "via " : "    ", (R->flags & 2) ? R->gw : "(link)", R->ifname,
                     sp_fmt_u64(R->metric, met, sizeof met), (R->flags & 1) ? "" : "  (down)");
        }
        if (!N->nroute) SYSP_NET(C_DIM, "    no IPv4 routes");
    }
    SYSP_NET(C_TEXT, "%s", "");
    for (uint32_t i = 0; i < N->nwarn; i++) SYSP_NET(C_DIM, "Note: %s", N->warn[i]);
    SYSP_NET(C_DIM, "Shares the current kernel and Tizen ConnMan connection. Read-only: no network changes.");
    SYSP_NET(C_DIM, "Link UP does not prove Internet reachability. Rates need two samples %u s apart.", SYSP_NET_PERIOD_MS / 1000);
    if (sysp_net_dropped && sysp_nnet > 0) sysp_set(&sysp_netl[sysp_nnet - 1], C_DIM, "(%d more lines not shown)", sysp_net_dropped + 1);
    sysp_clamp();
}

/* ------------------------------------------------------------ control --- */

static void __attribute__((unused)) sysp_set_root(const char *root)    /* tests and previews only */
{
    sysp_root = root;
    if (sysp_ready) sp_sampler_abort(&sysp_sampler);
    sysp_ready = 0; sysp_have_sys = sysp_have_net = 0;
}

/* Called once per main-loop iteration. Returns 1 when a new snapshot is ready. */
static int sysp_tick(void)
{
    if (panel != 2 && panel != 3) {
        if (sysp_ready && sysp_sampler.pass_active) sp_sampler_abort(&sysp_sampler);
        return 0;
    }
    if (!sysp_ready) { sp_sampler_init(&sysp_sampler, sysp_root); sysp_ready = 1; }
    uint64_t now = sp_monotonic_ms();
    if (panel == 2) {
        if (sysp_sampler.pass_active) sp_sampler_abort(&sysp_sampler);
        if (sysp_have_net && now - sysp_net_at < SYSP_NET_PERIOD_MS) return 0;
        sp_network_collect(&sysp_sampler, &sysp_net, now);
        sysp_net_at = now; sysp_have_net = 1;
        sysp_build_net();
        return 1;
    }
    if (!sysp_sampler.pass_active && sysp_have_sys && now - sysp_sys.mono_ms < SYSP_SYS_PERIOD_MS) return 0;
    if (sp_system_step(&sysp_sampler, &sysp_sys, now, SYSP_PROCS_PER_TICK, SYSP_TICK_BUDGET_US) != SP_STEP_DONE) return 0;
    sysp_have_sys = 1;
    sysp_build_sys();
    return 1;
}

static int sysp_key(uint32_t key)
{
    int *sc = panel == 3 ? &sysp_scroll_sys : &sysp_scroll_net;
    int page = (panel == 3 ? sysp_rows_sys() : sysp_rows_net()) - 1;
    int before = *sc;
    switch (key) {
    case 103: (*sc)--; break;                      /* Up */
    case 108: (*sc)++; break;                      /* Down */
    case 105: case 104: *sc -= page; break;        /* Left, PgUp */
    case 106: case 109: *sc += page; break;        /* Right, PgDn */
    case 28: case 96:                              /* Enter / OK */
        if (panel != 3) return 0;
        sysp_sort = (sysp_sort + 1) % 3;
        if (sysp_have_sys) sysp_build_sys();
        sysp_scroll_sys = 0;
        return 1;
    default: return 0;
    }
    sysp_clamp();
    return *sc != before;
}

/* ------------------------------------------------------------- render --- */

static void sysp_scrollbar(uint32_t *fb, int top, int rows, int total, int first)
{
    if (total <= rows || rows <= 0) return;
    int h = rows * SYSP_ROW_H, x = WIDTH - 70;
    fill_rect(fb, x, top, 8, h, C_PANEL_EDGE);
    int th = h * rows / total; if (th < 24) th = 24;
    int ty = top + (int)((long)(h - th) * first / (total - rows));
    fill_rect(fb, x, ty, 8, th, C_FOCUS);
}

static void sysp_render(uint32_t *fb)
{
    char t[160];
    if (panel == 3) {
        if (!sysp_have_sys) { draw_text(fb, 90, SYSP_TOP + 10, 2, "Reading /proc ...", C_DIM); return; }
        int y = SYSP_TOP;
        for (int i = 0; i < SYSP_SYS_HEAD; i++, y += SYSP_ROW_H) draw_text(fb, 90, y, 2, sysp_head[i].t, sysp_head[i].c);
        int rows = sysp_rows_sys();
        fill_rect(fb, 80, y - 4, WIDTH - 160, SYSP_ROW_H, C_PANEL);
        snprintf(t, sizeof t, "%7s %7s  %c %7s %10s %5s  %-24s SORT %s", "PID", "PPID", 'S', "CPU", "RSS", "THR", "NAME", sysp_sort_names[sysp_sort]);
        draw_text(fb, 90, y, 2, t, C_FOCUS);
        y += SYSP_ROW_H;
        for (int i = 0; i < rows && sysp_scroll_sys + i < sysp_nbody; i++, y += SYSP_ROW_H)
            draw_text(fb, 90, y, 2, sysp_body[sysp_scroll_sys + i].t, sysp_body[sysp_scroll_sys + i].c);
        sysp_scrollbar(fb, SYSP_TOP + (SYSP_SYS_HEAD + 1) * SYSP_ROW_H, rows, sysp_nbody, sysp_scroll_sys);
        int last = sysp_scroll_sys + rows < sysp_nbody ? sysp_scroll_sys + rows : sysp_nbody;
        snprintf(t, sizeof t, "UP/DOWN: SCROLL  LEFT/RIGHT: PAGE  ENTER: SORT   ROWS %d-%d OF %d",
                 sysp_nbody ? sysp_scroll_sys + 1 : 0, last, sysp_nbody);
        draw_text(fb, 90, HEIGHT - 110, 2, t, C_DIM);
        return;
    }
    if (!sysp_have_net) { draw_text(fb, 90, SYSP_TOP + 10, 2, "Reading /proc/net ...", C_DIM); return; }
    int rows = sysp_rows_net(), y = SYSP_TOP;
    for (int i = 0; i < rows && sysp_scroll_net + i < sysp_nnet; i++, y += SYSP_ROW_H)
        draw_text(fb, 90, y, 2, sysp_netl[sysp_scroll_net + i].t, sysp_netl[sysp_scroll_net + i].c);
    sysp_scrollbar(fb, SYSP_TOP, rows, sysp_nnet, sysp_scroll_net);
    int last = sysp_scroll_net + rows < sysp_nnet ? sysp_scroll_net + rows : sysp_nnet;
    snprintf(t, sizeof t, "UP/DOWN: SCROLL  LEFT/RIGHT: PAGE   LINES %d-%d OF %d", sysp_nnet ? sysp_scroll_net + 1 : 0, last, sysp_nnet);
    draw_text(fb, 90, HEIGHT - 110, 2, t, C_DIM);
}

#endif
