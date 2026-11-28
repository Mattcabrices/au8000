/*
 * AU8000 Files workspace: the read-only Files panel (panel 5).
 *
 * Included from tvui-apps.h in place of the former inline Files code. It keeps
 * the names other modules and tests use (file_entries, file_count, file_focus,
 * file_more, file_preview, file_preview_offset, file_path, file_note,
 * file_text, FILES_MAX, FILE_PREVIEW_ROWS, files_join, files_load, files_open,
 * files_back, file_entry_compare, file_preview_lines) with the same meaning;
 * app-control status still reports file_path, file_preview and
 * file_preview_offset.
 *
 * Requires from the including program: panel, dirty, WIDTH, C_* colours,
 * fill_rect(), draw_text(), text_w(), files_start_dir; and from tvui-apps.h:
 * apps_text_line(), apps_text_at() and apps_text() (declared below, defined there).
 *
 * Remote model (arrows, Enter/OK, Back only; no new keycodes):
 *   list     UP/DOWN choose (wrap), LEFT/RIGHT page, ENTER open,
 *            LEFT on the first entry (or UP/LEFT in an empty list) -> toolbar
 *   toolbar  LEFT/RIGHT choose a tool, ENTER apply, DOWN or BACK -> list
 *   places   UP/DOWN choose, ENTER go, BACK cancel
 *   preview  UP/DOWN line, LEFT/RIGHT page, ENTER load more (up to the cap),
 *            DOWN/RIGHT at the end also loads more, BACK closes the preview
 *   BACK in the list goes to the parent folder (Apps at "/").
 * Nothing is ever written, moved, deleted or executed.
 */
#ifndef AU8000_FILES_WORKSPACE_FILES_APP_H
#define AU8000_FILES_WORKSPACE_FILES_APP_H

#include <dirent.h>
#include <stdlib.h>
#include "fsmodel.h"

#define FILES_MAX 512
struct file_entry { char name[256]; unsigned char kind; struct fw_meta meta; }; /* kind: see fw_kind_of() */
static struct file_entry file_entries[FILES_MAX];
static int file_count, file_focus, file_more, file_preview;
static int file_preview_offset;
static int file_preview_lines(void);
#define FILE_PREVIEW_ROWS 23
#define FILE_LIST_ROWS 14
static char file_path[PATH_MAX] = "/";
static char file_note[180], file_text[FW_PREVIEW_CAP + FW_PREVIEW_SLACK];

static const char *apps_text_line(const char *text, char line[105]);
static void apps_text_at(uint32_t *fb, const char *text, int y, int max_lines, int skip);
static void apps_text(uint32_t *fb, const char *text, int y, int max_lines);

/* View settings: session-only, never written anywhere. Hidden entries are
 * shown by default, as in earlier releases. */
static int files_sort = FW_SORT_NAME, files_filter = FW_FILTER_ALL, files_show_hidden = 1;
enum { FILES_BAR_PLACES, FILES_BAR_SORT, FILES_BAR_HIDDEN, FILES_BAR_FILTER, FILES_BAR_RELOAD, FILES_BAR_COUNT };
static int files_bar = -1;                 /* toolbar chip with focus, -1: the list */
static int files_places_open, files_place_focus, files_place_count;
static struct fw_place files_places[FW_PLACES_MAX];
static int files_place_state[FW_PLACES_MAX];
static int file_hidden_count, file_filtered_count, file_error_count, file_list_error;
static struct fw_preview file_pv;          /* metadata of the open text preview */
static unsigned char file_preview_kind;    /* 'f' text/binary, 'l' link target */
static char file_preview_path[PATH_MAX];
static struct file_entry file_preview_entry;

static int file_entry_compare(const void *left, const void *right)
{
    const struct file_entry *a = left, *b = right;
    return fw_compare(files_sort, a->kind, a->name, &a->meta, b->kind, b->name, &b->meta);
}

static int files_join(char *out, size_t size, const char *base, const char *name)
{
    int n = snprintf(out, size, "%s%s%s", base, strcmp(base, "/") ? "/" : "", name);
    return n >= 0 && (size_t)n < size;
}

static void files_preview_reset(void)
{
    file_preview = file_preview_offset = 0;
    memset(&file_pv, 0, sizeof file_pv);
    file_preview_kind = 0;
}

/* Lists a folder. On failure the current list and path are kept and file_note
 * explains why. Folders are opened with O_NOFOLLOW|O_DIRECTORY: a folder that
 * was swapped for a symlink after listing is refused, not followed. */
