/*
 * AU8000 Files workspace: bounded, read-only filesystem model.
 *
 * UI-independent helpers used by files-app.h (the Files panel) and by the
 * standalone tests in this directory. Nothing here writes, renames, deletes or
 * executes anything, and nothing here allocates: every buffer is supplied by
 * the caller with an explicit size.
 *
 * Contract summary (see README.md in this directory for the full text):
 *   - Entries are classified with fstatat(dirfd, name, AT_SYMLINK_NOFOLLOW):
 *     a symlink is reported as a link, never as its target. The target string
 *     (readlinkat) and the target's type (fstatat without NOFOLLOW, i.e. stat,
 *     never open) are informational only.
 *   - Text previews open the file with O_NOFOLLOW|O_NONBLOCK, confirm with
 *     fstat that it is still a regular file, and read at most `limit + 1`
 *     bytes in FW_READ_CHUNK pieces (the extra byte only detects truncation).
 *     FW_PREVIEW_CAP is the hard upper bound of any preview read.
 *   - Sorting is a total order (ties broken by byte-wise name, which is unique
 *     inside one folder), so qsort() output is deterministic.
 */
#ifndef AU8000_FILES_WORKSPACE_FSMODEL_H
#define AU8000_FILES_WORKSPACE_FSMODEL_H

#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <limits.h>

/* Memory cap. The first view of a file reads FW_PREVIEW_FIRST bytes (fast on
 * slow flash, and the size earlier releases showed); ENTER or scrolling past
 * the end re-reads the same file up to FW_PREVIEW_CAP. The preview text buffer
 * is a static FW_PREVIEW_CAP + FW_PREVIEW_SLACK bytes; no other copy exists. */
#define FW_PREVIEW_FIRST 4096u
#define FW_PREVIEW_CAP   (128u * 1024u)
#define FW_PREVIEW_SLACK 1024u          /* notices and the binary hex dump */
#define FW_READ_CHUNK    4096u
#define FW_HEX_BYTES     128u           /* hex dump shown for binary files */
#define FW_LINK_SHOWN    96             /* bytes of a link target kept per entry */

enum { FW_SORT_NAME, FW_SORT_SIZE, FW_SORT_TIME, FW_SORT_COUNT };
enum { FW_FILTER_ALL, FW_FILTER_FOLDERS, FW_FILTER_FILES, FW_FILTER_LINKS, FW_FILTER_COUNT };

static const char *const fw_sort_names[FW_SORT_COUNT] = {"NAME", "SIZE", "TIME"};
static const char *const fw_filter_names[FW_FILTER_COUNT] = {"ALL", "FOLDERS", "FILES", "LINKS"};

/* Per-entry metadata. kind uses the single letters shown in the list:
 * d folder, f regular file, l symlink, c/b devices, p FIFO, s socket,
 * ? unknown type or the entry could not be examined (err != 0). */
struct fw_meta {
    int err;                 /* errno from fstatat; 0 when the fields below are valid */
    mode_t mode;
    off_t size;
    time_t mtime;
    unsigned char target_kind; /* links: kind of the target, 'x' dangling, 'L' loop, '?' other error */
    unsigned char target_cut;  /* links: target longer than FW_LINK_SHOWN - 1 */
    char target[FW_LINK_SHOWN];
};

static unsigned char fw_kind_of(mode_t m)
{
    return S_ISDIR(m) ? 'd' : S_ISREG(m) ? 'f' : S_ISLNK(m) ? 'l' : S_ISCHR(m) ? 'c' :
           S_ISBLK(m) ? 'b' : S_ISFIFO(m) ? 'p' : S_ISSOCK(m) ? 's' : '?';
}

/* Examines one directory entry relative to an open directory, so it works for
 * names whose absolute path would exceed PATH_MAX and cannot be redirected by
 * a parent folder being swapped after the listing started. Returns the kind. */
static unsigned char fw_stat_entry(int dirfd, const char *name, struct fw_meta *m)
{
    struct stat st;
    memset(m, 0, sizeof *m);
    if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW)) { m->err = errno ? errno : EIO; return '?'; }
    m->mode = st.st_mode; m->size = st.st_size; m->mtime = st.st_mtime;
    unsigned char kind = fw_kind_of(st.st_mode);
    if (kind == 'l') {
        ssize_t n = readlinkat(dirfd, name, m->target, sizeof m->target);
        if (n < 0) { m->target[0] = 0; m->target_kind = '?'; return kind; }
        if ((size_t)n >= sizeof m->target) { n = sizeof m->target - 1; m->target_cut = 1; }
        m->target[n] = 0;
        struct stat to;   /* stat only: reports the type, never opens or lists it */
        if (!fstatat(dirfd, name, &to, 0)) m->target_kind = fw_kind_of(to.st_mode);
        else m->target_kind = errno == ENOENT || errno == ENOTDIR ? 'x' : errno == ELOOP ? 'L' : '?';
    }
    return kind;
}

