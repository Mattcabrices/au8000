/*
 * sysdata.h - AU8000 reusable, read-only System/Network collector API (A2).
 *
 * Provenance: derived from tools/core-utils/au-system.c (sha256 453570b5...,
 * the completed au-system 0.1.0 CLI). The bounded line reader, optional-u64
 * convention, /proc/uptime, /proc/loadavg, /proc/meminfo, /proc/<pid>/stat,
 * /proc/net/dev and /proc/net/route parsers follow that utility's rules
 * (same field choices, overflow checks, fixture "uname" file, malformed/
 * vanished/denied accounting). That CLI and its sources are unchanged; this
 * is an in-process re-implementation with typed snapshots instead of JSON.
 *
 * Contract
 *  - Read-only. No subprocesses, no shell, no writes, no signals, no network
 *    configuration. Single-threaded; not reentrant per sampler.
 *  - Ownership/lifetime: every structure is a caller-owned, fixed-size value.
 *    The API never allocates and never keeps pointers into caller memory. The
 *    root path is copied into the sampler. Snapshots stay valid and unchanged
 *    until the caller passes them to a collect function again, so a renderer
 *    may read them freely between refreshes (stable snapshots).
 *  - A sampler may hold one open directory handle (/proc) while an
 *    incremental process pass is in progress; sp_sampler_abort() or
 *    sp_sampler_close() releases it. Nothing else is held between calls.
 *  - Unavailable values: every value that can be missing, denied, malformed,
 *    out of range or reset is an sp_u64 / signed field with an explicit
 *    "ok"/-1 marker. A zero with ok==1 is a real zero.
 *  - Bounded work: every file is read through a bounded line reader
 *    (SP_LINE_MAX bytes per line, SP_FILE_LINES_MAX lines per file); record
 *    counts are capped by the SP_*_MAX constants below and excess records are
 *    counted as omitted. Process passes can be split into budgeted steps.
 *  - Rates use only caller-supplied CLOCK_MONOTONIC milliseconds
 *    (sp_monotonic_ms()) and require the same interface identity
 *    (ifindex AND name) in consecutive samples; a counter that decreases is
 *    reported as a reset (rate unavailable), never as a huge or negative rate.
 *    A 32-bit counter wrap is indistinguishable from a reset and is treated
 *    the same way (one unavailable sample).
 *  - Fixture mode: sp_sampler_init(s, DIR) reads DIR/proc/..., DIR/sys/...,
 *    DIR/uname ("sysname release machine", as in au-system) and
 *    DIR/ipv4-addrs ("ifname a.b.c.d prefixlen" per line, fixture-only
 *    stand-in for getifaddrs()). Live mode (root NULL or "") uses uname(2)
 *    and getifaddrs(3) for IPv4 addresses.
 *
 * Linkage: by default the functions have external linkage (compile
 * sysdata.c as its own translation unit). A single-TU program may instead
 *   #define SYSDATA_API static
 *   #include "system-panels/sysdata.c"
 */
#ifndef AU_SYSDATA_H
#define AU_SYSDATA_H

#include <stdint.h>
#include <stddef.h>
#include <dirent.h>

#ifndef SYSDATA_API
#define SYSDATA_API
#endif

#define SP_NAME_MAX        32     /* process comm / interface name incl. NUL (truncated) */
#define SP_PROC_MAX        1024   /* processes kept per system snapshot */
#define SP_IF_MAX          32     /* interfaces per network snapshot */
#define SP_ADDR_MAX        64     /* IPv4+IPv6 addresses per network snapshot */
#define SP_ROUTE_MAX       64     /* IPv4 routes per network snapshot */
#define SP_WARN_MAX        16
#define SP_WARN_LEN        96
#define SP_PATH_MAX        512
#define SP_LINE_MAX        1024   /* bytes per line; longer lines are flagged and skipped */
#define SP_FILE_LINES_MAX  4096   /* lines read per file */
#define SP_PROC_SCAN_MAX   65536  /* /proc directory entries examined per pass */
#define SP_RATE_MIN_MS     200    /* shorter sample intervals give no rate */
#define SP_RATE_MAX_MS     60000  /* longer (stale) intervals give no rate */

/* Optional unsigned value. ok == 0 means unavailable; v is then 0 and meaningless. */
typedef struct { uint64_t v; uint8_t ok; } sp_u64;

