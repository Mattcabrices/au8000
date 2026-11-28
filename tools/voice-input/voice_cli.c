/* voice_cli.c — local audio-to-text prototype for the AU8000 apps.
 *
 * Contract:
 *   - transcribe prints text; it never sends it anywhere.
 *   - submit sends exactly one explicit transcript over AUC1.
 *   - run only submits when --send is present.
 * No shell, clipboard or command interpretation is used anywhere.
 */
#include "voice.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEFAULT_ASR_URL "https://api.deepseek.com/v1/tools/asr"
#define DEFAULT_FIXTURE_TEXT "fixture transcript: 440 Hz test tone"

void voice_asr_free(struct voice_asr_result *res)
{
    if (res) {
        free(res->text);
        res->text = NULL;
        res->text_len = 0;
    }
}

static int usage(FILE *f)
{
    fprintf(f,
        "usage:\n"
        "  voice-input transcribe --wav FILE [options]\n"
        "  voice-input submit --socket PATH (--text TEXT | --text-file FILE)\n"
        "  voice-input run --wav FILE (--socket PATH --send | --out FILE)\n"
        "  voice-input make-fixture --out FILE [--rate N] [--channels N] [--seconds N]\n"
        "\n"
        "transcribe options:\n"
        "  --pcm FILE             headerless s16le PCM instead of --wav\n"
        "  --rate N --channels N  required format for --pcm (default channels 1)\n"
        "  --provider NAME        fixture (default) or deepseek\n"
        "  --fixture-text TEXT    text returned by the fixture provider\n"
        "  --key-file FILE        DeepSeek key file (or DEEPSEEK_API_KEY env)\n"
        "  --url URL              default %s\n"
        "  --ca FILE              CA bundle; empty uses the embedded Mozilla roots\n"
        "  --deadline SEC         kill the request after SEC seconds (default 60)\n"
        "  --out FILE             write the exact transcript, no extra newline\n"
        "  --json                 print {\"text\",\"duration_ms\",\"request_id\"}\n"
        "submit options:\n"
        "  --timeout-ms N         connect/reply deadline (default 5000)\n"
        "  --text-file -          read the transcript from stdin\n"
        "\n"
        "run options: transcribe options plus --socket PATH and --send.\n"
        "Without --send, run only prints the transcript.\n"
        "\n"
        "A transcript is text for the chat app. It is never executed.\n",
        DEFAULT_ASR_URL);
    return VI_EXIT_USAGE;
}

static void help_exit(void)
{
    usage(stdout);
    exit(VI_EXIT_OK);
}

static int parse_u32(const char *s, uint32_t *out)
{
    char *end = NULL;
    unsigned long v;
    errno = 0;
    v = strtoul(s, &end, 10);
    if (errno || !end || *end || v > 0xfffffffful) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) {
        *v++ = 0;
    }
}

static int load_audio(const char *wav, const char *pcm, uint32_t rate,
                      uint16_t channels, struct vi_audio *a, char *err,
                      size_t errcap)
{
    if ((wav != NULL) == (pcm != NULL)) {
        snprintf(err, errcap, "use exactly one of --wav or --pcm");
        return VI_EXIT_USAGE;
    }
    if (wav) {
        return vi_wav_load(wav, a, err, errcap);
    }
    if (rate == 0) {
        snprintf(err, errcap, "--pcm requires --rate");
        return VI_EXIT_USAGE;
    }
    return vi_pcm_load(pcm, rate, channels, a, err, errcap);
}

