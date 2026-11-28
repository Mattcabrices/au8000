/*
 * alsa-ctl-reader.c — read-only ALSA control JSON reader.
 *
 * Only read-only ioctls are issued: PVERSION/CARD_INFO/ELEM_LIST/ELEM_INFO/
 * ELEM_READ. No mixer writes, no PCM open, no playback.
 */
#include "alsa-ctl-reader.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

/* The sizes below are the Linux 4.1 ARM32 UAPI ABI. They pin the ioctl
 * request encodings; a mismatch would make the kernel reject the ioctl. */
#if defined(__SIZEOF_LONG__) && __SIZEOF_LONG__ == 4 && \
    defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 4
_Static_assert(sizeof(struct snd_ctl_elem_id) == 64, "ARM32 elem_id");
_Static_assert(sizeof(struct snd_ctl_elem_list) == 72, "ARM32 elem_list");
_Static_assert(offsetof(struct snd_ctl_elem_list, pids) == 16, "ARM32 pids");
_Static_assert(sizeof(struct snd_ctl_elem_info) == 272, "ARM32 elem_info");
_Static_assert(offsetof(struct snd_ctl_elem_info, type) == 64, "ARM32 info type");
_Static_assert(offsetof(struct snd_ctl_elem_info, access) == 68, "ARM32 info access");
_Static_assert(offsetof(struct snd_ctl_elem_info, count) == 72, "ARM32 info count");
_Static_assert(offsetof(struct snd_ctl_elem_info, value) == 80, "ARM32 info value");
_Static_assert(sizeof(struct snd_ctl_elem_value) == 712, "ARM32 elem_value");
_Static_assert(offsetof(struct snd_ctl_elem_value, value) == 72, "ARM32 value union");
_Static_assert(sizeof(((struct snd_ctl_elem_value *)0)->value.integer.value) == 512,
               "ARM32 integer cap");
_Static_assert(sizeof(((struct snd_ctl_elem_value *)0)->value.integer64.value) == 512,
               "ARM32 integer64 cap");
_Static_assert(sizeof(((struct snd_ctl_elem_value *)0)->value.enumerated.item) == 512,
               "ARM32 enum cap");
_Static_assert(sizeof(((struct snd_ctl_elem_value *)0)->value.bytes.data) == 512,
               "ARM32 bytes cap");
#elif defined(__SIZEOF_LONG__) && __SIZEOF_LONG__ == 8
_Static_assert(sizeof(struct snd_ctl_elem_id) == 64, "host elem_id");
_Static_assert(sizeof(struct snd_ctl_elem_list) == 80, "host elem_list");
_Static_assert(offsetof(struct snd_ctl_elem_list, pids) == 16, "host pids");
_Static_assert(sizeof(struct snd_ctl_elem_info) == 272, "host elem_info");
_Static_assert(offsetof(struct snd_ctl_elem_info, value) == 80, "host info value");
_Static_assert(sizeof(struct snd_ctl_elem_value) == 1224, "host elem_value");
_Static_assert(offsetof(struct snd_ctl_elem_value, value) == 72, "host value union");
_Static_assert(sizeof(((struct snd_ctl_elem_value *)0)->value.integer.value) == 1024,
               "host integer cap");
_Static_assert(sizeof(((struct snd_ctl_elem_value *)0)->value.bytes.data) == 512,
               "host bytes cap");
#endif

static void json_strn(FILE *out, const unsigned char *s, size_t max)
{
    fputc('"', out);
    for (size_t i = 0; i < max && s[i]; i++) {
        unsigned char c = s[i];
        switch (c) {
        case '"':  fputs("\\\"", out); break;
        case '\\': fputs("\\\\", out); break;
        case '\b': fputs("\\b", out); break;
        case '\f': fputs("\\f", out); break;
        case '\n': fputs("\\n", out); break;
        case '\r': fputs("\\r", out); break;
        case '\t': fputs("\\t", out); break;
        default:
            if (c < 0x20)
                fprintf(out, "\\u%04x", c);
            else
                fputc(c, out);
        }
    }
    fputc('"', out);
}