enum sp_src {            /* status of a whole data source */
    SP_SRC_OK = 0,
    SP_SRC_MISSING,      /* absent (ENOENT etc.) */
    SP_SRC_DENIED,       /* EACCES/EPERM */
    SP_SRC_MALFORMED     /* present but unusable */
};

struct sp_proc {
    int32_t pid;
    int32_t ppid;                 /* -1 unavailable */
    char state;                   /* '?' unavailable */
    char name[SP_NAME_MAX];       /* raw bytes from stat comm; sanitize before display */
    sp_u64 threads;
    sp_u64 rss_bytes;             /* stat rss pages * page size */
    sp_u64 cpu_ticks;             /* utime + stime */
    sp_u64 start_ticks;           /* starttime; with pid forms the process identity */
    int32_t cpu_permille;         /* of one CPU over the last pass interval; -1 unavailable */
};

struct sp_system {
    uint32_t seq;                 /* increments each completed pass; 0 = never filled */
    uint64_t mono_ms;             /* monotonic time the pass started */
    uint64_t interval_ms;         /* to the previous pass (0 = first pass) */
    uint32_t steps;               /* budgeted steps the pass took */
    char sysname[65], release[65], machine[65];
    uint8_t uname_ok;
    sp_u64 uptime_ms, idle_ms;
    char load[3][16];
    uint8_t load_ok;
    sp_u64 tasks_runnable, tasks_total;
    sp_u64 mem_total, mem_free, mem_avail, buffers, cached, swap_total, swap_free; /* bytes */
    int32_t cpu_permille;         /* all CPUs busy share from /proc/stat deltas; -1 unavailable */
    uint8_t cpu_reset;            /* /proc/stat counters went backwards */
    uint8_t proc_dir_status;      /* enum sp_src for /proc itself */
    uint8_t proc_scan_truncated;  /* SP_PROC_SCAN_MAX reached */
    uint32_t proc_seen, proc_vanished, proc_denied, proc_malformed, proc_omitted;
    uint32_t n_running, n_sleeping, n_disk, n_zombie, n_stopped, n_other;
    uint32_t nproc;               /* valid entries in procs[], sorted by pid ascending */
    struct sp_proc procs[SP_PROC_MAX];
    uint32_t nwarn, warn_dropped;
    char warn[SP_WARN_MAX][SP_WARN_LEN];
};

#define SP_IFF_UP       0x1u
#define SP_IFF_LOOPBACK 0x8u
#define SP_IFF_RUNNING  0x40u

struct sp_iface {
    char name[SP_NAME_MAX];
    sp_u64 ifindex, mtu, flags;   /* from /sys/class/net/<name>/ */
    char operstate[16];           /* "" unavailable */
    int8_t carrier;               /* -1 unavailable, else 0/1 */
    char mac[24];                 /* "" unavailable */
    sp_u64 rx_bytes, rx_packets, rx_errs, rx_drop;
    sp_u64 tx_bytes, tx_packets, tx_errs, tx_drop;
    sp_u64 rx_bps, tx_bps;        /* bytes per second; see rate rules above */
    uint8_t rx_reset, tx_reset;   /* counter went backwards since previous sample */
    uint8_t wireless;             /* listed in /proc/net/wireless */
    int32_t wl_link;  uint8_t wl_link_ok;   /* link quality */
    int32_t wl_level; uint8_t wl_level_ok;  /* signal level as reported */
};

struct sp_addr {
    char ifname[SP_NAME_MAX];
    uint8_t family;               /* 4 or 6 */
    uint8_t prefix;               /* 0..32 / 0..128 */
    uint8_t prefix_ok;
    char text[48];                /* inet_ntop text */
    char scope[8];                /* IPv6: "global", "link", "host", "site", "?" ; IPv4: "" */
};

struct sp_route {
    char ifname[SP_NAME_MAX];
    char dest[16], gw[16], mask[16];
    uint8_t prefix;               /* mask length; 255 if mask is not contiguous */
    uint32_t flags;               /* RTF_*: 1 up, 2 gateway, 4 host */
    sp_u64 metric;
};