static int read_key(const char *path, char *key, size_t cap, char *err,
                    size_t errcap)
{
    FILE *f;
    size_t n;
    if (!path) {
        const char *env = getenv("DEEPSEEK_API_KEY");
        if (!env || !*env) {
            snprintf(err, errcap, "no key: use --key-file or DEEPSEEK_API_KEY");
            return VI_EXIT_USAGE;
        }
        n = strlen(env);
        if (n >= cap) {
            snprintf(err, errcap, "API key is too long");
            return VI_EXIT_USAGE;
        }
        memcpy(key, env, n);
        key[n] = 0;
    } else {
        f = fopen(path, "rb");
        if (!f) {
            snprintf(err, errcap, "open key file: %s", strerror(errno));
            return VI_EXIT_IO;
        }
        n = fread(key, 1, cap - 1, f);
        if (ferror(f)) {
            snprintf(err, errcap, "read key file: %s", strerror(errno));
            fclose(f);
            wipe(key, cap);
            return VI_EXIT_IO;
        }
        if (n == cap - 1) {
            int extra = fgetc(f);
            if (extra != EOF) {
                snprintf(err, errcap, "API key is too long");
                fclose(f);
                wipe(key, cap);
                return VI_EXIT_USAGE;
            }
        }
        if (fclose(f) != 0) {
            snprintf(err, errcap, "read key file: %s", strerror(errno));
            wipe(key, cap);
            return VI_EXIT_IO;
        }
        key[n] = 0;
        while (n && (key[n - 1] == '\n' || key[n - 1] == '\r')) {
            key[--n] = 0;
        }
    }
    if (n < 1 || n > 512) {
        snprintf(err, errcap, "API key must be 1..512 characters");
        wipe(key, cap);
        return VI_EXIT_USAGE;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)key[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) {
            snprintf(err, errcap, "API key has an unexpected character");
            wipe(key, cap);
            return VI_EXIT_USAGE;
        }
    }
    return VI_EXIT_OK;
}

static int map_asr_status(int status, int http_status)
{
    if (status == 0) {
        return VI_EXIT_OK;
    }
    if (status == 1) {
        return VI_EXIT_USAGE;
    }
    if (status == 2 || status == 3) {
        return VI_EXIT_NETWORK;
    }
    if (status == 4) {
        return VI_EXIT_TOO_LARGE;
    }
    if (status == 5) {
        return VI_EXIT_STT_BAD;
    }
    if (status == 6) {
        return VI_EXIT_MEMORY;
    }
    if (status == 7) {
        if (http_status == 408 || http_status == 504) {
            return VI_EXIT_TIMEOUT;
        }
        return VI_EXIT_STT_HTTP;
    }
    return VI_EXIT_INTERNAL;
}

static int write_out(const char *path, const char *s, size_t n, char *err,
                     size_t errcap)
{
    FILE *f = path ? fopen(path, "wb") : stdout;
    int bad;
    if (!f) {
        snprintf(err, errcap, "open %s: %s", path, strerror(errno));
        return VI_EXIT_IO;
    }
    bad = fwrite(s, 1, n, f) != n;
    if (path && fclose(f) != 0) {
        bad = 1;
    }
    if (bad) {
        snprintf(err, errcap, "write %s: %s", path ? path : "stdout",
                 strerror(errno));
        return VI_EXIT_IO;
    }
    if (!path) {
        fputc('\n', stdout);
        fflush(stdout);
    }
    return VI_EXIT_OK;
}

static void print_json_string(const char *s, size_t n)
{
    putchar('"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':
            fputs("\\\"", stdout);
            break;
        case '\\':
            fputs("\\\\", stdout);
            break;
        case '\n':
            fputs("\\n", stdout);
            break;
        case '\t':
            fputs("\\t", stdout);
            break;
        case '\r':
            fputs("\\r", stdout);
            break;
        default:
            if (c < 0x20) {
                printf("\\u%04x", c);
            } else {
                putchar(c);
            }
        }
    }
    putchar('"');
}

struct transcribe_opts {
    const char *wav, *pcm, *provider, *fixture_text, *key_file, *url, *ca;
    const char *out;
    uint32_t rate, channels, deadline;
    int json;
};

