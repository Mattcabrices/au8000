/* wav.c — strict, bounded WAV/PCM loading and synthetic fixtures. */
#include "voice.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WAV_HEADER_BYTES 44u
#define PCM_BLOCK_ALIGN(ch) ((uint32_t)(ch) * 2u)

static void seterr(char *err, size_t cap, const char *msg)
{
    if (cap) {
        snprintf(err, cap, "%s", msg);
    }
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static int rate_allowed(uint32_t rate)
{
    switch (rate) {
    case 8000:
    case 16000:
    case 22050:
    case 24000:
    case 32000:
    case 44100:
    case 48000:
        return 1;
    default:
        return 0;
    }
}

int vi_utf8_valid(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        size_t need;
        uint32_t cp;
        if (c < 0x80) {
            i++;
            continue;
        } else if ((c & 0xe0) == 0xc0) {
            need = 1;
            cp = (uint32_t)(c & 0x1f);
        } else if ((c & 0xf0) == 0xe0) {
            need = 2;
            cp = (uint32_t)(c & 0x0f);
        } else if ((c & 0xf8) == 0xf0) {
            need = 3;
            cp = (uint32_t)(c & 0x07);
        } else {
            return 0;
        }
        if (n - i <= need) {
            return 0;
        }
        for (size_t k = 1; k <= need; k++) {
            unsigned char d = (unsigned char)s[i + k];
            if ((d & 0xc0) != 0x80) {
                return 0;
            }
            cp = (cp << 6) | (uint32_t)(d & 0x3f);
        }
        if ((need == 1 && cp < 0x80) || (need == 2 && cp < 0x800) ||
            (need == 3 && cp < 0x10000) || cp > 0x10ffff ||
            (cp >= 0xd800 && cp <= 0xdfff)) {
            return 0;
        }
        i += need + 1;
    }
    return 1;
}

int vi_text_valid(const char *s, size_t n, char *err, size_t errcap)
{
    int nonblank = 0;
    if (!s || n == 0 || n > VI_MAX_TEXT_BYTES) {
        seterr(err, errcap, "transcript must be 1..1500 bytes");
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0) {
            seterr(err, errcap, "transcript contains NUL");
            return -1;
        }
        if (c < 0x20 && c != '\n' && c != '\t') {
            seterr(err, errcap, "transcript contains a control character");
            return -1;
        }
        if (c != ' ' && c != '\n' && c != '\t') {
            nonblank = 1;
        }
    }
    if (!vi_utf8_valid(s, n)) {
        seterr(err, errcap, "transcript is not valid UTF-8");
        return -1;
    }
    if (!nonblank) {
        seterr(err, errcap, "transcript is blank");
        return -1;
    }
    return 0;
}

void vi_audio_free(struct vi_audio *a)
{
    if (a) {
        free(a->wav);
        memset(a, 0, sizeof(*a));
    }
}

int vi_wav_from_pcm(const uint8_t *pcm, size_t len, uint32_t sample_rate,
                    uint16_t channels, struct vi_audio *out, char *err,
                    size_t errcap)
{
    uint32_t align;
    uint64_t duration_ms;
    uint8_t *wav;

    memset(out, 0, sizeof(*out));
    if (!rate_allowed(sample_rate)) {
        seterr(err, errcap, "sample rate must be 8000..48000 (WAV list)");
        return VI_EXIT_FORMAT;
    }
    if (channels != 1 && channels != 2) {
        seterr(err, errcap, "channels must be 1 or 2");
        return VI_EXIT_FORMAT;
    }
    align = PCM_BLOCK_ALIGN(channels);
    if (len == 0 || len % align != 0) {
        seterr(err, errcap, "PCM length is empty or not 16-bit aligned");
        return VI_EXIT_FORMAT;
    }
    if (len > VI_MAX_AUDIO_BYTES - WAV_HEADER_BYTES) {
        seterr(err, errcap, "audio exceeds the 8 MiB API limit");
        return VI_EXIT_TOO_LARGE;
    }
    if ((uint64_t)len >
        (uint64_t)VI_MAX_AUDIO_SECONDS * sample_rate * align) {
        seterr(err, errcap, "audio exceeds the 120 second API limit");
        return VI_EXIT_TOO_LONG;
    }
    duration_ms = (uint64_t)len * 1000u / ((uint64_t)sample_rate * align);
    wav = malloc(WAV_HEADER_BYTES + len);
    if (!wav) {
        seterr(err, errcap, "out of memory");
        return VI_EXIT_MEMORY;
    }
    memcpy(wav, "RIFF", 4);
    wr32(wav + 4, (uint32_t)(36u + len));
    memcpy(wav + 8, "WAVE", 4);
    memcpy(wav + 12, "fmt ", 4);
    wr32(wav + 16, 16);
    wr16(wav + 20, 1); /* PCM */
    wr16(wav + 22, channels);
    wr32(wav + 24, sample_rate);
    wr32(wav + 28, sample_rate * align);
    wr16(wav + 32, (uint16_t)align);
    wr16(wav + 34, 16);
    memcpy(wav + 36, "data", 4);
    wr32(wav + 40, (uint32_t)len);
    memcpy(wav + WAV_HEADER_BYTES, pcm, len);

    out->wav = wav;
    out->wav_len = WAV_HEADER_BYTES + len;
    out->data_off = WAV_HEADER_BYTES;
    out->data_len = len;
    out->sample_rate = sample_rate;
    out->channels = channels;
    out->duration_ms = (uint32_t)duration_ms;
    return VI_EXIT_OK;
}