static int files_load(const char *path)
{
    char target[PATH_MAX];
    snprintf(target, sizeof target, "%s", path);   /* path may alias file_path */
    int fd = open(target, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *dir = fd >= 0 ? fdopendir(fd) : NULL;
    if (!dir) {
        int err = errno;
        if (fd >= 0) close(fd);
        snprintf(file_note, sizeof file_note, "Cannot open folder: %s", strerror(err));
        return 0;
    }
    file_count = file_focus = file_more = 0;
    files_preview_reset();
    files_bar = -1; files_places_open = 0;
    file_hidden_count = file_filtered_count = file_error_count = file_list_error = 0;
    file_note[0] = 0;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) { file_list_error = errno; break; }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!files_show_hidden && fw_hidden_name(e->d_name)) { file_hidden_count++; continue; }
        struct fw_meta meta;
        unsigned char kind = fw_stat_entry(dirfd(dir), e->d_name, &meta);
        if (!fw_visible(e->d_name, kind, 1, files_filter)) { file_filtered_count++; continue; }
        if (file_count == FILES_MAX) { file_more = 1; break; }
        struct file_entry *item = &file_entries[file_count++];
        snprintf(item->name, sizeof item->name, "%s", e->d_name);
        item->kind = kind;
        item->meta = meta;
        if (meta.err) file_error_count++;
    }
    closedir(dir);
    qsort(file_entries, (size_t)file_count, sizeof file_entries[0], file_entry_compare);
    snprintf(file_path, sizeof file_path, "%s", target);
    if (file_list_error)
        snprintf(file_note, sizeof file_note, "Listing stopped early: %s", strerror(file_list_error));
    else if (file_error_count)
        snprintf(file_note, sizeof file_note, "%d entr%s could not be examined (marked '?').",
                 file_error_count, file_error_count == 1 ? "y" : "ies");
    return 1;
}

static int files_find(const char *name)
{
    for (int i = 0; i < file_count; i++) if (!strcmp(file_entries[i].name, name)) return i;
    return -1;
}

/* Re-lists the current folder keeping the focused entry (by name) and the
 * toolbar focus. A folder that vanished keeps the old list with a note. */
static int files_reload(void)
{
    char name[256] = "";
    int bar = files_bar;
    if (file_count) snprintf(name, sizeof name, "%s", file_entries[file_focus].name);
    if (!files_load(file_path)) {
        char why[120]; snprintf(why, sizeof why, "%s", file_note);
        snprintf(file_note, sizeof file_note, "Folder unavailable (%.100s). BACK moves up.", why);
        return 0;
    }
    int at = name[0] ? files_find(name) : -1;
    if (at >= 0) file_focus = at;
    files_bar = bar;
    return 1;
}

static void files_resort(void)
{
    char name[256] = "";
    if (file_count) snprintf(name, sizeof name, "%s", file_entries[file_focus].name);
    qsort(file_entries, (size_t)file_count, sizeof file_entries[0], file_entry_compare);
    int at = name[0] ? files_find(name) : -1;
    file_focus = at >= 0 ? at : 0;
}

static void files_preview_extend(void)
{
    if (!file_preview || file_preview_kind != 'f' || !file_pv.can_extend) return;
    struct fw_preview next; int err = 0;
    int rc = fw_preview_read(file_preview_path, FW_PREVIEW_CAP, &file_pv, file_text, sizeof file_text, &next, &err);
    if (rc == FW_PV_OK) { file_pv = next; return; }
    file_pv.can_extend = 0;
    if (rc == FW_PV_READ_ERR) {
        snprintf(file_text, sizeof file_text, "Cannot read file: %s", strerror(err));
        file_preview_offset = 0;
    }
    snprintf(file_note, sizeof file_note, rc == FW_PV_CHANGED || rc == FW_PV_NOT_REGULAR || err == ENOENT || err == ELOOP
             ? "File changed or removed since it was opened; showing the first part only."
             : "Cannot load more: %s", strerror(err));
}