static const char *type_name(unsigned int type)
{
    switch (type) {
    case SNDRV_CTL_ELEM_TYPE_BOOLEAN: return "BOOLEAN";
    case SNDRV_CTL_ELEM_TYPE_INTEGER: return "INTEGER";
    case SNDRV_CTL_ELEM_TYPE_ENUMERATED: return "ENUMERATED";
    case SNDRV_CTL_ELEM_TYPE_BYTES: return "BYTES";
    case SNDRV_CTL_ELEM_TYPE_IEC958: return "IEC958";
#ifdef SNDRV_CTL_ELEM_TYPE_INTEGER64
    case SNDRV_CTL_ELEM_TYPE_INTEGER64: return "INTEGER64";
#endif
    default: return "UNKNOWN";
    }
}

static size_t type_capacity(unsigned int type)
{
    switch (type) {
    case SNDRV_CTL_ELEM_TYPE_BOOLEAN:
    case SNDRV_CTL_ELEM_TYPE_INTEGER:
        return sizeof(((struct snd_ctl_elem_value *)0)->value.integer.value) /
               sizeof(long);
    case SNDRV_CTL_ELEM_TYPE_ENUMERATED:
        return sizeof(((struct snd_ctl_elem_value *)0)->value.enumerated.item) /
               sizeof(unsigned int);
    case SNDRV_CTL_ELEM_TYPE_BYTES:
        return sizeof(((struct snd_ctl_elem_value *)0)->value.bytes.data);
#ifdef SNDRV_CTL_ELEM_TYPE_INTEGER64
    case SNDRV_CTL_ELEM_TYPE_INTEGER64:
        return sizeof(((struct snd_ctl_elem_value *)0)->value.integer64.value) /
               sizeof(long long);
#endif
    default:
        return 0;
    }
}

static int type_supported(unsigned int type)
{
    return type_capacity(type) > 0;
}

static void emit_access(FILE *out, unsigned int access)
{
    fprintf(out, "\"access\":{\"read\":%d,\"write\":%d,\"volatile\":%d,"
                 "\"inactive\":%d}",
            (access & SNDRV_CTL_ELEM_ACCESS_READ) != 0,
            (access & SNDRV_CTL_ELEM_ACCESS_WRITE) != 0,
            (access & SNDRV_CTL_ELEM_ACCESS_VOLATILE) != 0,
            (access & SNDRV_CTL_ELEM_ACCESS_INACTIVE) != 0);
}

static void emit_enum_items(struct acr_backend *b, int fd,
                            const struct snd_ctl_elem_info *info, FILE *out)
{
    unsigned int items = info->value.enumerated.items;
    unsigned int shown = items > 256 ? 256 : items;
    int names_complete = 1;
    fputs(",\"items\":[", out);
    for (unsigned int i = 0; i < shown; i++) {
        struct snd_ctl_elem_info ni = *info;
        ni.value.enumerated.item = i;
        int rc = b->get_info(b->ctx, fd, &ni);
        if (i)
            fputc(',', out);
        if (rc < 0) {
            fprintf(out, "\"<error %d>\"", -rc);
            names_complete = 0;
        } else {
            json_strn(out, (const unsigned char *)ni.value.enumerated.name,
                      sizeof ni.value.enumerated.name);
        }
    }
    fputc(']', out);
    if (items > shown)
        fputs(",\"items_truncated\":true", out);
    if (!names_complete)
        fputs(",\"items_complete\":false", out);
}