static int fw_hidden_name(const char *name) { return name[0] == '.'; }

/* Whether an entry is listed under the current view settings. Entries that
 * could not be examined ('?') are only listed under ALL, so errors are never
 * silently dropped from the unfiltered view. */
static int fw_visible(const char *name, unsigned char kind, int show_hidden, int filter)
{
    if (!show_hidden && fw_hidden_name(name)) return 0;
    switch (filter) {
    case FW_FILTER_FOLDERS: return kind == 'd';
    case FW_FILTER_FILES:   return kind == 'f';
    case FW_FILTER_LINKS:   return kind == 'l';
    default:                return 1;
    }
}

/* Folders first, then by the chosen key; NAME ascending byte order, SIZE
 * largest first, TIME newest first. Folders are always ordered by name (their
 * st_size is filesystem bookkeeping, not content). Entries with errors sort as
 * size 0 / time 0. The final name tie-break makes the order total. */
static int fw_compare(int sort, unsigned char ka, const char *na, const struct fw_meta *ma,
                      unsigned char kb, const char *nb, const struct fw_meta *mb)
{
    if ((ka == 'd') != (kb == 'd')) return ka == 'd' ? -1 : 1;
    if (ka != 'd') {
        if (sort == FW_SORT_SIZE) {
            off_t sa = ma->err ? 0 : ma->size, sb = mb->err ? 0 : mb->size;
            if (sa != sb) return sa > sb ? -1 : 1;
        } else if (sort == FW_SORT_TIME) {
            time_t ta = ma->err ? 0 : ma->mtime, tb = mb->err ? 0 : mb->mtime;
            if (ta != tb) return ta > tb ? -1 : 1;
        }
    }
    return strcmp(na, nb);
}

/* ------------------------------------------------------------ formatting --- */

static void fw_mode_string(mode_t m, unsigned char kind, char out[11])
{
    static const char rwx[] = "rwxrwxrwx";
    out[0] = kind == 'f' ? '-' : kind == '?' ? '?' : (char)kind;
    for (int i = 0; i < 9; i++) out[1 + i] = (m & (0400 >> i)) ? rwx[i] : '-';
    if (m & S_ISUID) out[3] = (m & S_IXUSR) ? 's' : 'S';
    if (m & S_ISGID) out[6] = (m & S_IXGRP) ? 's' : 'S';
    if (m & S_ISVTX) out[9] = (m & S_IXOTH) ? 't' : 'T';
    out[10] = 0;
}

/* "0 B", "999 B", "1.0 KIB" ... "8.0 EIB". Uppercase: the 8x8 font is ASCII. */
static void fw_size_string(long long size, char *out, size_t cap)
{
    static const char *const unit[] = {"B", "KIB", "MIB", "GIB", "TIB", "PIB", "EIB"};
    if (size < 0) { snprintf(out, cap, "?"); return; }
    if (size < 1024) { snprintf(out, cap, "%lld B", size); return; }
    int u = 0;
    unsigned long long whole = (unsigned long long)size, rem = 0;
    while (whole >= 1024 && u < 6) { rem = whole % 1024; whole /= 1024; u++; }
    unsigned tenth = (unsigned)(rem * 10 / 1024);
    if (whole >= 100) snprintf(out, cap, "%llu %s", whole, unit[u]);
    else snprintf(out, cap, "%llu.%u %s", whole, tenth, unit[u]);
}

static void fw_time_string(time_t t, char *out, size_t cap)
{
    struct tm tm;
    if (!localtime_r(&t, &tm) || !strftime(out, cap, "%Y-%m-%d %H:%M", &tm)) snprintf(out, cap, "?");
}

static const char *fw_kind_word(unsigned char kind)
{
    switch (kind) {
    case 'd': return "folder"; case 'f': return "file"; case 'l': return "link";
    case 'c': return "char device"; case 'b': return "block device"; case 'p': return "FIFO";
    case 's': return "socket"; case 'x': return "missing (dangling link)";
    case 'L': return "link loop"; default: return "unknown";
    }
}

/* Short, display-safe error text for an entry that could not be examined. */
static const char *fw_entry_error(int err)
{
    switch (err) {
    case ENOENT: return "removed since listing";
    case EACCES: case EPERM: return "no permission";
    case ENAMETOOLONG: return "name too long";
    case ELOOP: return "symlink loop";
    case EIO: return "I/O error";
    default: return "cannot examine";
    }
}

/* -------------------------------------------------------------- preview --- */