int vi_wav_load(const char *path, struct vi_audio *out, char *err,
                size_t errcap)
{
    FILE *f = NULL;
    long sz;
    uint8_t *buf = NULL;
    size_t size, pos, limit;
    int have_fmt = 0, have_data = 0;
    uint16_t format = 0, channels = 0, bits = 0, block_align = 0;
    uint32_t rate = 0, byte_rate = 0, data_off = 0, data_len = 0;
    int rc = VI_EXIT_IO;

    memset(out, 0, sizeof(*out));
    f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errcap, "open %s: %s", path, strerror(errno));
        return VI_EXIT_IO;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0) {
        snprintf(err, errcap, "seek %s: %s", path, strerror(errno));
        goto done;
    }
    if (sz == 0) {
        seterr(err, errcap, "audio file is empty");
        rc = VI_EXIT_FORMAT;
        goto done;
    }
    if ((unsigned long)sz > (unsigned long)VI_MAX_AUDIO_BYTES) {
        seterr(err, errcap, "audio exceeds the 8 MiB API limit");
        rc = VI_EXIT_TOO_LARGE;
        goto done;
    }
    size = (size_t)sz;
    buf = malloc(size);
    if (!buf) {
        seterr(err, errcap, "out of memory");
        rc = VI_EXIT_MEMORY;
        goto done;
    }
    if (fread(buf, 1, size, f) != size) {
        snprintf(err, errcap, "read %s: %s", path, strerror(errno));
        goto done;
    }
    if (size < WAV_HEADER_BYTES || memcmp(buf, "RIFF", 4) != 0 ||
        memcmp(buf + 8, "WAVE", 4) != 0) {
        seterr(err, errcap, "not a RIFF/WAVE file");
        rc = VI_EXIT_FORMAT;
        goto done;
    }
    limit = (size_t)rd32(buf + 4) + 8u;
    if (limit < 12u || limit > size) {
        seterr(err, errcap, "invalid RIFF size");
        rc = VI_EXIT_FORMAT;
        goto done;
    }
    pos = 12;
    while (pos + 8 <= limit) {
        uint32_t csize = rd32(buf + pos + 4);
        size_t body = pos + 8;
        size_t next;
        if ((uint64_t)body + csize > (uint64_t)limit) {
            seterr(err, errcap, "truncated WAV chunk");
            rc = VI_EXIT_FORMAT;
            goto done;
        }
        next = body + csize + (csize & 1u);
        if (memcmp(buf + pos, "fmt ", 4) == 0) {
            if (csize < 16u) {
                seterr(err, errcap, "short fmt chunk");
                rc = VI_EXIT_FORMAT;
                goto done;
            }
            format = rd16(buf + body);
            channels = rd16(buf + body + 2);
            rate = rd32(buf + body + 4);
            byte_rate = rd32(buf + body + 8);
            block_align = rd16(buf + body + 12);
            bits = rd16(buf + body + 14);
            have_fmt = 1;
        } else if (memcmp(buf + pos, "data", 4) == 0) {
            data_off = (uint32_t)body;
            data_len = csize;
            have_data = 1;
        }
        pos = next;
    }
    if (!have_fmt || !have_data) {
        seterr(err, errcap, "WAV is missing fmt or data");
        rc = VI_EXIT_FORMAT;
        goto done;
    }
    if (format != 1 || bits != 16) {
        seterr(err, errcap, "only 16-bit PCM WAV is accepted");
        rc = VI_EXIT_FORMAT;
        goto done;
    }
    if (channels != 1 && channels != 2) {
        seterr(err, errcap, "channels must be 1 or 2");
        rc = VI_EXIT_FORMAT;
        goto done;
    }
    if (!rate_allowed(rate)) {
        seterr(err, errcap, "sample rate is not in the API list");
        rc = VI_EXIT_FORMAT;
        goto done;
    }
    if (block_align != PCM_BLOCK_ALIGN(channels) ||
        byte_rate != (uint32_t)rate * block_align) {
        seterr(err, errcap, "inconsistent WAV block/byte rate");
        rc = VI_EXIT_FORMAT;
        goto done;
    }
    if (data_len == 0 || data_len % block_align != 0) {
        seterr(err, errcap, "empty or misaligned audio data");
        rc = VI_EXIT_FORMAT;
        goto done;
    }
    if ((uint64_t)data_len >
        (uint64_t)VI_MAX_AUDIO_SECONDS * byte_rate) {
        seterr(err, errcap, "audio exceeds the 120 second API limit");
        rc = VI_EXIT_TOO_LONG;
        goto done;
    }
    out->duration_ms = (uint32_t)((uint64_t)data_len * 1000u /
                                  (uint64_t)byte_rate);
    out->wav = buf;
    out->wav_len = size;
    out->data_off = data_off;
    out->data_len = data_len;
    out->sample_rate = rate;
    out->channels = channels;
    buf = NULL;
    rc = VI_EXIT_OK;