static void files_open(void)
{
    if (!file_count) return;
    file_note[0] = 0;
    file_preview_offset = 0;
    struct file_entry *entry = &file_entries[file_focus];
    char full[PATH_MAX];
    if (!files_join(full, sizeof full, file_path, entry->name)) {
        snprintf(file_note, sizeof file_note, "Path is too long."); return;
    }
    if (entry->kind == 'd') { files_load(full); return; }
    if (entry->kind == 'l') {
        /* Links are never followed: show where they point and what is there. */
        char target[PATH_MAX]; ssize_t n = readlink(full, target, sizeof target - 1);
        if (n < 0) { snprintf(file_note, sizeof file_note, "Cannot read link: %s", strerror(errno)); return; }
        target[n] = 0;
        struct stat st;
        unsigned char tk = !stat(full, &st) ? fw_kind_of(st.st_mode) : errno == ELOOP ? 'L' : errno == ENOENT || errno == ENOTDIR ? 'x' : '?';
        files_preview_reset();
        snprintf(file_text, sizeof file_text, "Link target (not followed):\n%s\n\nTarget type: %s.\n"
                 "Files does not open links. To browse the target, choose the real folder.", target, fw_kind_word(tk));
        file_preview_entry = *entry;
        file_preview_kind = 'l'; file_preview = 1;
        return;
    }
    if (entry->kind == '?' && entry->meta.err) {
        snprintf(file_note, sizeof file_note, "Cannot open entry: %s. Choose RELOAD to refresh.", fw_entry_error(entry->meta.err));
        return;
    }
    if (entry->kind != 'f') { snprintf(file_note, sizeof file_note, "Device and special files are not opened."); return; }
    struct fw_preview pv; int err = 0;
    int rc = fw_preview_read(full, FW_PREVIEW_FIRST, NULL, file_text, sizeof file_text, &pv, &err);
    if (rc == FW_PV_NOT_REGULAR) { snprintf(file_note, sizeof file_note, "File changed; select it again."); return; }
    if (rc != FW_PV_OK) {
        snprintf(file_note, sizeof file_note, "Cannot read file: %s%s", strerror(err),
                 err == ENOENT ? ". Choose RELOAD to refresh." : "");
        return;
    }
    files_preview_reset();
    file_pv = pv;
    snprintf(file_preview_path, sizeof file_preview_path, "%s", full);
    file_preview_entry = *entry;
    file_preview_kind = 'f'; file_preview = 1;
}

static void files_back(void)
{
    if (file_preview) { files_preview_reset(); return; }
    if (!strcmp(file_path, "/")) { panel = 4; return; }
    char parent[PATH_MAX]; snprintf(parent, sizeof parent, "%s", file_path);
    /* Walk up to the nearest folder that still opens, so a removed or
     * now-unreadable parent cannot trap BACK. */
    for (int skipped = 0; ; skipped++) {
        char *slash = strrchr(parent, '/');
        if (!slash || slash == parent) strcpy(parent, "/"); else *slash = 0;
        if (files_load(parent)) {
            if (skipped) snprintf(file_note, sizeof file_note, "Folder no longer available; moved up.");
            return;
        }
        if (!strcmp(parent, "/")) return;
    }
}

static void files_places_show(void)
{
    files_place_count = fw_places_build(files_start_dir, files_places, FW_PLACES_MAX);
    files_place_focus = 0;
    for (int i = 0; i < files_place_count; i++) {
        files_place_state[i] = fw_place_status(files_places[i].path);
        if (!strcmp(files_places[i].path, file_path)) files_place_focus = i;
    }
    files_places_open = 1;
}

static void files_places_go(void)
{
    const struct fw_place *place = &files_places[files_place_focus];
    char resolved[PATH_MAX];
    /* A location such as /tmp may itself be a link on some systems; resolve it
     * explicitly (realpath, no loop risk: the kernel bounds link depth). */
    if (!realpath(place->path, resolved)) {
        snprintf(file_note, sizeof file_note, "Location unavailable: %s", strerror(errno));
        files_place_state[files_place_focus] = errno;
        return;
    }
    if (files_load(resolved)) {
        if (strcmp(resolved, place->path))
            snprintf(file_note, sizeof file_note, "%.60s resolves to %.100s", place->path, resolved);
    } else {
        files_place_state[files_place_focus] = fw_place_status(resolved);
    }
}

static void files_bar_apply(void)
{
    switch (files_bar) {
    case FILES_BAR_PLACES: files_places_show(); break;
    case FILES_BAR_SORT: files_sort = (files_sort + 1) % FW_SORT_COUNT; files_resort(); break;
    case FILES_BAR_HIDDEN: files_show_hidden = !files_show_hidden; files_reload(); break;
    case FILES_BAR_FILTER: files_filter = (files_filter + 1) % FW_FILTER_COUNT; files_reload(); break;
    case FILES_BAR_RELOAD: if (files_reload() && !file_note[0]) snprintf(file_note, sizeof file_note, "Reloaded."); break;
    }
}

