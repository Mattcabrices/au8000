/*
 * au-init — minimal PID-1 runtime/supervisor for the independent AU8000
 * userspace slice.
 *
 * Responsibilities:
 *   - mount /proc, /sys and devtmpfs when running as PID 1;
 *   - read a bounded line-oriented config;
 *   - start a small set of applications, reap them and restart failures with
 *     bounded backoff;
 *   - log lifecycle events to /dev/console or a configured path;
 *   - report capabilities from /proc/self/status;
 *   - on SIGTERM/SIGINT, stop children, sync and power off/reboot/exit.
 *
 * It is deliberately small and static. It is not a full init system and does
 * not manage services, users or dynamic linking.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/prctl.h>

#ifndef RB_POWER_OFF
#define RB_POWER_OFF 0x4321fedc
#endif
#ifndef RB_AUTOBOOT
#define RB_AUTOBOOT 0x01234567
#endif

#define MAX_APPS 8
#define MAX_ARGS 16
#define MAX_ARG_LEN 128
#define MAX_LINE 512
#define MAX_RESTARTS 3

struct app {
    char name[32];
    char path[128];
    char args[MAX_ARGS][MAX_ARG_LEN];
    int nargs;
    pid_t pid;
    int starts;
    int done;
    int gave_up;
};

static struct app apps[MAX_APPS];
static int napps;
static char launcher[MAX_ARGS][MAX_ARG_LEN];
static int nlauncher;
static char log_path[128] = "/dev/console";
static char hostname[64];
static int shutdown_on_idle = 1;
static enum { SHUT_EXIT, SHUT_POWEROFF, SHUT_REBOOT } shutdown_mode = SHUT_EXIT;
static volatile sig_atomic_t got_signal;
static int log_fd = -1;
static int is_pid1;
static int sidecar;
static int log_regular;
#define LOG_LIMIT (64 * 1024)

/* PID 1 must never return, including after a failed reboot syscall. */
static int fatal_exit(int code)
{
    if (!is_pid1)
        return code;
    for (;;) {
        while (waitpid(-1, NULL, WNOHANG) > 0) {}
        sleep(1);
    }
}

static void log_line(const char *fmt, ...)
{
    char buf[MAX_LINE];
    struct timespec ts;
    int n;
    size_t len;
    va_list ap;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    n = snprintf(buf, sizeof buf, "AU_INIT t=%ld.%03ld ",
                 (long)ts.tv_sec, (long)(ts.tv_nsec / 1000000));
    if (n < 0 || (size_t)n >= sizeof buf)
        return;
    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof buf - (size_t)n, fmt, ap);
    va_end(ap);
    len = strlen(buf);
    if (len + 1 < sizeof buf) {
        buf[len++] = '\n';
        buf[len] = '\0';
    }
    if (log_fd >= 0) {
        struct stat st;
        if (log_regular && fstat(log_fd, &st) == 0 &&
            st.st_size + (off_t)len > LOG_LIMIT) {
            if (ftruncate(log_fd, 0) < 0 || lseek(log_fd, 0, SEEK_SET) < 0)
                return;
        }
        ssize_t ignored = write(log_fd, buf, len);
        (void)ignored;
    } else {
        fputs(buf, stderr);
        fflush(stderr);
    }
}

static void on_signal(int sig)
{
    got_signal = sig;
}

static void on_sigchld(int sig)
{
    (void)sig;
}

static void trim(char *s)
{
    char *end;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        memmove(s, s + 1, strlen(s));
    end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' ||
                       end[-1] == '\r' || end[-1] == '\n'))
        *--end = '\0';
}

static int add_app(char *name, char *path, char **args, int nargs)
{
    struct app *a;
    if (napps >= MAX_APPS) {
        log_line("config_warning=too_many_apps");
        return -1;
    }
    a = &apps[napps];
    memset(a, 0, sizeof *a);
    snprintf(a->name, sizeof a->name, "%s", name);
    snprintf(a->path, sizeof a->path, "%s", path);
    for (int i = 0; i < nargs && i < MAX_ARGS - 1; i++)
        snprintf(a->args[i], sizeof a->args[i], "%s", args[i]);
    a->nargs = nargs < MAX_ARGS - 1 ? nargs : MAX_ARGS - 1;
    napps++;
    return 0;
}