enum { FW_PV_OK = 0, FW_PV_OPEN_ERR, FW_PV_NOT_REGULAR, FW_PV_READ_ERR, FW_PV_CHANGED };

struct fw_preview {
    int binary;            /* 1: no text view (NUL or control-heavy first sample) */
    int truncated;         /* more bytes exist beyond `shown` */
    int can_extend;        /* truncated and limit < FW_PREVIEW_CAP */
    int stopped_at_nul;    /* text view ended at a NUL found after the first sample */
    size_t shown;          /* source bytes represented in the text */
    size_t limit;          /* byte limit of this read */
    long long size;        /* st_size at open (0 for many /proc files) */
    dev_t dev; ino_t ino;  /* identity, so an extension re-read detects replacement */
    mode_t mode; time_t mtime;
};

/* Classifies the first sample: binary if it contains NUL, or if more than 1 in
 * 10 bytes are C0 controls other than TAB/LF/CR/FF/VT/ESC (DEL counts).
 * Bytes >= 0x80 are not counted, so UTF-8 text stays text. */
static int fw_looks_binary(const unsigned char *p, size_t n)
{
    size_t ctl = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = p[i];
        if (!c) return 1;
        if ((c < 32 && c != '\t' && c != '\n' && c != '\r' && c != '\f' && c != '\v' && c != 0x1b) || c == 0x7f) ctl++;
    }
    return n && ctl * 10 > n;
}

/* Appends printable text for raw bytes: TAB -> one space, CR dropped, LF kept,
 * other bytes outside 32..126 -> '?'. Returns the new used length. Stops at a
 * NUL (reported through *nul_at as the source index) when nul_at is given. */
static size_t fw_text_append(char *out, size_t used, size_t cap, const unsigned char *p, size_t n, long long *nul_at)
{
    for (size_t i = 0; i < n && used + 1 < cap; i++) {
        unsigned char c = p[i];
        if (!c && nul_at) { *nul_at = (long long)i; break; }
        if (c == '\r') continue;
        out[used++] = c == '\t' ? ' ' : c == '\n' || (c >= 32 && c < 127) ? (char)c : '?';
    }
    out[used] = 0;
    return used;
}

static size_t fw_hex_dump(char *out, size_t used, size_t cap, const unsigned char *p, size_t n)
{
    for (size_t row = 0; row < n && used + 1 < cap; row += 16) {
        int w = snprintf(out + used, cap - used, "\n%08zx ", row);
        if (w < 0 || (size_t)w >= cap - used) break;
        used += (size_t)w;
        for (size_t i = row; i < row + 16 && used + 4 < cap; i++) {
            if (i < n) used += (size_t)snprintf(out + used, cap - used, " %02X", p[i]);
            else used += (size_t)snprintf(out + used, cap - used, "   ");
        }
        if (used + 3 < cap) { out[used++] = ' '; out[used++] = ' '; out[used++] = '|'; }
        for (size_t i = row; i < row + 16 && i < n && used + 2 < cap; i++)
            out[used++] = p[i] >= 32 && p[i] < 127 ? (char)p[i] : '.';
        if (used + 1 < cap) out[used++] = '|';
        out[used] = 0;
    }
    return used;
}

/*
 * Reads a bounded text preview of `path` into out[cap].
 *   limit   bytes of content to show (clamped to FW_PREVIEW_CAP); one more is
 *           read to tell "exactly limit bytes" from "more than limit bytes".
 *   expect  when non-NULL, the file must still be the same dev/inode
 *           (FW_PV_CHANGED otherwise): used by the extension re-read.
 * cap must be at least limit + FW_PREVIEW_SLACK. On error *err holds errno and
 * out is left untouched. Never follows a final symlink, never blocks on FIFOs.
 */
