/*
 * textview-model.h — display-independent model of the AU8000 Text Viewer.
 *
 * Loading is bounded and read-only:
 *   - At most `cap` bytes are kept (default TV_DEFAULT_CAP = 1 MiB, hard limit
 *     TV_MAX_CAP = 8 MiB). One extra byte is read to detect truncation; the
 *     file is never read past cap+1 bytes. Only regular files are accepted
 *     (opened O_RDONLY|O_NONBLOCK|O_NOCTTY, so FIFOs/devices never block).
 *   - At most `max_lines` lines are indexed (default TV_MAX_LINES = 100000).
 *   - Binary detection over the first TV_SNIFF bytes: any NUL byte, or more
 *     than 10% "bad" control bytes (below 32 except TAB LF CR FF VT BS ESC, or
 *     DEL), marks the document binary; binary content is never shown.
 * Display mapping (one cell per glyph): TAB expands to the next multiple of 8
 * columns, a trailing CR is dropped (CRLF files), other control bytes show
 * '.', a UTF-8 lead byte (>= 0xC0) shows one '?', continuation bytes
 * (0x80..0xBF) take no cell.
 * Scrolling works on visual rows: with wrap on, a line occupies
 * ceil(cols/view_cols) rows (at least one); with wrap off, one row (clipped).
 * The top position never passes the last full page (max_top).
 */
#ifndef TEXTVIEW_MODEL_H
#define TEXTVIEW_MODEL_H
#include <stddef.h>
#include <stdint.h>

#define TV_DEFAULT_CAP (1024u * 1024u)
#define TV_MIN_CAP 16u
#define TV_MAX_CAP (8u * 1024u * 1024u)
#define TV_MAX_LINES 100000u
#define TV_SNIFF 8192u

struct tv_doc {
    char *data;
    size_t len;              /* bytes kept (<= cap) */
    long long file_size;     /* st_size, or -1 when loaded from memory */
    int truncated;           /* more bytes existed than cap */
    int lines_truncated;     /* more lines existed than max_lines */
    int binary;
    uint32_t nlines;
    uint32_t *off, *blen, *cols;  /* per line: byte offset, byte length (no LF/CR), display columns */
};

struct tv_view {
    uint32_t line, sub;      /* top visual row: line index and wrapped row within it */
    int rows, cols;          /* text rows/columns visible (>= 1) */
    int wrap;
};

/* Return 0 or -1 with a message in err. tv_free() is always safe afterwards. */
int tv_load_path(struct tv_doc *d, const char *path, size_t cap, uint32_t max_lines, char *err, size_t errlen);
int tv_load_mem(struct tv_doc *d, const char *buf, size_t n, size_t cap, uint32_t max_lines, char *err, size_t errlen);
void tv_free(struct tv_doc *d);

uint32_t tv_line_rows(const struct tv_doc *d, const struct tv_view *v, uint32_t line);
void tv_max_top(const struct tv_doc *d, const struct tv_view *v, uint32_t *line, uint32_t *sub);
void tv_clamp(const struct tv_doc *d, struct tv_view *v);
/* Move by delta visual rows (clamped). Returns 1 if the position changed. */
int tv_scroll(const struct tv_doc *d, struct tv_view *v, int delta);
int tv_page(const struct tv_doc *d, struct tv_view *v, int dir);
void tv_set_wrap(const struct tv_doc *d, struct tv_view *v, int wrap);
void tv_home(struct tv_view *v);
void tv_end(const struct tv_doc *d, struct tv_view *v);

/* Calls row() for each visible row, top to bottom. text holds `len` printable
 * ASCII cells (no NUL needed). clipped = wrap off and the line continues past
 * the last column. first = this row starts its line (show the line number).
 * Returns the number of rows produced; *last_line gets the last line shown. */
typedef void (*tv_row_fn)(void *ctx, int r, const char *text, int len, uint32_t line, int first, int clipped);
int tv_visible(const struct tv_doc *d, const struct tv_view *v, tv_row_fn row, void *ctx, uint32_t *last_line);

/* Display columns of a byte string under the mapping above. */
uint32_t tv_cols(const char *s, size_t n);

#endif
