/*
 * claude-core.h — display-independent parts of the AU8000 Claude app:
 * API key file checks, bounded conversation, text editor, ASCII mapping and
 * word wrap, on-screen keyboard model, and the forked request worker.
 * No Wayland and no network code here (network is claude-net.zig).
 */
#ifndef CLAUDE_CORE_H
#define CLAUDE_CORE_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define CC_VERSION "0.1.0"

/* ---- C view of claude-net.zig (keep in sync) ---- */
struct cc_net_turn { uint8_t role; const char *data; size_t len; };
struct cc_net_request {
    const char *url, *ca_file;
    const char *api_key; size_t api_key_len;
    const char *model, *system, *effort, *beta;
    uint32_t max_tokens;
    const struct cc_net_turn *turns; size_t turn_count;
    size_t max_response;
};
struct cc_net_result {
    int status, http_status;
    char stop_reason[32], model[64];
    uint32_t output_tokens, input_tokens;
    char message[256];
    char *text; size_t text_len;
    char *content; size_t content_len;
};
enum { CC_NET_OK = 0, CC_NET_ARGS, CC_NET_CA, CC_NET_NET, CC_NET_TOO_LARGE, CC_NET_JSON, CC_NET_MEMORY, CC_NET_HTTP };
int claude_net_exchange(const struct cc_net_request *r, struct cc_net_result *out);
char *claude_net_build_body(const struct cc_net_request *r, size_t *out_len);
void claude_net_free(char *p);

/* ---- API key file ---- */
#define CC_KEY_MAX 256
enum cc_key_status {
    CC_KEY_OK = 0, CC_KEY_MISSING, CC_KEY_NOT_REGULAR, CC_KEY_OWNER, CC_KEY_MODE,
    CC_KEY_DIR_MODE, CC_KEY_SIZE, CC_KEY_CHARS, CC_KEY_IO
};
/* Reads the whole key file. Requirements: regular file (symlinks refused),
 * owned by the effective uid, no group/other permission bits (0600 or 0400),
 * parent directory not group/other-writable, 1..CC_KEY_MAX key characters in
 * [A-Za-z0-9_-] with optional trailing whitespace. On success key holds the
 * key NUL-terminated. `why` never contains key material. */
int cc_key_load(const char *path, char *key, size_t cap, size_t *len, char *why, size_t whycap);
const char *cc_key_status_name(int status);
void cc_wipe(void *p, size_t n);

/* ---- Conversation ---- */
#define CC_ROLE_USER 0
#define CC_ROLE_ASSISTANT 1
/* Builds may raise these (DeepSeek does); the Claude app uses the defaults. */
#ifndef CC_CONVO_MAX_TURNS
#define CC_CONVO_MAX_TURNS 200
#endif
#ifndef CC_CONVO_MAX_BYTES
#define CC_CONVO_MAX_BYTES (768u * 1024u)
#endif
struct cc_turn {
    int role;
    char *data; size_t len;   /* user: text; assistant: raw JSON content array */
    char *shown;              /* text shown on screen (assistant: text blocks + notes) */
};
struct cc_convo { struct cc_turn t[CC_CONVO_MAX_TURNS]; int n; size_t bytes; };
/* 0 ok, -1 full (turns or bytes), -2 out of memory, -3 bad role order. */
int cc_convo_add(struct cc_convo *c, int role, const char *data, size_t len, const char *shown);
void cc_convo_pop(struct cc_convo *c);
void cc_convo_clear(struct cc_convo *c);

/* ---- Single-line text editor ---- */
#define CC_INPUT_MAX 1500
struct cc_input { char buf[CC_INPUT_MAX + 1]; int len, cur; };
void cc_input_clear(struct cc_input *in);
int cc_input_insert(struct cc_input *in, char c);   /* printable ASCII only; 0 if refused */
void cc_input_backspace(struct cc_input *in);
void cc_input_delete(struct cc_input *in);
void cc_input_move(struct cc_input *in, int delta);
void cc_input_set(struct cc_input *in, const char *text);
int cc_input_blank(const struct cc_input *in);

/* ---- Text for an 8x8 ASCII font ---- */
/* Maps UTF-8 to printable ASCII (common punctuation transliterated, others
 * '?', controls other than '\n' dropped, tabs to spaces). Returns length. */
size_t cc_ascii(const char *in, size_t n, char *out, size_t cap);
/* Word-wraps at `cols` (hard-breaks long words). Calls emit per line. */
void cc_wrap(const char *text, int cols, void (*emit)(void *u, const char *s, int n), void *u);

/* Transcript lines rebuilt from the conversation. */
#define CC_LINE_MAX 160
#define CC_LINES_MAX 20000
enum { CC_LINE_TEXT = 0, CC_LINE_USER_HDR, CC_LINE_CLAUDE_HDR, CC_LINE_NOTE };
struct cc_lines { char (*s)[CC_LINE_MAX + 1]; unsigned char *kind; int n, cap, cols, truncated; };
int cc_lines_build(struct cc_lines *L, const struct cc_convo *c, int cols, const char *pending_note);
void cc_lines_free(struct cc_lines *L);

/* ---- On-screen keyboard (remote) ---- */
#define CC_OSK_COLS 10
#define CC_OSK_CHAR_ROWS 4
#define CC_OSK_SPECIALS 7
enum { CC_SK_SHIFT = 0, CC_SK_SYMBOLS, CC_SK_SPACE, CC_SK_DEL, CC_SK_SEND, CC_SK_PRESET, CC_SK_NEW };
struct cc_osk { int row, col, page; };    /* row CC_OSK_CHAR_ROWS = special row; col = special index there */
char cc_osk_char(const struct cc_osk *k, int row, int col);
const char *cc_osk_special_label(int index, int page);
void cc_osk_move(struct cc_osk *k, int drow, int dcol); /* returns via k; up from row 0 handled by caller */

/* ---- Request worker (fork, pipe, deadline) ---- */
struct cc_settings {
    const char *url, *ca_file, *model, *system, *effort, *beta;
    unsigned max_tokens, timeout_s;
    size_t max_response;
};
struct cc_reply {
    int status, http_status;          /* status: CC_NET_* or CC_JOB_* below */
    char stop_reason[32], model[64], message[256];
    unsigned output_tokens, input_tokens;
    char *text; size_t text_len;      /* malloc'd */
    char *content; size_t content_len;
};
enum { CC_JOB_TIMEOUT = 100, CC_JOB_CANCELLED, CC_JOB_CRASHED, CC_JOB_START };
struct cc_job {
    pid_t pid; int fd;
    unsigned char *buf; size_t len, cap;
    uint64_t start_ms, deadline_ms;
    int eof;
};
typedef int (*cc_exchange_fn)(const struct cc_net_request *, struct cc_net_result *);
extern cc_exchange_fn cc_exchange;     /* default claude_net_exchange; tests may replace */
uint64_t cc_now_ms(void);
int cc_job_start(struct cc_job *j, const struct cc_settings *s, const char *key, size_t keylen,
                 const struct cc_convo *c, char *why, size_t whycap);
/* 0 still running; 1 finished: *r filled (free with cc_reply_free). */
int cc_job_poll(struct cc_job *j, struct cc_reply *r);
void cc_job_cancel(struct cc_job *j, struct cc_reply *r);
int cc_job_active(const struct cc_job *j);
void cc_reply_free(struct cc_reply *r);
/* Human-readable one-line explanation of a failed reply. */
void cc_reply_explain(const struct cc_reply *r, char *out, size_t cap);

#endif
