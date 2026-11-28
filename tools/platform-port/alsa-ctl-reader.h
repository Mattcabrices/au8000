/*
 * alsa-ctl-reader.h — read-only ALSA control metadata/value reader.
 *
 * Uses only PVERSION, CARD_INFO, ELEM_LIST, ELEM_INFO and ELEM_READ. It never
 * calls ELEM_WRITE/ADD/REPLACE/LOCK and never opens a PCM device. The control
 * device is opened O_RDWR because that is the established compatible mode for
 * the ioctl set; no write ioctl is issued.
 *
 * The backend indirection exists so host tests can feed synthetic
 * snd_ctl_elem_list/info/value responses without an ALSA device.
 */
#ifndef ALSA_CTL_READER_H
#define ALSA_CTL_READER_H

#include <stdio.h>
#include <sound/asound.h>

struct acr_backend {
    void *ctx;
    int  (*open_card)(void *ctx, int card);          /* fd or -errno */
    void (*close_card)(void *ctx, int fd);
    int  (*get_count)(void *ctx, int fd, unsigned int *count);
    int  (*get_card_info)(void *ctx, int fd, struct snd_ctl_card_info *info);
    int  (*list_ids)(void *ctx, int fd, unsigned int offset, unsigned int space,
                     struct snd_ctl_elem_id *ids, unsigned int *used);
    int  (*get_info)(void *ctx, int fd, struct snd_ctl_elem_info *info);
    int  (*get_value)(void *ctx, int fd, struct snd_ctl_elem_value *value);
};

struct acr_options {
    int card;                 /* -1 = all cards 0..7 */
    unsigned int offset;      /* first control per card */
    unsigned int limit;       /* max controls emitted per card */
    int values;               /* 1 = read values; 0 = metadata only */
};

/* Emits one JSON document to out. Returns 0 on success, negative on write error. */
int acr_dump(struct acr_backend *backend, const struct acr_options *opt, FILE *out);

/* Prints the compiled UAPI struct sizes/offsets (for evidence logs). */
void acr_uapi_layout(FILE *out);

extern const struct acr_backend acr_real_backend;

#endif /* ALSA_CTL_READER_H */