static int do_transcribe(const struct transcribe_opts *o, char **text_out,
                         size_t *len_out, char *request_id, size_t ridcap,
                         uint32_t *duration_ms, char *err, size_t errcap)
{
    struct vi_audio audio;
    struct voice_asr_result res;
    char key[513];
    uint32_t audio_duration;
    int rc;

    memset(&audio, 0, sizeof(audio));
    memset(&res, 0, sizeof(res));
    memset(key, 0, sizeof(key));
    rc = load_audio(o->wav, o->pcm, o->rate, o->channels, &audio, err, errcap);
    if (rc != VI_EXIT_OK) {
        return rc;
    }
    audio_duration = audio.duration_ms;
    *duration_ms = audio_duration;
    if (!o->provider || strcmp(o->provider, "fixture") == 0) {
        const char *t = o->fixture_text ? o->fixture_text : DEFAULT_FIXTURE_TEXT;
        size_t n = strlen(t);
        char *copy = malloc(n + 1);
        if (!copy) {
            vi_audio_free(&audio);
            snprintf(err, errcap, "out of memory");
            return VI_EXIT_MEMORY;
        }
        memcpy(copy, t, n + 1);
        *text_out = copy;
        *len_out = n;
        if (ridcap) {
            request_id[0] = 0;
        }
        vi_audio_free(&audio);
        return VI_EXIT_OK;
    }
    if (strcmp(o->provider, "deepseek") != 0) {
        vi_audio_free(&audio);
        snprintf(err, errcap, "unknown provider (fixture or deepseek)");
        return VI_EXIT_USAGE;
    }
    rc = read_key(o->key_file, key, sizeof(key), err, errcap);
    if (rc != VI_EXIT_OK) {
        vi_audio_free(&audio);
        return rc;
    }
    {
        struct voice_asr_request req;
        req.url = (o->url && *o->url) ? o->url : DEFAULT_ASR_URL;
        if (strncmp(req.url, "https://", 8) != 0) {
            vi_audio_free(&audio);
            wipe(key, sizeof(key));
            snprintf(err, errcap, "ASR URL must start with https://");
            return VI_EXIT_USAGE;
        }
        req.ca_file = o->ca ? o->ca : "";
        req.api_key = (const uint8_t *)key;
        req.api_key_len = strlen(key);
        req.wav = audio.wav;
        req.wav_len = audio.wav_len;
        req.max_response = VI_MAX_REPLY_BYTES;
        alarm(o->deadline ? o->deadline : 60);
        rc = voice_asr_transcribe(&req, &res);
        alarm(0);
        wipe(key, sizeof(key));
    }
    vi_audio_free(&audio);
    if (rc != 0) {
        int http_status = (int)res.http_status;
        if (http_status) {
            snprintf(err, errcap, "%s (HTTP %d)",
                     res.message[0] ? res.message : "ASR failed", http_status);
        } else {
            snprintf(err, errcap, "%s",
                     res.message[0] ? res.message : "ASR failed");
        }
        voice_asr_free(&res);
        return map_asr_status(rc, http_status);
    }
    if (!res.text || res.text_len == 0) {
        voice_asr_free(&res);
        snprintf(err, errcap, "ASR returned an empty transcript");
        return VI_EXIT_STT_BAD;
    }
    *text_out = (char *)res.text;
    *len_out = res.text_len;
    if (ridcap) {
        snprintf(request_id, ridcap, "%s", res.request_id);
    }
    *duration_ms = res.duration_ms ? (uint32_t)res.duration_ms : audio_duration;
    res.text = NULL;
    voice_asr_free(&res);
    return VI_EXIT_OK;
}