static int parse_config(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[MAX_LINE];
    int lineno = 0;

    if (!f) {
        log_line("config_error=open path=%s errno=%d", path, errno);
        return -1;
    }
    while (fgets(line, sizeof line, f)) {
        char *hash, *save = NULL, *tok;
        lineno++;
        if (!strchr(line, '\n') && !feof(f)) {
            fclose(f); return -1;
        }
        hash = strchr(line, '#');
        if (hash)
            *hash = '\0';
        trim(line);
        if (!*line)
            continue;
        tok = strtok_r(line, " \t", &save);
        if (!tok)
            continue;
        if (!strcmp(tok, "hostname")) {
            if (sidecar) { fclose(f); return -1; }
            char *v = strtok_r(NULL, " \t", &save);
            if (v)
                snprintf(hostname, sizeof hostname, "%s", v);
        } else if (!strcmp(tok, "log")) {
            char *v = strtok_r(NULL, " \t", &save);
            if (v)
                snprintf(log_path, sizeof log_path, "%s", v);
        } else if (!strcmp(tok, "shutdown")) {
            char *v = strtok_r(NULL, " \t", &save);
            if (sidecar && (!v || strcmp(v, "exit"))) {
                fclose(f); return -1;
            }
            if (v && !strcmp(v, "poweroff"))
                shutdown_mode = SHUT_POWEROFF;
            else if (v && !strcmp(v, "reboot"))
                shutdown_mode = SHUT_REBOOT;
            else if (v && !strcmp(v, "exit"))
                shutdown_mode = SHUT_EXIT;
            else
                log_line("config_warning=shutdown_value line=%d", lineno);
        } else if (!strcmp(tok, "shutdown_on_idle")) {
            char *v = strtok_r(NULL, " \t", &save);
            if (v)
                shutdown_on_idle = atoi(v) != 0;
        } else if (!strcmp(tok, "launcher")) {
            char *arg;
            nlauncher = 0;
            while ((arg = strtok_r(NULL, " \t", &save)) != NULL &&
                   nlauncher < MAX_ARGS)
                snprintf(launcher[nlauncher++], MAX_ARG_LEN, "%s", arg);
            if (nlauncher == 0)
                log_line("config_warning=launcher_empty line=%d", lineno);
        } else if (!strcmp(tok, "app")) {
            char *name = strtok_r(NULL, " \t", &save);
            char *apath = strtok_r(NULL, " \t", &save);
            char *args[MAX_ARGS];
            int nargs = 0;
            char *arg;
            if (!name || !apath) {
                log_line("config_warning=app_missing line=%d", lineno);
                continue;
            }
            while ((arg = strtok_r(NULL, " \t", &save)) != NULL &&
                   nargs < MAX_ARGS)
                args[nargs++] = arg;
            add_app(name, apath, args, nargs);
        } else {
            log_line("config_warning=unknown_directive line=%d token=%s",
                     lineno, tok);
        }
    }
    fclose(f);
    return 0;
}

static void mount_pseudo(void)
{
    if (!is_pid1)
        return;
    mkdir("/proc", 0555);
    mkdir("/sys", 0555);
    mkdir("/dev", 0755);
    if (mount("proc", "/proc", "proc", 0, NULL) < 0 && errno != EBUSY)
        log_line("mount_failed=proc errno=%d", errno);
    if (mount("sysfs", "/sys", "sysfs", 0, NULL) < 0 && errno != EBUSY)
        log_line("mount_failed=sysfs errno=%d", errno);
    if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) < 0 && errno != EBUSY)
        log_line("mount_failed=devtmpfs errno=%d", errno);
}

static void report_capabilities(void)
{
    FILE *f;
    char line[MAX_LINE];
    log_line("pid=%ld pid1=%d uid=%ld euid=%ld",
             (long)getpid(), is_pid1, (long)getuid(), (long)geteuid());
    f = fopen("/proc/self/status", "r");
    if (!f) {
        log_line("capabilities=unavailable errno=%d", errno);
        return;
    }
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "CapPrm:", 7) || !strncmp(line, "CapEff:", 7) ||
            !strncmp(line, "NoNewPrivs:", 11) || !strncmp(line, "Seccomp:", 8)) {
            trim(line);
            log_line("self_status %s", line);
        }
    }
    fclose(f);
}

