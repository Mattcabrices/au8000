/*
 * alsa-ctl-fixture-test.c — offline tests for the ALSA JSON reader.
 *
 * A fake backend supplies synthetic snd_ctl_elem_list/info/value responses, so
 * the JSON pipeline, pagination, type handling, bounds and read-error paths are
 * tested without an ALSA device. Expected JSON lives under fixtures/.
 *
 *   alsa-ctl-fixture-test                 compare against fixtures/
 *   alsa-ctl-fixture-test --emit DIR      write the fixtures (review, then commit)
 */
#define _POSIX_C_SOURCE 200809L
#include "alsa-ctl-reader.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NFAKE 9

struct fake_ctl {
    struct snd_ctl_elem_info info;
    struct snd_ctl_elem_value value;
    int read_rc;
    int read_calls;
};

static struct fake_ctl fakes[NFAKE];
static const char *enum_names[3] = { "Speakers", "HDMI", "Optical" };
static int failures;

static void check(const char *name, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

static void set_id(struct snd_ctl_elem_id *id, unsigned int numid, const char *name)
{
    memset(id, 0, sizeof *id);
    id->iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    id->numid = numid;
    snprintf((char *)id->name, sizeof id->name, "%s", name);
}

static void init_fakes(void)
{
    memset(fakes, 0, sizeof fakes);
    for (int i = 0; i < NFAKE; i++) {
        fakes[i].info.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
        fakes[i].info.access = SNDRV_CTL_ELEM_ACCESS_READ |
                               SNDRV_CTL_ELEM_ACCESS_WRITE;
        fakes[i].info.count = 1;
        fakes[i].value.id = fakes[i].info.id;
    }

    struct fake_ctl *c = &fakes[0];
    set_id(&c->info.id, 1, "Digital Playback Volume");
    c->info.type = SNDRV_CTL_ELEM_TYPE_INTEGER;
    c->info.count = 2;
    c->info.value.integer.min = 0;
    c->info.value.integer.max = 255;
    c->info.value.integer.step = 1;
    c->value.value.integer.value[0] = 200;
    c->value.value.integer.value[1] = 201;

    c = &fakes[1];
    set_id(&c->info.id, 2, "Mute");
    c->info.type = SNDRV_CTL_ELEM_TYPE_BOOLEAN;
    c->info.value.integer.min = 0;
    c->info.value.integer.max = 1;
    c->info.value.integer.step = 1;
    c->value.value.integer.value[0] = 0;

    c = &fakes[2];
    set_id(&c->info.id, 3, "Output Select");
    c->info.type = SNDRV_CTL_ELEM_TYPE_ENUMERATED;
    c->info.value.enumerated.items = 3;
    c->value.value.enumerated.item[0] = 1;

    c = &fakes[3];
    set_id(&c->info.id, 4, "Calibration");
    c->info.type = SNDRV_CTL_ELEM_TYPE_BYTES;
    c->info.access = SNDRV_CTL_ELEM_ACCESS_READ;
    c->info.count = 3;
    c->value.value.bytes.data[0] = 0x01;
    c->value.value.bytes.data[1] = 0xab;
    c->value.value.bytes.data[2] = 0xff;

    c = &fakes[4];
    set_id(&c->info.id, 5, "IEC958 In");
    c->info.type = SNDRV_CTL_ELEM_TYPE_IEC958;

    c = &fakes[5];
    set_id(&c->info.id, 6, "64-bit Counter");
#ifdef SNDRV_CTL_ELEM_TYPE_INTEGER64
    c->info.type = SNDRV_CTL_ELEM_TYPE_INTEGER64;
    c->info.count = 2;
    c->info.value.integer64.min = 0;
    c->info.value.integer64.max = 0xFFFFFFFFLL;
    c->info.value.integer64.step = 1;
    c->value.value.integer64.value[0] = 0x100000000LL;
    c->value.value.integer64.value[1] = 0x200000001LL;
#else
    c->info.type = SNDRV_CTL_ELEM_TYPE_INTEGER;
#endif

    c = &fakes[6];
    set_id(&c->info.id, 7, "Inactive Volume");
    c->info.type = SNDRV_CTL_ELEM_TYPE_INTEGER;
    c->info.access = SNDRV_CTL_ELEM_ACCESS_READ |
                     SNDRV_CTL_ELEM_ACCESS_INACTIVE;
    c->info.value.integer.min = 0;
    c->info.value.integer.max = 100;
    c->info.value.integer.step = 1;
    c->value.value.integer.value[0] = 42;

    c = &fakes[7];
    set_id(&c->info.id, 8, "Broken");
    c->info.type = SNDRV_CTL_ELEM_TYPE_INTEGER;
    c->info.access = SNDRV_CTL_ELEM_ACCESS_READ;
    c->info.value.integer.min = 0;
    c->info.value.integer.max = 10;
    c->info.value.integer.step = 1;
    c->read_rc = -EIO;

    c = &fakes[8];
    set_id(&c->info.id, 9, "Too Many Bytes");
    c->info.type = SNDRV_CTL_ELEM_TYPE_BYTES;
    c->info.access = SNDRV_CTL_ELEM_ACCESS_READ;
    c->info.count = 600;

    for (int i = 0; i < NFAKE; i++)
        fakes[i].value.id = fakes[i].info.id;
}

static struct fake_ctl *find_ctl(const struct snd_ctl_elem_id *id)
{
    for (int i = 0; i < NFAKE; i++) {
        if (fakes[i].info.id.iface == id->iface &&
            fakes[i].info.id.device == id->device &&
            fakes[i].info.id.subdevice == id->subdevice &&
            fakes[i].info.id.index == id->index &&
            !strcmp((const char *)fakes[i].info.id.name,
                    (const char *)id->name))
            return &fakes[i];
    }
    return NULL;
}

static int fake_open(void *ctx, int card)
{
    (void)ctx;
    return card == 0 ? 100 : -ENOENT;
}

static void fake_close(void *ctx, int fd)
{
    (void)ctx;
    (void)fd;
}

static int fake_count(void *ctx, int fd, unsigned int *count)
{
    (void)ctx;
    (void)fd;
    *count = NFAKE;
    return 0;
}

static int fake_card_info(void *ctx, int fd, struct snd_ctl_card_info *info)
{
    (void)ctx;
    (void)fd;
    memset(info, 0, sizeof *info);
    info->card = 0;
    snprintf((char *)info->id, sizeof info->id, "sdpaudio");
    snprintf((char *)info->driver, sizeof info->driver, "sdp");
    snprintf((char *)info->name, sizeof info->name, "SDP Audio");
    snprintf((char *)info->longname, sizeof info->longname, "SDP \"Audio\" \\ test");
    snprintf((char *)info->mixername, sizeof info->mixername, "sdp-mixer");
    snprintf((char *)info->components, sizeof info->components, "sdp-alsa");
    return 0;
}

static int fake_list(void *ctx, int fd, unsigned int offset, unsigned int space,
                     struct snd_ctl_elem_id *ids, unsigned int *used)
{
    (void)ctx;
    (void)fd;
    unsigned int n = 0;
    while (n < space && offset + n < NFAKE) {
        ids[n] = fakes[offset + n].info.id;
        n++;
    }
    *used = n;
    return 0;
}

static int fake_info(void *ctx, int fd, struct snd_ctl_elem_info *info)
{
    (void)ctx;
    (void)fd;
    struct fake_ctl *c = find_ctl(&info->id);
    if (!c)
        return -ENOENT;
    struct snd_ctl_elem_info out = c->info;
    out.id = info->id;
    out.id.numid = c->info.id.numid;
    if (out.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
        unsigned int item = info->value.enumerated.item;
        if (item < out.value.enumerated.items)
            snprintf(out.value.enumerated.name,
                     sizeof out.value.enumerated.name, "%s", enum_names[item]);
    }
    *info = out;
    return 0;
}

static int fake_value(void *ctx, int fd, struct snd_ctl_elem_value *value)
{
    (void)ctx;
    (void)fd;
    struct fake_ctl *c = find_ctl(&value->id);
    if (!c)
        return -ENOENT;
    c->read_calls++;
    if (c->read_rc)
        return c->read_rc;
    struct snd_ctl_elem_value out = c->value;
    out.id = c->info.id;
    *value = out;
    return 0;
}

static const struct acr_backend fake_backend = {
    .ctx = NULL,
    .open_card = fake_open,
    .close_card = fake_close,
    .get_count = fake_count,
    .get_card_info = fake_card_info,
    .list_ids = fake_list,
    .get_info = fake_info,
    .get_value = fake_value,
};

static char *dump(const struct acr_options *opt, size_t *len)
{
    char *buf = NULL;
    size_t cap = 0;
    FILE *f = open_memstream(&buf, &cap);
    if (!f)
        return NULL;
    int rc = acr_dump((struct acr_backend *)&fake_backend, opt, f);
    fclose(f);
    if (rc < 0) {
        free(buf);
        return NULL;
    }
    *len = cap;
    return buf;
}

static const struct acr_options pages[] = {
    { .card = 0, .offset = 0, .limit = 4, .values = 1 },
    { .card = 0, .offset = 4, .limit = 4, .values = 1 },
    { .card = 0, .offset = 8, .limit = 8, .values = 1 },
    { .card = 0, .offset = 2, .limit = 2, .values = 0 },
};
static const char *page_names[] = {
    "alsa-fake-page0.json",
    "alsa-fake-page1.json",
    "alsa-fake-page2.json",
    "alsa-fake-page3.json",
};

static unsigned char *load(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    if (n < 0 || n > (1 << 20)) {
        fclose(f);
        return NULL;
    }
    unsigned char *p = malloc((size_t)n);
    if (!p) {
        fclose(f);
        return NULL;
    }
    if (fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return p;
}

int main(int argc, char **argv)
{
    const char *emit_dir = NULL;
    if (argc == 3 && !strcmp(argv[1], "--emit"))
        emit_dir = argv[2];
    else if (argc != 1) {
        fprintf(stderr, "usage: %s [--emit DIR]\n", argv[0]);
        return 2;
    }

    acr_uapi_layout(stdout);
    init_fakes();

    for (size_t i = 0; i < sizeof pages / sizeof pages[0]; i++) {
        size_t len = 0;
        char *json = dump(&pages[i], &len);
        if (!json) {
            check("dump", 0);
            continue;
        }
        if (emit_dir) {
            char path[512];
            snprintf(path, sizeof path, "%s/%s", emit_dir, page_names[i]);
            FILE *f = fopen(path, "wb");
            if (f) {
                fwrite(json, 1, len, f);
                fclose(f);
                printf("WROTE %s %zu bytes\n", path, len);
            } else {
                check("write-fixture", 0);
            }
        } else {
            char path[512];
            snprintf(path, sizeof path, "tools/platform-port/fixtures/%s",
                     page_names[i]);
            size_t elen = 0;
            unsigned char *expected = load(path, &elen);
            if (!expected) {
                printf("MISSING %s (run with --emit tools/platform-port/fixtures)\n",
                       path);
                check(page_names[i], 0);
            } else {
                int same = elen == len && memcmp(expected, json, len) == 0;
                if (!same)
                    printf("  got: %.*s\n", (int)len, json);
                check(page_names[i], same);
                free(expected);
            }
        }
        free(json);
    }

    check("integer-read", fakes[0].read_calls == 1);
    check("boolean-read", fakes[1].read_calls == 1);
    check("enum-read", fakes[2].read_calls == 1);
    check("bytes-read", fakes[3].read_calls == 1);
    check("iec958-not-read", fakes[4].read_calls == 0);
    check("inactive-not-read", fakes[6].read_calls == 0);
    check("broken-read-attempted", fakes[7].read_calls == 1);
    check("too-many-not-read", fakes[8].read_calls == 0);

    printf("RESULT %s failures=%d\n",
           failures == 0 ? "ALSA_FIXTURE_OK" : "ALSA_FIXTURE_FAILED", failures);
    return failures == 0 ? 0 : 1;
}