static void emit_control(struct acr_backend *b, int fd,
                         const struct snd_ctl_elem_id *list_id,
                         const struct acr_options *opt, FILE *out,
                         unsigned int *failures)
{
    struct snd_ctl_elem_info info;
    memset(&info, 0, sizeof info);
    info.id = *list_id;
    int rc = b->get_info(b->ctx, fd, &info);
    if (rc < 0) {
        fputc('{', out);
        fprintf(out, "\"iface\":%u,\"device\":%u,\"subdevice\":%u,\"name\":",
                list_id->iface, list_id->device, list_id->subdevice);
        json_strn(out, (const unsigned char *)list_id->name,
                  sizeof list_id->name);
        fprintf(out, ",\"index\":%u,\"error\":\"elem-info\",\"errno\":%d}",
                list_id->index, -rc);
        (*failures)++;
        return;
    }

    unsigned int type = (unsigned int)info.type;
    size_t cap = type_capacity(type);
    fprintf(out, "{\"numid\":%u,\"iface\":%u,\"device\":%u,\"subdevice\":%u,"
                 "\"name\":",
            info.id.numid, info.id.iface, info.id.device, info.id.subdevice);
    json_strn(out, (const unsigned char *)info.id.name, sizeof info.id.name);
    fprintf(out, ",\"index\":%u,\"type\":\"%s\",\"count\":%u,",
            info.id.index, type_name(type), info.count);
    emit_access(out, info.access);

    if (!type_supported(type)) {
        fputs(",\"error\":\"unsupported-type\"", out);
        fputc('}', out);
        return;
    }
    if (info.count > cap) {
        fprintf(out, ",\"error\":\"count-exceeds-uapi\",\"capacity\":%zu", cap);
        fputc('}', out);
        return;
    }

    if (type == SNDRV_CTL_ELEM_TYPE_INTEGER ||
        type == SNDRV_CTL_ELEM_TYPE_BOOLEAN) {
        fprintf(out, ",\"min\":%ld,\"max\":%ld,\"step\":%ld",
                info.value.integer.min, info.value.integer.max,
                info.value.integer.step);
    }
#ifdef SNDRV_CTL_ELEM_TYPE_INTEGER64
    else if (type == SNDRV_CTL_ELEM_TYPE_INTEGER64) {
        fprintf(out, ",\"min\":%lld,\"max\":%lld,\"step\":%lld",
                (long long)info.value.integer64.min,
                (long long)info.value.integer64.max,
                (long long)info.value.integer64.step);
    }
#endif
    else if (type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
        emit_enum_items(b, fd, &info, out);
    }

    int readable = (info.access & SNDRV_CTL_ELEM_ACCESS_READ) != 0 &&
                   (info.access & SNDRV_CTL_ELEM_ACCESS_INACTIVE) == 0;
    if (!opt->values || !readable) {
        fputc('}', out);
        return;
    }

    struct snd_ctl_elem_value val;
    memset(&val, 0, sizeof val);
    val.id = info.id;
    rc = b->get_value(b->ctx, fd, &val);
    if (rc < 0) {
        fprintf(out, ",\"read_error\":\"%s\",\"errno\":%d",
                strerror(-rc), -rc);
        (*failures)++;
        fputc('}', out);
        return;
    }

    if (type == SNDRV_CTL_ELEM_TYPE_BOOLEAN ||
        type == SNDRV_CTL_ELEM_TYPE_INTEGER) {
        fputs(",\"values\":[", out);
        for (unsigned int i = 0; i < info.count; i++)
            fprintf(out, "%s%ld", i ? "," : "", val.value.integer.value[i]);
        fputc(']', out);
    }
#ifdef SNDRV_CTL_ELEM_TYPE_INTEGER64
    else if (type == SNDRV_CTL_ELEM_TYPE_INTEGER64) {
        fputs(",\"values\":[", out);
        for (unsigned int i = 0; i < info.count; i++)
            fprintf(out, "%s%lld", i ? "," : "",
                    (long long)val.value.integer64.value[i]);
        fputc(']', out);
    }
#endif
    else if (type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
        fputs(",\"values\":[", out);
        for (unsigned int i = 0; i < info.count; i++)
            fprintf(out, "%s%u", i ? "," : "", val.value.enumerated.item[i]);
        fputc(']', out);
    } else if (type == SNDRV_CTL_ELEM_TYPE_BYTES) {
        fputs(",\"bytes\":\"", out);
        for (unsigned int i = 0; i < info.count; i++)
            fprintf(out, "%02x", val.value.bytes.data[i]);
        fputc('"', out);
    }
    fputc('}', out);
}