static int spawn_app(struct app *a)
{
    pid_t pid;
    char *argv[MAX_ARGS * 2 + 2];
    int n = 0;

    pid = fork();
    if (pid < 0) {
        log_line("spawn_failed name=%s errno=%d", a->name, errno);
        a->gave_up = 1;
        return -1;
    }
    if (pid == 0) {
        if (setpgid(0, 0) < 0)
            _exit(126);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        for (int i = 0; i < nlauncher && n < MAX_ARGS * 2; i++)
            argv[n++] = launcher[i];
        argv[n++] = a->path;
        for (int i = 0; i < a->nargs && n < MAX_ARGS * 2; i++)
            argv[n++] = a->args[i];
        argv[n] = NULL;
        execv(argv[0], argv);
        _exit(127);
    }
    /* Child also sets its group before exec; tolerate an already-execed child. */
    if (setpgid(pid, pid) < 0 && errno != EACCES && errno != ESRCH) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        a->gave_up = 1;
        return -1;
    }
    a->pid = pid;
    a->starts++;
    log_line("app_start name=%s pid=%ld start=%d launcher=%d path=%s",
             a->name, (long)pid, a->starts, nlauncher, a->path);
    return 0;
}

static struct app *find_pid(pid_t pid)
{
    for (int i = 0; i < napps; i++)
        if (apps[i].pid == pid)
            return &apps[i];
    return NULL;
}

static int all_done(void)
{
    for (int i = 0; i < napps; i++)
        if (!apps[i].done && !apps[i].gave_up)
            return 0;
    return 1;
}

static void stop_group(pid_t pgid)
{
    if (pgid <= 0) return;
    kill(-pgid, SIGTERM);
    for (int round = 0; round < 50; round++) {
        while (waitpid(-pgid, NULL, WNOHANG) > 0) {}
        if (kill(-pgid, 0) < 0 && errno == ESRCH) return;
        struct timespec ts = { 0, 100000000 };
        nanosleep(&ts, NULL);
    }
    kill(-pgid, SIGKILL);
    /* Bounded wait: uninterruptible tasks must not hang shutdown forever. */
    for (int round = 0; round < 50; round++) {
        while (waitpid(-pgid, NULL, WNOHANG) > 0) {}
        if (kill(-pgid, 0) < 0 && errno == ESRCH) return;
        struct timespec ts = { 0, 20000000 };
        nanosleep(&ts, NULL);
    }
    log_line("group_cleanup_incomplete pgid=%ld", (long)pgid);
}

static void stop_children(void)
{
    for (int i = 0; i < napps; i++) {
        if (apps[i].pid > 0) {
            log_line("app_stop name=%s pid=%ld sig=TERM",
                     apps[i].name, (long)apps[i].pid);
            stop_group(apps[i].pid);
            apps[i].pid = 0;
        }
    }
}

static void shutdown_now(const char *reason)
{
    log_line("shutdown reason=%s", reason);
    stop_children();
    if (is_pid1) sync();
    if (is_pid1 && shutdown_mode == SHUT_POWEROFF) {
        log_line("AU_INIT_POWEROFF");
        reboot(RB_POWER_OFF);
        log_line("reboot_failed errno=%d", errno);
    } else if (is_pid1 && shutdown_mode == SHUT_REBOOT) {
        log_line("AU_INIT_REBOOT");
        reboot(RB_AUTOBOOT);
        log_line("reboot_failed errno=%d", errno);
    }
    log_line("AU_INIT_EXIT");
    if (is_pid1) fatal_exit(1);
}

static void usage(const char *argv0)
{
    fprintf(stderr, "usage: %s [--sidecar] [--config PATH]\n", argv0);
}