done:
    free(buf);
    if (f) {
        fclose(f);
    }
    if (rc != VI_EXIT_OK) {
        vi_audio_free(out);
    }
    return rc;
}

int vi_pcm_load(const char *path, uint32_t sample_rate, uint16_t channels,
                struct vi_audio *out, char *err, size_t errcap)
{
    FILE *f;
    long sz;
    uint8_t *pcm;
    int rc;

    memset(out, 0, sizeof(*out));
    f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errcap, "open %s: %s", path, strerror(errno));
        return VI_EXIT_IO;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0) {
        snprintf(err, errcap, "seek %s: %s", path, strerror(errno));
        fclose(f);
        return VI_EXIT_IO;
    }
    if (sz <= 0 || (unsigned long)sz > VI_MAX_AUDIO_BYTES - WAV_HEADER_BYTES) {
        seterr(err, errcap, "PCM is empty or exceeds the 8 MiB API limit");
        fclose(f);
        return VI_EXIT_TOO_LARGE;
    }
    pcm = malloc((size_t)sz);
    if (!pcm) {
        seterr(err, errcap, "out of memory");
        fclose(f);
        return VI_EXIT_MEMORY;
    }
    if (fread(pcm, 1, (size_t)sz, f) != (size_t)sz) {
        snprintf(err, errcap, "read %s: %s", path, strerror(errno));
        free(pcm);
        fclose(f);
        return VI_EXIT_IO;
    }
    fclose(f);
    rc = vi_wav_from_pcm(pcm, (size_t)sz, sample_rate, channels, out, err,
                         errcap);
    free(pcm);
    return rc;
}

int vi_wav_write_fixture(const char *path, uint32_t sample_rate,
                         uint16_t channels, uint32_t seconds, char *err,
                         size_t errcap)
{
    uint32_t frames, samples;
    size_t len;
    uint8_t *pcm;
    struct vi_audio a;
    FILE *f;
    int rc;
    static double phase;

    if (seconds == 0 || seconds > VI_MAX_AUDIO_SECONDS) {
        seterr(err, errcap, "fixture seconds must be 1..120");
        return VI_EXIT_USAGE;
    }
    if (!rate_allowed(sample_rate) || (channels != 1 && channels != 2)) {
        seterr(err, errcap, "bad fixture format");
        return VI_EXIT_USAGE;
    }
    frames = sample_rate * seconds;
    samples = frames * channels;
    len = (size_t)samples * 2u;
    if (len > VI_MAX_AUDIO_BYTES - WAV_HEADER_BYTES) {
        seterr(err, errcap, "fixture exceeds 8 MiB");
        return VI_EXIT_TOO_LARGE;
    }
    pcm = malloc(len);
    if (!pcm) {
        seterr(err, errcap, "out of memory");
        return VI_EXIT_MEMORY;
    }
    for (uint32_t i = 0; i < frames; i++) {
        int32_t v = (int32_t)(sin(phase) * 3000.0);
        phase += 2.0 * 3.14159265358979323846 * 440.0 / (double)sample_rate;
        if (phase > 2.0 * 3.14159265358979323846) {
            phase -= 2.0 * 3.14159265358979323846;
        }
        if (v > 32767) {
            v = 32767;
        }
        if (v < -32768) {
            v = -32768;
        }
        for (uint16_t c = 0; c < channels; c++) {
            size_t off = ((size_t)i * channels + c) * 2u;
            pcm[off] = (uint8_t)(uint16_t)(int16_t)v;
            pcm[off + 1] = (uint8_t)((uint16_t)(int16_t)v >> 8);
        }
    }
    rc = vi_wav_from_pcm(pcm, len, sample_rate, channels, &a, err, errcap);
    free(pcm);
    if (rc != VI_EXIT_OK) {
        return rc;
    }
    f = fopen(path, "wb");
    if (!f) {
        snprintf(err, errcap, "open %s: %s", path, strerror(errno));
        vi_audio_free(&a);
        return VI_EXIT_IO;
    }
    if (fwrite(a.wav, 1, a.wav_len, f) != a.wav_len || fclose(f) != 0) {
        snprintf(err, errcap, "write %s: %s", path, strerror(errno));
        vi_audio_free(&a);
        return VI_EXIT_IO;
    }
    vi_audio_free(&a);
    return VI_EXIT_OK;
}