static int files_preview_limit(void)
{
    int limit = file_preview_lines() - FILE_PREVIEW_ROWS;
    return limit < 0 ? 0 : limit;
}

/* Remote handling for panel 5 (key press only; HOME/exit is handled by the caller). */
static void files_key(uint32_t key)
{
    int up = key == 103, down = key == 108, left = key == 105, right = key == 106;
    int enter = key == 28 || key == 96, back = key == 158 || key == 174 || key == 1;
    if (back) {
        if (file_preview) files_back();
        else if (files_places_open) files_places_open = 0;
        else if (files_bar >= 0) files_bar = -1;
        else files_back();
        return;
    }
    if (file_preview) {
        int delta = up ? -1 : down ? 1 : left ? -FILE_PREVIEW_ROWS : right ? FILE_PREVIEW_ROWS : 0;
        if (enter || ((down || right) && file_preview_offset >= files_preview_limit())) files_preview_extend();
        int limit = files_preview_limit();
        file_preview_offset += delta;
        if (file_preview_offset < 0) file_preview_offset = 0;
        if (file_preview_offset > limit) file_preview_offset = limit;
        return;
    }
    if (files_places_open) {
        if (up) files_place_focus = (files_place_focus + files_place_count - 1) % files_place_count;
        else if (down) files_place_focus = (files_place_focus + 1) % files_place_count;
        else if (enter) files_places_go();
        return;
    }
    if (files_bar >= 0) {
        if (left && files_bar > 0) files_bar--;
        else if (right && files_bar + 1 < FILES_BAR_COUNT) files_bar++;
        else if (down) files_bar = -1;
        else if (enter) files_bar_apply();
        return;
    }
    if (!file_count) { if (up || left) files_bar = 0; return; }
    if (up) file_focus = (file_focus + file_count - 1) % file_count;
    else if (down) file_focus = (file_focus + 1) % file_count;
    else if (left) { if (file_focus == 0) files_bar = 0; else file_focus = file_focus >= FILE_LIST_ROWS ? file_focus - FILE_LIST_ROWS : 0; }
    else if (right) file_focus = file_focus + FILE_LIST_ROWS < file_count ? file_focus + FILE_LIST_ROWS : file_count - 1;
    else if (enter) files_open();
}

/* --------------------------------------------------------------- render --- */

static void files_safe(char *s) { for (; *s; s++) if ((unsigned char)*s < 32 || (unsigned char)*s > 126) *s = '?'; }

/* Fixed-width name cell: up to `width` characters, '~' marks a cut. */
static void files_cell(char *out, size_t cap, const char *text, int width)
{
    size_t n = strlen(text);
    if ((int)n <= width) snprintf(out, cap, "%-*s", width, text);
    else snprintf(out, cap, "%.*s~", width - 1, text);
    files_safe(out);
}

#define FILES_NAME_COLS 58
/* One list row: kind, name (with link target), permissions, size, mtime. */
static void files_row_text(const struct file_entry *e, char *out, size_t cap)
{
    char label[FILES_NAME_COLS * 2 + FW_LINK_SHOWN + 8], cell[FILES_NAME_COLS + 4];
    if (e->kind == 'l') snprintf(label, sizeof label, "%.*s -> %s%s", FILES_NAME_COLS, e->name, e->meta.target, e->meta.target_cut ? "~" : "");
    else snprintf(label, sizeof label, "%.*s", FILES_NAME_COLS + 1, e->name);
    files_cell(cell, sizeof cell, label, FILES_NAME_COLS);
    if (e->meta.err) { snprintf(out, cap, "?  %s  (%s)", cell, fw_entry_error(e->meta.err)); return; }
    char mode[11], size[24], when[24];
    fw_mode_string(e->meta.mode, e->kind, mode);
    if (e->kind == 'f') fw_size_string((long long)e->meta.size, size, sizeof size);
    else if (e->kind == 'l') snprintf(size, sizeof size, "%s", e->meta.target_kind == 'd' ? "->FOLDER" : e->meta.target_kind == 'x' ? "DANGLING" :
                                      e->meta.target_kind == 'L' ? "LOOP" : e->meta.target_kind == 'f' ? "->FILE" : "->OTHER");
    else size[0] = 0;
    fw_time_string(e->meta.mtime, when, sizeof when);
    snprintf(out, cap, "%c  %s  %s  %9s  %s", e->kind, cell, mode, size, when);
}