static void emit_open_error(FILE *out, int card, int err, int first)
{
    if (!first)
        fputc(',', out);
    fprintf(out, "{\"index\":%d,\"error\":\"open\",\"errno\":%d,"
                 "\"message\":\"%s\"}", card, -err, strerror(-err));
}

int acr_dump(struct acr_backend *b, const struct acr_options *opt, FILE *out)
{
    if (!b || !opt || !out)
        return -EINVAL;
    unsigned int cards = 0, controls = 0, failures = 0;
    int first_card = 1;
    int lo = opt->card >= 0 ? opt->card : 0;
    int hi = opt->card >= 0 ? opt->card : 7;

    fputs("{\"schema\":\"au8000.alsa-controls.v1\",\"cards\":[", out);
    for (int card = lo; card <= hi; card++) {
        int fd = b->open_card(b->ctx, card);
        if (fd < 0) {
            if (opt->card >= 0 || (fd != -ENOENT && fd != -ENODEV)) {
                emit_open_error(out, card, fd, first_card);
                first_card = 0;
                failures++;
            }
            continue;
        }

        struct snd_ctl_card_info ci;
        memset(&ci, 0, sizeof ci);
        int rc = b->get_card_info(b->ctx, fd, &ci);
        unsigned int total = 0;
        if (rc == 0)
            rc = b->get_count(b->ctx, fd, &total);
        if (rc < 0) {
            if (!first_card)
                fputc(',', out);
            fprintf(out, "{\"index\":%d,\"error\":\"card\",\"errno\":%d,"
                         "\"message\":\"%s\"}", card, -rc, strerror(-rc));
            first_card = 0;
            failures++;
            b->close_card(b->ctx, fd);
            continue;
        }

        if (!first_card)
            fputc(',', out);
        first_card = 0;
        cards++;
        fprintf(out, "{\"index\":%d,\"id\":", card);
        json_strn(out, ci.id, sizeof ci.id);
        fputs(",\"driver\":", out);
        json_strn(out, ci.driver, sizeof ci.driver);
        fputs(",\"name\":", out);
        json_strn(out, ci.name, sizeof ci.name);
        fputs(",\"longname\":", out);
        json_strn(out, ci.longname, sizeof ci.longname);
        fputs(",\"mixer\":", out);
        json_strn(out, ci.mixername, sizeof ci.mixername);
        fputs(",\"components\":", out);
        json_strn(out, ci.components, sizeof ci.components);
        fprintf(out, ",\"count\":%u,\"offset\":%u,\"limit\":%u,"
                     "\"controls\":[",
                total, opt->offset, opt->limit);

        unsigned int emitted = 0;
        unsigned int off = opt->offset;
        int first_ctl = 1;
        while (off < total && emitted < opt->limit) {
            unsigned int want = total - off;
            if (want > 64)
                want = 64;
            if (want > opt->limit - emitted)
                want = opt->limit - emitted;
            struct snd_ctl_elem_id ids[64];
            unsigned int used = 0;
            rc = b->list_ids(b->ctx, fd, off, want, ids, &used);
            if (rc < 0) {
                if (!first_ctl)
                    fputc(',', out);
                fprintf(out, "{\"error\":\"elem-list\",\"errno\":%d}", -rc);
                failures++;
                break;
            }
            if (used == 0)
                break;
            for (unsigned int i = 0; i < used && emitted < opt->limit; i++) {
                if (!first_ctl)
                    fputc(',', out);
                first_ctl = 0;
                emit_control(b, fd, &ids[i], opt, out, &failures);
                emitted++;
                off++;
                controls++;
            }
            if (used < want)
                break;
        }

        fprintf(out, "],\"emitted\":%u,\"truncated\":%s}",
                emitted, (off < total) ? "true" : "false");
        b->close_card(b->ctx, fd);
    }
    fprintf(out, "],\"summary\":{\"cards\":%u,\"controls\":%u,"
                 "\"failures\":%u}}\n",
            cards, controls, failures);
    return ferror(out) ? -EIO : 0;
}