int main(int argc, char **argv)
{
    const char *config = "/etc/au-init.conf";
    struct sigaction sa;

    is_pid1 = getpid() == 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--sidecar")) sidecar = 1;
        else if (!strcmp(argv[i], "--config") && i + 1 < argc)
            config = argv[++i];
        else {
            usage(argv[0]);
            return fatal_exit(2);
        }
    }

    if (sidecar == is_pid1) {
        fprintf(stderr, "au-init: PID1 requires init mode; non-PID1 requires --sidecar\n");
        return fatal_exit(2);
    }
    if (sidecar && prctl(PR_SET_CHILD_SUBREAPER, 1) < 0) {
        perror("PR_SET_CHILD_SUBREAPER");
        return 1;
    }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sa.sa_handler = on_sigchld;
    sigaction(SIGCHLD, &sa, NULL);

    if (parse_config(config) < 0)
        return fatal_exit(1);
    mount_pseudo();

    log_fd = open(log_path, O_WRONLY | O_NOCTTY | O_CLOEXEC);
    if (log_fd < 0) {
        log_fd = 2;
        log_line("log_open_failed=%s errno=%d using=stderr", log_path, errno);
    }
    struct stat log_st;
    log_regular = fstat(log_fd, &log_st) == 0 && S_ISREG(log_st.st_mode);
    /* Never truncate inherited stdout/stderr (including /dev/stderr aliases). */
    for (int fd = 1; fd <= 2 && log_regular; fd++) {
        struct stat inherited;
        if (fstat(fd, &inherited) == 0 && inherited.st_dev == log_st.st_dev &&
            inherited.st_ino == log_st.st_ino) {
            log_regular = 0;
            if (log_fd != fd) {
                int shared = fcntl(fd, F_DUPFD_CLOEXEC, 3);
                if (shared < 0) return fatal_exit(1);
                close(log_fd);
                log_fd = shared;
            }
        }
    }
    if (log_regular && (ftruncate(log_fd, 0) < 0 || lseek(log_fd, 0, SEEK_SET) < 0))
        return fatal_exit(1);

    log_line("AU_INIT_START config=%s apps=%d launcher=%d pid1=%d",
             config, napps, nlauncher, is_pid1);
    if (is_pid1 && hostname[0] && sethostname(hostname, strlen(hostname)) < 0)
        log_line("hostname_failed=%s errno=%d", hostname, errno);
    report_capabilities();

    for (int i = 0; i < napps; i++)
        spawn_app(&apps[i]);

    for (;;) {
        int status;
        pid_t pid;
        struct app *a;

        if (got_signal) {
            log_line("AU_INIT_SIGNAL sig=%d", (int)got_signal);
            shutdown_now("signal");
            return 0;
        }
        if (napps == 0 || all_done()) {
            if (shutdown_on_idle) {
                shutdown_now("idle");
                return 0;
            }
            struct timespec ts = { 0, 200000000 };
            nanosleep(&ts, NULL);
            continue;
        }
        /* Bounded polling closes the check-then-block signal race: TERM may
         * arrive after got_signal was checked but before waitpid executes. */
        pid = waitpid(-1, &status, WNOHANG);
        if (pid == 0) {
            struct timespec ts = { 0, 20000000 };
            nanosleep(&ts, NULL);
            continue;
        }
        if (pid < 0) {
            if (errno == EINTR)
                continue;
            if (errno == ECHILD) {
                struct timespec ts = { 0, 200000000 };
                nanosleep(&ts, NULL);
                continue;
            }
            log_line("wait_failed errno=%d", errno);
            shutdown_now("wait_error");
            return 0;
        }
        a = find_pid(pid);
        if (!a) {
            log_line("orphan_reaped pid=%ld", (long)pid);
            continue;
        }
        stop_group(a->pid);
        a->pid = 0;
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            a->done = 1;
            log_line("app_exit name=%s pid=%ld code=0", a->name, (long)pid);
        } else {
            int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            if (a->starts >= MAX_RESTARTS) {
                a->gave_up = 1;
                log_line("app_gave_up name=%s pid=%ld code=%d starts=%d",
                         a->name, (long)pid, code, a->starts);
            } else {
                log_line("app_restart name=%s pid=%ld code=%d starts=%d",
                         a->name, (long)pid, code, a->starts);
                struct timespec ts = { 0, (long)250000000 * a->starts };
                nanosleep(&ts, NULL);
                if (!got_signal) spawn_app(a);
            }
        }
    }
}