static int files_chip_label(int chip, char *out, size_t cap)
{
    switch (chip) {
    case FILES_BAR_PLACES: return snprintf(out, cap, "PLACES");
    case FILES_BAR_SORT: return snprintf(out, cap, "SORT: %s", fw_sort_names[files_sort]);
    case FILES_BAR_HIDDEN: return snprintf(out, cap, "HIDDEN: %s", files_show_hidden ? "SHOW" : "HIDE");
    case FILES_BAR_FILTER: return snprintf(out, cap, "TYPE: %s", fw_filter_names[files_filter]);
    default: return snprintf(out, cap, "RELOAD");
    }
}

#define FILES_BAR_X 330
#define FILES_BAR_Y 64
#define FILES_BAR_H 44
/* Toolbar geometry is shared by rendering and the preview driver's checks. */
static int files_chip_x(int chip, int *width)
{
    int x = FILES_BAR_X;
    char label[40];
    for (int i = 0; i <= chip; i++) {
        files_chip_label(i, label, sizeof label);
        int w = text_w(label, 2) + 32;
        if (i == chip) { if (width) *width = w; return x; }
        x += w + 16;
    }
    return x;
}

static void files_render_toolbar(uint32_t *fb)
{
    for (int i = 0; i < FILES_BAR_COUNT; i++) {
        char label[40]; files_chip_label(i, label, sizeof label);
        int w, x = files_chip_x(i, &w);
        int chosen = files_bar == i || (i == FILES_BAR_PLACES && files_places_open);
        fill_rect(fb, x, FILES_BAR_Y, w, FILES_BAR_H, chosen ? C_FOCUS : C_PANEL);
        draw_text(fb, x + 16, FILES_BAR_Y + 14, 2, label, chosen ? C_ON_FOCUS : C_TEXT);
    }
}

static const char *files_place_word(int state)
{
    return !state ? "available" : state == ENOENT ? "missing" : state == ENOTDIR ? "not a folder" :
           state == EACCES || state == EPERM ? "no permission" : "unavailable";
}