void acr_uapi_layout(FILE *out)
{
    fprintf(out, "ALSA_UAPI id=%zu list=%zu info=%zu value=%zu "
                 "pids_off=%zu type_off=%zu access_off=%zu count_off=%zu "
                 "value_off=%zu int_cap=%zu int64_cap=%zu enum_cap=%zu "
                 "bytes_cap=%zu\n",
            sizeof(struct snd_ctl_elem_id),
            sizeof(struct snd_ctl_elem_list),
            sizeof(struct snd_ctl_elem_info),
            sizeof(struct snd_ctl_elem_value),
            offsetof(struct snd_ctl_elem_list, pids),
            offsetof(struct snd_ctl_elem_info, type),
            offsetof(struct snd_ctl_elem_info, access),
            offsetof(struct snd_ctl_elem_info, count),
            offsetof(struct snd_ctl_elem_value, value),
            sizeof(((struct snd_ctl_elem_value *)0)->value.integer.value) /
                sizeof(long),
            sizeof(((struct snd_ctl_elem_value *)0)->value.integer64.value) /
                sizeof(long long),
            sizeof(((struct snd_ctl_elem_value *)0)->value.enumerated.item) /
                sizeof(unsigned int),
            sizeof(((struct snd_ctl_elem_value *)0)->value.bytes.data));
}

/* ------------------------------------------------------------------ real */

static int real_open(void *ctx, int card)
{
    (void)ctx;
    char path[64];
    snprintf(path, sizeof path, "/dev/snd/controlC%d", card);
    int flags = O_RDWR;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = open(path, flags);
    return fd < 0 ? -errno : fd;
}

static void real_close(void *ctx, int fd)
{
    (void)ctx;
    close(fd);
}

static int real_count(void *ctx, int fd, unsigned int *count)
{
    (void)ctx;
    struct snd_ctl_elem_list list;
    memset(&list, 0, sizeof list);
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0)
        return -errno;
    *count = list.count;
    return 0;
}

static int real_card_info(void *ctx, int fd, struct snd_ctl_card_info *info)
{
    (void)ctx;
    memset(info, 0, sizeof *info);
    if (ioctl(fd, SNDRV_CTL_IOCTL_CARD_INFO, info) < 0)
        return -errno;
    return 0;
}

static int real_list(void *ctx, int fd, unsigned int offset,
                     unsigned int space, struct snd_ctl_elem_id *ids,
                     unsigned int *used)
{
    (void)ctx;
    struct snd_ctl_elem_list list;
    memset(&list, 0, sizeof list);
    list.offset = offset;
    list.space = space;
    list.pids = ids;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0)
        return -errno;
    *used = list.used;
    return 0;
}

static int real_info(void *ctx, int fd, struct snd_ctl_elem_info *info)
{
    (void)ctx;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, info) < 0)
        return -errno;
    return 0;
}

static int real_value(void *ctx, int fd, struct snd_ctl_elem_value *value)
{
    (void)ctx;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, value) < 0)
        return -errno;
    return 0;
}

const struct acr_backend acr_real_backend = {
    .ctx = NULL,
    .open_card = real_open,
    .close_card = real_close,
    .get_count = real_count,
    .get_card_info = real_card_info,
    .list_ids = real_list,
    .get_info = real_info,
    .get_value = real_value,
};
