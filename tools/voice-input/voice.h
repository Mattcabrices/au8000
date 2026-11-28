/* voice.h — bounded, provider-neutral audio-to-text boundary for AU8000.
 *
 * Capture today is a synthetic WAV/PCM file. A future remote-mic source only
 * has to produce the same vi_audio buffer; the STT provider and the AUC1
 * submit path do not care where the samples came from.
 *
 * No shell, no clipboard, no command interpretation. A transcript is text.
 */
#ifndef AU8000_VOICE_H
#define AU8000_VOICE_H

#include <stddef.h>
#include <stdint.h>

#define VI_MAX_AUDIO_BYTES (8u * 1024u * 1024u) /* DeepSeek ASR: 8 MiB */
#define VI_MAX_AUDIO_SECONDS 120u               /* DeepSeek ASR: 120 s */
#define VI_MAX_TEXT_BYTES 1500u                 /* both chat apps' SUBMIT cap */
#define VI_MAX_REPLY_BYTES 65536u               /* AUC1 reply cap */

/* Exit codes used by voice-input. AUC1 server results stay in the appctl
 * convention: exit 10 + result code. */
enum {
    VI_EXIT_OK = 0,
    VI_EXIT_USAGE = 2,
    VI_EXIT_CONNECT = 3,
    VI_EXIT_TIMEOUT = 4,
    VI_EXIT_PROTOCOL = 5,
    VI_EXIT_IO = 6,
    VI_EXIT_FORMAT = 7,
    VI_EXIT_TOO_LARGE = 8,
    VI_EXIT_TOO_LONG = 9,
    VI_EXIT_NETWORK = 20,
    VI_EXIT_STT_HTTP = 21,
    VI_EXIT_STT_BAD = 22,
    VI_EXIT_CANCELLED = 23,
    VI_EXIT_MEMORY = 24,
    VI_EXIT_INTERNAL = 25
};

/* A complete canonical WAV file held in memory. */
struct vi_audio {
    uint8_t *wav;
    size_t wav_len;
    size_t data_off;
    size_t data_len;
    uint32_t sample_rate;
    uint16_t channels;
    uint32_t duration_ms;
};

/* Load and validate a 16-bit PCM WAV. Rejects anything outside the ASR
 * contract (format, rates, channels, 8 MiB, 120 s). Returns a VI_EXIT_* code. */
int vi_wav_load(const char *path, struct vi_audio *out, char *err, size_t errcap);

/* Headerless 16-bit little-endian PCM: canonical WAV is built in memory. */
int vi_pcm_load(const char *path, uint32_t sample_rate, uint16_t channels,
                struct vi_audio *out, char *err, size_t errcap);

/* Wrap already-read PCM bytes. Copies into a newly allocated WAV. */
int vi_wav_from_pcm(const uint8_t *pcm, size_t len, uint32_t sample_rate,
                    uint16_t channels, struct vi_audio *out, char *err,
                    size_t errcap);

/* Deterministic synthetic fixture: 440 Hz tone, low amplitude. Test only. */
int vi_wav_write_fixture(const char *path, uint32_t sample_rate,
                         uint16_t channels, uint32_t seconds, char *err,
                         size_t errcap);

void vi_audio_free(struct vi_audio *a);

/* Strict UTF-8 and the shared chat-submit rules. Returns 0 on success. */
int vi_utf8_valid(const char *s, size_t n);
int vi_text_valid(const char *s, size_t n, char *err, size_t errcap);

/* Submit one explicit transcript over AUC1. One connect, one send, no retry.
 * Returns 0 on server OK, VI_EXIT_CONNECT/TIMEOUT/PROTOCOL, or 10+server result. */
int auc1_submit(const char *socket_path, const char *text, size_t len,
                int timeout_ms, uint32_t *server_result, char *err,
                size_t errcap);

const char *vi_auc1_result_name(uint32_t result);

/* ---- DeepSeek ASR transport (Zig, HTTPS with embedded CA roots) ---- */

struct voice_asr_request {
    const char *url;          /* https:// only */
    const char *ca_file;      /* "" uses the embedded Mozilla bundle */
    const uint8_t *api_key;
    size_t api_key_len;
    const uint8_t *wav;
    size_t wav_len;
    size_t max_response;
};

struct voice_asr_result {
    int32_t status;           /* 0 OK, or Zig E_* status */
    int32_t http_status;
    char request_id[128];
    char message[256];
    uint64_t duration_ms;
    uint8_t *text;            /* malloc'd UTF-8, may contain NUL bytes */
    size_t text_len;
};

int voice_asr_transcribe(const struct voice_asr_request *req,
                         struct voice_asr_result *res);
void voice_asr_free(struct voice_asr_result *res);

#endif