static void files_render(uint32_t *fb)
{
    char shown[120], line[160];
    snprintf(shown, sizeof shown, "%.104s", file_path);
    files_safe(shown);
    draw_text(fb, 90, 145, 2, shown, C_DIM);
    if (file_preview) {
        const struct file_entry *e = &file_preview_entry;
        char mode[11], size[24], when[24];
        fw_mode_string(file_preview_kind == 'f' ? file_pv.mode : e->meta.mode, file_preview_kind ? file_preview_kind : e->kind, mode);
        fw_time_string(file_preview_kind == 'f' ? file_pv.mtime : e->meta.mtime, when, sizeof when);
        if (file_preview_kind == 'f') {
            fw_size_string(file_pv.size, size, sizeof size);
            snprintf(line, sizeof line, "%s  SIZE %s (%lld B)  MODIFIED %s", mode, size, file_pv.size, when);
        } else snprintf(line, sizeof line, "%s  %s  MODIFIED %s", mode, file_preview_kind == 'l' ? "SYMBOLIC LINK" : "", when);
        draw_text(fb, 90, 172, 2, line, C_DIM);
        apps_text(fb, file_preview_kind ? e->name : file_entries[file_focus].name, 195, 1);
        apps_text_at(fb, file_text, 240, FILE_PREVIEW_ROWS, file_preview_offset);
        int total = file_preview_lines(), last = file_preview_offset + FILE_PREVIEW_ROWS;
        if (last > total) last = total;
        char got[24], all[24];
        fw_size_string((long long)file_pv.shown, got, sizeof got);
        fw_size_string(file_pv.size, all, sizeof all);
        if (file_preview_kind == 'f' && file_pv.binary)
            snprintf(line, sizeof line, "BINARY FILE  %s  HEX VIEW OF THE FIRST BYTES ONLY", all);
        else if (file_preview_kind == 'f')
            snprintf(line, sizeof line, "LINES %d-%d OF %d   SHOWING %s%s%s   CAP 128 KIB", file_preview_offset + 1, last, total,
                     got, file_pv.size > 0 ? " OF " : "", file_pv.size > 0 ? all : "");
        else snprintf(line, sizeof line, "LINES %d-%d OF %d   LINK TARGET, NOT FOLLOWED", file_preview_offset + 1, last, total);
        if (file_preview_kind == 'f' && file_pv.truncated) strncat(line, file_pv.can_extend ? "   ENTER: MORE" : "   TRUNCATED", sizeof line - strlen(line) - 1);
        draw_text(fb, 90, 900, 2, line, C_DIM);
        draw_text(fb, 90, 970, 2, "UP/DOWN: SCROLL   LEFT/RIGHT: PAGE   ENTER: LOAD MORE (UP TO 128 KIB)   BACK: FOLDER", C_DIM);
    } else if (files_places_open) {
        files_render_toolbar(fb);
        draw_text(fb, 90, 172, 2, "PLACES (FIXED LIST; NOTHING IS SAVED)", C_DIM);
        for (int i = 0; i < files_place_count; i++) {
            int y = 205 + i * 48, chosen = i == files_place_focus;
            if (chosen) fill_rect(fb, 75, y - 7, WIDTH - 150, 42, C_FOCUS);
            snprintf(line, sizeof line, "%-26.26s %-52.52s %s", files_places[i].label, files_places[i].path,
                     files_place_word(files_place_state[i]));
            files_safe(line);
            draw_text(fb, 95, y, 2, line, chosen ? C_ON_FOCUS : files_place_state[i] ? C_DIM : C_TEXT);
        }
        draw_text(fb, 90, 900, 2, "Start folder comes from settings (files_start_dir). Locations are read only.", C_DIM);
        draw_text(fb, 90, 970, 2, "UP/DOWN: CHOOSE PLACE   ENTER: GO   BACK: CANCEL", C_DIM);
    } else {
        files_render_toolbar(fb);
        snprintf(line, sizeof line, "   %-*s  %-10s  %9s  %s", FILES_NAME_COLS, "NAME", "MODE", "SIZE", "MODIFIED");
        draw_text(fb, 95, 172, 2, line, C_DIM);
        int start = (file_focus / FILE_LIST_ROWS) * FILE_LIST_ROWS;
        for (int i = start; i < file_count && i < start + FILE_LIST_ROWS; i++) {
            int y = 205 + (i - start) * 48, chosen = i == file_focus && files_bar < 0;
            if (chosen) fill_rect(fb, 75, y - 7, WIDTH - 150, 42, C_FOCUS);
            else if (i == file_focus) fill_rect(fb, 75, y - 7, 8, 42, C_FOCUS);   /* focus is on the toolbar */
            /* Filenames are untrusted display data; files_row_text renders only supported glyphs. */
            files_row_text(&file_entries[i], line, sizeof line);
            draw_text(fb, 95, y, 2, line, chosen ? C_ON_FOCUS : file_entries[i].meta.err ? C_DIM : C_TEXT);
        }
        if (!file_count)
            draw_text(fb, 95, 205, 2, file_hidden_count || file_filtered_count ? "No entries match the current view. LEFT: TOOLBAR"
                                                                                : "Empty folder. LEFT: TOOLBAR", C_DIM);
        int pages = (file_count + FILE_LIST_ROWS - 1) / FILE_LIST_ROWS;
        char extra[80] = "";
        if (file_hidden_count || file_filtered_count)
            snprintf(extra, sizeof extra, " (%d HIDDEN, %d OTHER TYPES)", file_hidden_count, file_filtered_count);
        snprintf(line, sizeof line, "%d ENTRIES%s%s  PAGE %d/%d  SORT %s, FOLDERS FIRST  READ ONLY", file_count,
                 file_more ? " (FIRST 512)" : "", extra, pages ? start / FILE_LIST_ROWS + 1 : 0, pages, fw_sort_names[files_sort]);
        draw_text(fb, 90, 900, 2, line, C_DIM);
        draw_text(fb, 90, 970, 2, files_bar >= 0 ? "LEFT/RIGHT: CHOOSE TOOL   ENTER: APPLY   DOWN/BACK: LIST"
                                                 : "UP/DOWN: CHOOSE   LEFT/RIGHT: PAGE   ENTER: OPEN   LEFT ON FIRST: TOOLBAR", C_DIM);
    }
    char note[120]; snprintf(note, sizeof note, "%.110s", file_note); files_safe(note);
    draw_text(fb, 90, 950, 2, note, C_TEXT);
    draw_text(fb, 90, HEIGHT - 65, 2, "BACK: PARENT / APPS   HOME: EXIT", C_DIM);
}

#endif /* AU8000_FILES_WORKSPACE_FILES_APP_H */