static int parse_transcribe_opts(int argc, char **argv,
                                 struct transcribe_opts *o)
{
    memset(o, 0, sizeof(*o));
    o->provider = "fixture";
    o->channels = 1;
    o->deadline = 60;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--wav") && i + 1 < argc) {
            o->wav = argv[++i];
        } else if (!strcmp(a, "--pcm") && i + 1 < argc) {
            o->pcm = argv[++i];
        } else if (!strcmp(a, "--rate") && i + 1 < argc) {
            if (parse_u32(argv[++i], &o->rate) != 0) return VI_EXIT_USAGE;
        } else if (!strcmp(a, "--channels") && i + 1 < argc) {
            uint32_t v;
            if (parse_u32(argv[++i], &v) != 0 || v > 2) return VI_EXIT_USAGE;
            o->channels = (uint16_t)v;
        } else if (!strcmp(a, "--provider") && i + 1 < argc) {
            o->provider = argv[++i];
        } else if (!strcmp(a, "--fixture-text") && i + 1 < argc) {
            o->fixture_text = argv[++i];
        } else if (!strcmp(a, "--key-file") && i + 1 < argc) {
            o->key_file = argv[++i];
        } else if (!strcmp(a, "--url") && i + 1 < argc) {
            o->url = argv[++i];
        } else if (!strcmp(a, "--ca") && i + 1 < argc) {
            o->ca = argv[++i];
        } else if (!strcmp(a, "--deadline") && i + 1 < argc) {
            if (parse_u32(argv[++i], &o->deadline) != 0 || o->deadline > 600)
                return VI_EXIT_USAGE;
        } else if (!strcmp(a, "--out") && i + 1 < argc) {
            o->out = argv[++i];
        } else if (!strcmp(a, "--json")) {
            o->json = 1;
        } else if (!strcmp(a, "--help")) {
            help_exit();
        } else {
            fprintf(stderr, "voice-input: unknown option %s\n", a);
            return VI_EXIT_USAGE;
        }
    }
    return VI_EXIT_OK;
}

static int cmd_transcribe(int argc, char **argv)
{
    struct transcribe_opts o;
    char err[512] = "";
    char request_id[128] = "";
    char *text = NULL;
    size_t text_len = 0;
    uint32_t duration = 0;
    int rc = parse_transcribe_opts(argc, argv, &o);
    if (rc != VI_EXIT_OK) {
        return rc;
    }
    if (!o.wav && !o.pcm) {
        return usage(stderr);
    }
    rc = do_transcribe(&o, &text, &text_len, request_id, sizeof(request_id),
                       &duration, err, sizeof(err));
    if (rc != VI_EXIT_OK) {
        fprintf(stderr, "voice-input: %s\n", err);
        free(text);
        return rc;
    }
    if (o.json) {
        fputs("{\"text\":", stdout);
        print_json_string(text, text_len);
        printf(",\"duration_ms\":%u,\"request_id\":", duration);
        print_json_string(request_id, strlen(request_id));
        fputs("}\n", stdout);
        free(text);
        return VI_EXIT_OK;
    }
    rc = write_out(o.out, text, text_len, err, sizeof(err));
    if (rc != VI_EXIT_OK) {
        fprintf(stderr, "voice-input: %s\n", err);
    }
    free(text);
    return rc;
}

static int read_all_text(FILE *f, char *buf, size_t cap, size_t *len,
                         char *err, size_t errcap)
{
    size_t n = fread(buf, 1, cap, f);
    if (ferror(f)) {
        snprintf(err, errcap, "read transcript: %s", strerror(errno));
        return VI_EXIT_IO;
    }
    if (n == cap) {
        int c = fgetc(f);
        if (c != EOF) {
            snprintf(err, errcap, "transcript exceeds 1500 bytes");
            return VI_EXIT_TOO_LARGE;
        }
    }
    *len = n;
    return VI_EXIT_OK;
}

static int get_text(const char *text, const char *text_file, char *buf,
                    size_t cap, size_t *len, char *err, size_t errcap)
{
    if ((text != NULL) == (text_file != NULL)) {
        snprintf(err, errcap, "use exactly one of --text or --text-file");
        return VI_EXIT_USAGE;
    }
    if (text) {
        size_t n = strlen(text);
        if (n >= cap) {
            snprintf(err, errcap, "transcript exceeds 1500 bytes");
            return VI_EXIT_TOO_LARGE;
        }
        memcpy(buf, text, n);
        *len = n;
        return VI_EXIT_OK;
    }
    if (!strcmp(text_file, "-")) {
        return read_all_text(stdin, buf, cap - 1, len, err, errcap);
    }
    {
        FILE *f = fopen(text_file, "rb");
        int rc;
        if (!f) {
            snprintf(err, errcap, "open transcript: %s", strerror(errno));
            return VI_EXIT_IO;
        }
        rc = read_all_text(f, buf, cap - 1, len, err, errcap);
        fclose(f);
        return rc;
    }
}