static int fw_preview_read(const char *path, size_t limit, const struct fw_preview *expect,
                           char *out, size_t cap, struct fw_preview *pv, int *err)
{
    if (limit > FW_PREVIEW_CAP) limit = FW_PREVIEW_CAP;
    if (cap < limit + FW_PREVIEW_SLACK) { *err = ENOBUFS; return FW_PV_READ_ERR; }
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY);
    if (fd < 0) { *err = errno; return FW_PV_OPEN_ERR; }
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { *err = errno; close(fd); return FW_PV_NOT_REGULAR; }
    if (expect && (st.st_dev != expect->dev || st.st_ino != expect->ino)) { close(fd); *err = 0; return FW_PV_CHANGED; }

    struct fw_preview r;
    memset(&r, 0, sizeof r);
    r.limit = limit; r.size = (long long)st.st_size; r.dev = st.st_dev; r.ino = st.st_ino;
    r.mode = st.st_mode; r.mtime = st.st_mtime;

    unsigned char chunk[FW_READ_CHUNK + 1], first[FW_HEX_BYTES];
    size_t total = 0, first_n = 0, used = 0;
    int sampled = 0, more = 0;
    long long nul_at = -1;
    out[0] = 0;
    while (total < limit + 1) {
        size_t want = limit + 1 - total;
        if (want > sizeof chunk) want = sizeof chunk;
        ssize_t n = read(fd, chunk, want);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (n < 0) { *err = errno; close(fd); return FW_PV_READ_ERR; }
        if (n == 0) break;
        size_t take = (size_t)n;
        if (total + take > limit) { more = 1; take = limit - total; }
        if (!sampled) {
            /* The first chunk (up to FW_READ_CHUNK bytes) decides text vs binary. */
            first_n = take < sizeof first ? take : sizeof first;
            memcpy(first, chunk, first_n);
            if (fw_looks_binary(chunk, take)) { r.binary = 1; total += take; break; }
            sampled = 1;
        }
        long long at = -1;
        used = fw_text_append(out, used, cap - FW_PREVIEW_SLACK + 1, chunk, take, &at);
        if (at >= 0) { nul_at = (long long)total + at; r.stopped_at_nul = 1; total += (size_t)at; break; }
        total += take;
        if (more) break;
    }
    close(fd);
    r.shown = total;
    r.truncated = more || r.stopped_at_nul;
    r.can_extend = more && !r.binary && limit < FW_PREVIEW_CAP;

    char a[24], b[24];
    fw_size_string(r.size, b, sizeof b);
    if (r.binary) {
        used = (size_t)snprintf(out, cap, "Binary content: no text preview.\nSize %s. First %zu bytes:", b, first_n);
        used = fw_hex_dump(out, used, cap, first, first_n);
        r.truncated = 0;
    } else if (!total && !r.stopped_at_nul) {
        snprintf(out, cap, "Empty file.");
    } else if (r.stopped_at_nul) {
        snprintf(out + used, cap - used, "\n[Binary data (NUL byte) at offset %lld: text preview stops here]", nul_at);
    } else if (more) {
        fw_size_string((long long)limit, a, sizeof a);
        if (r.can_extend)
            snprintf(out + used, cap - used, "\n[Preview limited to first %zu bytes of %s. ENTER or scrolling down loads up to 128 KIB]",
                     limit, r.size > 0 ? b : "a file of unreported size");
        else
            snprintf(out + used, cap - used, "\n[Preview limited to first %s of %s (memory cap)]", a,
                     r.size > 0 ? b : "a file of unreported size");
    }
    *pv = r;
    *err = 0;
    return FW_PV_OK;
}

/* ------------------------------------------------------------ locations --- */

/* Fixed, data-only list of useful folders. Nothing is written or remembered;
 * the start folder comes from the settings value already used when Files
 * opens (files_start_dir). Missing locations are shown as unavailable. */
struct fw_place { const char *label, *path; };
static const struct fw_place fw_places_fixed[] = {
    {"Root", "/"},
    {"Temporary files", "/tmp"},
    {"TV user data", "/opt/usr"},
    {"AU8000 install", "/opt/usr/local/au8000"},
    {"USB and media mounts", "/opt/media"},
    {"Process information", "/proc"},
};
#define FW_PLACES_FIXED ((int)(sizeof fw_places_fixed / sizeof fw_places_fixed[0]))
#define FW_PLACES_MAX (FW_PLACES_FIXED + 1)

/* Builds the location list: the settings start folder first (when set and not
 * already in the fixed list), then the fixed entries. Returns the count. */
static int fw_places_build(const char *start_dir, struct fw_place *out, int max)
{
    int n = 0;
    int dup = 0;
    for (int i = 0; start_dir && i < FW_PLACES_FIXED; i++) if (!strcmp(start_dir, fw_places_fixed[i].path)) dup = 1;
    if (start_dir && start_dir[0] == '/' && !dup && n < max) { out[n].label = "Start folder (settings)"; out[n].path = start_dir; n++; }
    for (int i = 0; i < FW_PLACES_FIXED && n < max; i++) out[n++] = fw_places_fixed[i];
    return n;
}

/* Availability for display: 0 available, else errno (ENOTDIR when the path is
 * not a folder). stat() follows symlinks here because a location path such as
 * /tmp may legitimately be a link on the TV; files_load() then refuses a final
 * symlink, so the UI resolves locations with realpath() before loading. */
static int fw_place_status(const char *path)
{
    struct stat st;
    if (stat(path, &st)) return errno ? errno : ENOENT;
    return S_ISDIR(st.st_mode) ? 0 : ENOTDIR;
}

#endif /* AU8000_FILES_WORKSPACE_FSMODEL_H */