struct sp_network {
    uint32_t seq;                 /* increments per collection; 0 = never filled */
    uint64_t mono_ms;
    uint64_t interval_ms;         /* to the previous collection used for rates (0 = none) */
    uint8_t dev_status, route_status, inet6_status, ipv4_status, wireless_status; /* enum sp_src */
    uint32_t nif, if_bad, if_omit;
    struct sp_iface ifs[SP_IF_MAX];
    uint32_t naddr, addr_bad, addr_omit;
    struct sp_addr addrs[SP_ADDR_MAX];
    uint32_t nroute, route_bad, route_omit;
    struct sp_route routes[SP_ROUTE_MAX];
    uint32_t nwarn, warn_dropped;
    char warn[SP_WARN_MAX][SP_WARN_LEN];
};

/* Sampler: private state for incremental passes and rate/identity history.
 * Treat all members as private. Large (~110 KB); allocate statically. */
struct sp_prev_proc { int32_t pid; uint64_t start, ticks; };
struct sp_prev_if { char name[SP_NAME_MAX]; uint64_t ifindex; sp_u64 rx, tx; };

struct sp_sampler {
    char root[SP_PATH_MAX];       /* "" = live system */
    long page_size, clk_tck;
    /* incremental process pass */
    DIR *dir;
    int pass_active;
    uint32_t pass_scanned;
    struct sp_system work;
    uint32_t sys_seq;
    /* CPU history */
    uint8_t have_cpu;
    uint64_t prev_cpu_total, prev_cpu_idle, prev_pass_ms;
    uint32_t nprev_proc;
    struct sp_prev_proc prev_proc[SP_PROC_MAX];   /* sorted by pid */
    /* network history */
    uint32_t net_seq, nprev_if;
    uint8_t have_prev_net;
    uint64_t prev_net_ms;
    struct sp_prev_if prev_if[SP_IF_MAX];
};

enum { SP_STEP_MORE = 0, SP_STEP_DONE = 1 };

/* Returns 0, or -1 (and live mode) if root does not fit SP_PATH_MAX. */
SYSDATA_API int sp_sampler_init(struct sp_sampler *s, const char *root);
/* Abandon an in-progress process pass (closes /proc handle); history kept. */
SYSDATA_API void sp_sampler_abort(struct sp_sampler *s);
/* Release everything; the sampler may be re-initialised afterwards. */
SYSDATA_API void sp_sampler_close(struct sp_sampler *s);
SYSDATA_API uint64_t sp_monotonic_ms(void);

/* One bounded step of a system pass. Starts a pass if none is active
 * (reading uname/uptime/load/meminfo//proc/stat), then examines at most
 * max_procs process entries (0 = no limit) and stops early once max_us
 * microseconds of CLOCK_MONOTONIC time have elapsed in this call (0 = no
 * limit). On SP_STEP_DONE the completed snapshot is copied to *out; on
 * SP_STEP_MORE *out is untouched. now_ms is the caller's monotonic clock. */
SYSDATA_API int sp_system_step(struct sp_sampler *s, struct sp_system *out, uint64_t now_ms,
                               unsigned max_procs, unsigned max_us);
/* Complete pass in one call (CLI/tests). */
SYSDATA_API void sp_system_collect(struct sp_sampler *s, struct sp_system *out, uint64_t now_ms);

/* Full network collection (interfaces, sysfs link data, counters and rates,
 * addresses, IPv4 routes, wireless quality). Bounded by the caps above. */
SYSDATA_API void sp_network_collect(struct sp_sampler *s, struct sp_network *out, uint64_t now_ms);

/* Formatting helpers; always NUL-terminate, "n/a" for unavailable values. */
SYSDATA_API const char *sp_fmt_bytes(sp_u64 v, char *buf, size_t n);
SYSDATA_API const char *sp_fmt_rate(sp_u64 bps, char *buf, size_t n);
SYSDATA_API const char *sp_fmt_u64(sp_u64 v, char *buf, size_t n);
SYSDATA_API const char *sp_fmt_uptime(sp_u64 ms, char *buf, size_t n);
SYSDATA_API const char *sp_fmt_permille(int32_t pm, char *buf, size_t n);
/* Copy with non-printable / non-ASCII bytes replaced by '?'. */
SYSDATA_API void sp_sanitize(char *dst, size_t n, const char *src);
SYSDATA_API const char *sp_src_name(int src);

#endif