static int cmd_submit(int argc, char **argv)
{
    const char *socket_path = NULL, *text = NULL, *text_file = NULL;
    uint32_t timeout_ms = 5000;
    char buf[VI_MAX_TEXT_BYTES + 1];
    size_t len = 0;
    char err[512] = "";
    uint32_t result = 0;
    int rc;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--socket") && i + 1 < argc) {
            socket_path = argv[++i];
        } else if (!strcmp(a, "--text") && i + 1 < argc) {
            text = argv[++i];
        } else if (!strcmp(a, "--text-file") && i + 1 < argc) {
            text_file = argv[++i];
        } else if (!strcmp(a, "--timeout-ms") && i + 1 < argc) {
            if (parse_u32(argv[++i], &timeout_ms) != 0) return VI_EXIT_USAGE;
        } else if (!strcmp(a, "--help")) {
            help_exit();
        } else {
            fprintf(stderr, "voice-input: unknown option %s\n", a);
            return VI_EXIT_USAGE;
        }
    }
    if (!socket_path) {
        fprintf(stderr, "voice-input: submit needs --socket\n");
        return VI_EXIT_USAGE;
    }
    rc = get_text(text, text_file, buf, sizeof(buf), &len, err, sizeof(err));
    if (rc != VI_EXIT_OK) {
        fprintf(stderr, "voice-input: %s\n", err);
        return rc;
    }
    rc = auc1_submit(socket_path, buf, len, (int)timeout_ms, &result, err,
                     sizeof(err));
    if (rc != VI_EXIT_OK) {
        fprintf(stderr, "voice-input: %s\n", err);
        return rc;
    }
    printf("sent %zu bytes\n", len);
    return VI_EXIT_OK;
}

