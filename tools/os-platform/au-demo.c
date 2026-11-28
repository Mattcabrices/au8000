/*
 * au-demo — tiny static application used by the independent runtime slice.
 * Prints bounded lifecycle markers and exits. Options:
 *   --self-test       print a self-test marker
 *   --fail            exit non-zero (exercises supervisor restart/backoff)
 *   --sleep-ms N      sleep before exiting (default 300)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void sleep_ms(long ms)
{
    struct timespec ts;
    if (ms <= 0)
        return;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
        ;
}

static void print_cap_eff(void)
{
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    if (!f)
        return;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "CapEff:", 7)) {
            line[strcspn(line, "\r\n")] = '\0';
            printf("%s\n", line);
            break;
        }
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    long ms = 300;
    int self_test = 0, fail = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--self-test"))
            self_test = 1;
        else if (!strcmp(argv[i], "--fail"))
            fail = 1;
        else if (!strcmp(argv[i], "--sleep-ms") && i + 1 < argc)
            ms = atol(argv[++i]);
        else {
            fprintf(stderr, "usage: %s [--self-test] [--fail] [--sleep-ms N]\n",
                    argv[0]);
            return 2;
        }
    }

    printf("AU_DEMO_START pid=%ld uid=%ld argc=%d\n",
           (long)getpid(), (long)getuid(), argc);
    print_cap_eff();
    if (self_test)
        printf("AU_DEMO_SELFTEST_BEGIN\n");
    fflush(stdout);
    sleep_ms(ms);
    if (fail) {
        printf("AU_DEMO_FAIL code=3\n");
        fflush(stdout);
        return 3;
    }
    printf("AU_DEMO_OK\n");
    fflush(stdout);
    return 0;
}
