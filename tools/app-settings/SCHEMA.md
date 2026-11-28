# AU8000 settings: schema v1 and API

Header-only C99/POSIX module: `tools/app-settings/settings.h`. Define `AU8_SETTINGS_IMPL` before including it in exactly one translation unit.

## File format

UTF-8/ASCII text, one `key = value` per line. Blank lines and lines starting with `#` are ignored. Whitespace around keys and values is trimmed, and CRLF is accepted. Values are plain data: nothing is expanded, quoted or executed.

```
# au8000-settings v1 (data only, never executed)
schema_version = 1
timezone = EST5EDT,M3.2.0,M11.1.0
clock = 12h
initial_app =
files_start_dir = /
max_seconds = 300
```

| key | required | default | valid values | runtime use |
|---|---|---|---|---|
| schema_version | yes, must be the first key | none | `1` | rejects other versions |
| timezone | no | `EST5EDT,M3.2.0,M11.1.0` (the old hardcoded TZ) | POSIX TZ string, 3..63 chars `[A-Za-z0-9,.+-:<>/]`, std name of 3+ letters or `<...>`, followed by an offset. Values starting with `:` or `/` (zoneinfo file paths) are rejected | `setenv("TZ")` |
| clock | no | `12h` | `12h` or `24h` | home clock format; 24h hides AM/PM |
| initial_app | no | empty (clock home) | empty, or a catalog id (`apps files browser console terminal network system`), 1..31 chars `[a-z0-9-]` | same as `--app` |
| files_start_dir | no | `/` | canonical absolute path under 256 bytes: no `//`, `.`, `..` or trailing `/`, and no control characters | first directory shown by Files. Falls back to `/` if it cannot be opened. Back still climbs to `/` |
| max_seconds | no | `300` | integer 1..300 | session limit, same as `--max-seconds` |

### Strictness rules

Every one of these makes the whole parse fail, and the caller's struct is left unchanged:

- unknown key
- duplicate key (the message gives both line numbers)
- line without `=`
- invalid value
- file over 4096 bytes
- line over 256 bytes
- NUL byte anywhere
- missing final newline (treated as truncated)
- missing `schema_version`

Diagnostics look like `line 3: max_seconds: must be an integer 1..300`.

## Precedence (integration patch)

1. An explicit CLI option (`--app`, `--max-seconds`) wins.
2. Otherwise the value from `--config PATH` is used.
3. Otherwise the built-in default applies, which is identical to the behavior before the patch.

No settings file is read unless `--config` is given. There is no implicit path. If you pass `--config` and the file is missing, invalid, a symlink or not a regular file, the program exits with status 2 and prints a `config: ...` message before it touches the display. The runtime never writes settings. `--check-config PATH` validates a file, prints its canonical form plus `CONFIG_OK`, and needs no display.

## API

```c
void au8_settings_defaults(struct au8_settings *s);
int  au8_settings_parse(const char *buf, size_t len, struct au8_settings *out,
                        au8_app_validator v, char *err, size_t errlen);
int  au8_settings_load(const char *path, struct au8_settings *out,
                       au8_app_validator v, char *err, size_t errlen);
int  au8_settings_format(const struct au8_settings *s, char *buf, size_t size);
int  au8_settings_save(const char *path, const struct au8_settings *s,
                       au8_app_validator v, char *err, size_t errlen);
```

Each function returns 0 on success and -1 on failure, with the message in `err`. A NULL `au8_app_validator` accepts any well-formed id.

- **load** opens with `O_NOFOLLOW`, so a symlink is refused. It requires a regular file and does a bounded read.
- **save** does nothing unless it is called. It refuses:
  - an invalid struct
  - a symlink target, even one pointing at a valid settings file
  - a non-regular target
  - an existing regular file that does not start with `# au8000-settings`, so an unrelated file is never overwritten

  It writes with `mkstemp("<path>.tmp.XXXXXX")` in the destination directory, using mode 0600. It then does `write`, `fsync`, `close`, `rename` over the target, and `fsync` on the directory. On any failure it removes the temp file and the target keeps its old content. There is a small window between the `lstat` check and `rename`. Because `rename` replaces a directory entry and never follows a symlink, a link swapped in during that window is replaced; the file it points to is not written.