static int cmd_run(int argc, char **argv)
{
    struct transcribe_opts o;
    const char *socket_path = NULL;
    int send = 0;
    uint32_t timeout_ms = 5000;
    char err[512] = "";
    char request_id[128] = "";
    char *text = NULL;
    size_t len = 0;
    uint32_t duration = 0;
    uint32_t result = 0;
    int rc;
    memset(&o, 0, sizeof(o));
    o.provider = "fixture";
    o.channels = 1;
    o.deadline = 60;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--wav") && i + 1 < argc) {
            o.wav = argv[++i];
        } else if (!strcmp(a, "--pcm") && i + 1 < argc) {
            o.pcm = argv[++i];
        } else if (!strcmp(a, "--rate") && i + 1 < argc) {
            if (parse_u32(argv[++i], &o.rate) != 0) return VI_EXIT_USAGE;
        } else if (!strcmp(a, "--channels") && i + 1 < argc) {
            uint32_t v;
            if (parse_u32(argv[++i], &v) != 0 || v > 2) return VI_EXIT_USAGE;
            o.channels = (uint16_t)v;
        } else if (!strcmp(a, "--provider") && i + 1 < argc) {
            o.provider = argv[++i];
        } else if (!strcmp(a, "--fixture-text") && i + 1 < argc) {
            o.fixture_text = argv[++i];
        } else if (!strcmp(a, "--key-file") && i + 1 < argc) {
            o.key_file = argv[++i];
        } else if (!strcmp(a, "--url") && i + 1 < argc) {
            o.url = argv[++i];
        } else if (!strcmp(a, "--ca") && i + 1 < argc) {
            o.ca = argv[++i];
        } else if (!strcmp(a, "--deadline") && i + 1 < argc) {
            if (parse_u32(argv[++i], &o.deadline) != 0 || o.deadline > 600)
                return VI_EXIT_USAGE;
        } else if (!strcmp(a, "--out") && i + 1 < argc) {
            o.out = argv[++i];
        } else if (!strcmp(a, "--socket") && i + 1 < argc) {
            socket_path = argv[++i];
        } else if (!strcmp(a, "--timeout-ms") && i + 1 < argc) {
            if (parse_u32(argv[++i], &timeout_ms) != 0) return VI_EXIT_USAGE;
        } else if (!strcmp(a, "--send")) {
            send = 1;
        } else if (!strcmp(a, "--help")) {
            help_exit();
        } else {
            fprintf(stderr, "voice-input: unknown option %s\n", a);
            return VI_EXIT_USAGE;
        }
    }
    if (!o.wav && !o.pcm) {
        return usage(stderr);
    }
    if (send && !socket_path) {
        fprintf(stderr, "voice-input: --send needs --socket\n");
        return VI_EXIT_USAGE;
    }
    rc = do_transcribe(&o, &text, &len, request_id, sizeof(request_id),
                       &duration, err, sizeof(err));
    if (rc != VI_EXIT_OK) {
        fprintf(stderr, "voice-input: %s\n", err);
        free(text);
        return rc;
    }
    if (!send) {
        rc = write_out(o.out, text, len, err, sizeof(err));
        if (rc != VI_EXIT_OK) {
            fprintf(stderr, "voice-input: %s\n", err);
        } else {
            fprintf(stderr, "voice-input: transcript printed, not sent "
                            "(add --send to submit explicitly)\n");
        }
        free(text);
        return rc;
    }
    rc = auc1_submit(socket_path, text, len, (int)timeout_ms, &result, err,
                     sizeof(err));
    if (rc != VI_EXIT_OK) {
        fprintf(stderr, "voice-input: %s\n", err);
        free(text);
        return rc;
    }
    printf("sent %zu bytes\n", len);
    free(text);
    return VI_EXIT_OK;
}

static int cmd_make_fixture(int argc, char **argv)
{
    const char *out = NULL;
    uint32_t rate = 16000, seconds = 1;
    uint32_t channels = 1;
    char err[512] = "";
    int rc;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--out") && i + 1 < argc) {
            out = argv[++i];
        } else if (!strcmp(a, "--rate") && i + 1 < argc) {
            if (parse_u32(argv[++i], &rate) != 0) return VI_EXIT_USAGE;
        } else if (!strcmp(a, "--seconds") && i + 1 < argc) {
            if (parse_u32(argv[++i], &seconds) != 0) return VI_EXIT_USAGE;
        } else if (!strcmp(a, "--channels") && i + 1 < argc) {
            if (parse_u32(argv[++i], &channels) != 0 || channels > 2)
                return VI_EXIT_USAGE;
        } else if (!strcmp(a, "--help")) {
            help_exit();
        } else {
            fprintf(stderr, "voice-input: unknown option %s\n", a);
            return VI_EXIT_USAGE;
        }
    }
    if (!out) {
        return usage(stderr);
    }
    rc = vi_wav_write_fixture(out, rate, (uint16_t)channels, seconds, err,
                              sizeof(err));
    if (rc != VI_EXIT_OK) {
        fprintf(stderr, "voice-input: %s\n", err);
        return rc;
    }
    printf("%s\n", out);
    return VI_EXIT_OK;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        return usage(stderr);
    }
    if (!strcmp(argv[1], "--help") || !strcmp(argv[1], "help")) {
        help_exit();
    }
    if (!strcmp(argv[1], "transcribe")) {
        return cmd_transcribe(argc, argv);
    }
    if (!strcmp(argv[1], "submit")) {
        return cmd_submit(argc, argv);
    }
    if (!strcmp(argv[1], "run")) {
        return cmd_run(argc, argv);
    }
    if (!strcmp(argv[1], "make-fixture")) {
        return cmd_make_fixture(argc, argv);
    }
    fprintf(stderr, "voice-input: unknown command %s\n", argv[1]);
    return usage(stderr);
}
