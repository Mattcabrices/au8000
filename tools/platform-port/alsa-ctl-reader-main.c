/*
 * alsa-ctl-reader-main.c — CLI for the read-only ALSA control JSON reader.
 *
 * Usage: alsa-ctl-reader [--card N] [--offset N] [--limit N] [--no-values] [--pretty]
 * Writes JSON to stdout and UAPI layout to stderr. Never writes a mixer control
 * and never opens a PCM device.
 */
#include "alsa-ctl-reader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--card N] [--offset N] [--limit N] [--no-values]\n",
            argv0);
}

int main(int argc, char **argv)
{
    struct acr_options opt = { .card = -1, .offset = 0, .limit = 300, .values = 1 };
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--card") && i + 1 < argc) {
            opt.card = atoi(argv[++i]);
            if (opt.card < 0 || opt.card > 31) {
                fprintf(stderr, "--card must be 0..31\n");
                return 2;
            }
        } else if (!strcmp(argv[i], "--offset") && i + 1 < argc) {
            long v = atol(argv[++i]);
            if (v < 0 || v > 65535) {
                fprintf(stderr, "--offset must be 0..65535\n");
                return 2;
            }
            opt.offset = (unsigned int)v;
        } else if (!strcmp(argv[i], "--limit") && i + 1 < argc) {
            long v = atol(argv[++i]);
            if (v < 1 || v > 4096) {
                fprintf(stderr, "--limit must be 1..4096\n");
                return 2;
            }
            opt.limit = (unsigned int)v;
        } else if (!strcmp(argv[i], "--no-values")) {
            opt.values = 0;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    acr_uapi_layout(stderr);
    int rc = acr_dump((struct acr_backend *)&acr_real_backend, &opt, stdout);
    if (rc < 0) {
        fprintf(stderr, "dump failed: %s\n", strerror(-rc));
        return 1;
    }
    return 0;
}
