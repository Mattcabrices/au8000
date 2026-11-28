#!/usr/bin/env python3
"""Create a private copy of the CURRENT live UI sources under
local/app-settings/src/tools, apply the --config settings integration to the
copy, and write userspace/app-settings-integration.patch (git-style, a/ b/
paths relative to the repo root).  Never edits the live tools/ files.
Run inside WSL: python3 tools/app-settings/make-integration.py"""
import os, shutil, subprocess, sys

ROOT = "/mnt/c/AU8000"
LIVE = f"{ROOT}/tools"
PRIV = f"{ROOT}/local/app-settings/src"
PATCH = f"{ROOT}/userspace/app-settings-integration.patch"
FILES = ["tvui-prototype.c", "tvui-apps.h", "tvui-overview.h", "tvui-terminal.h", "font8x8_basic.h"]


def rd(p):
    with open(p, encoding="utf-8", newline="") as f:
        return f.read()


def wr(p, s):
    with open(p, "w", encoding="utf-8", newline="") as f:
        f.write(s)


def sub(s, old, new, label):
    if s.count(old) != 1:
        sys.exit(f"anchor not unique/missing ({s.count(old)}): {label}")
    return s.replace(old, new)


def main():
    base = f"{PRIV}/base/tools"; mod = f"{PRIV}/tools"
    for d in (base, mod):
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(f"{d}/app-settings")
    for f in FILES:
        shutil.copy2(f"{LIVE}/{f}", f"{base}/{f}")
        shutil.copy2(f"{LIVE}/{f}", f"{mod}/{f}")
    shutil.copy2(f"{LIVE}/app-settings/settings.h", f"{mod}/app-settings/settings.h")

    p = f"{mod}/tvui-prototype.c"; s = rd(p)
    s = sub(s, "static int last_minute = -1;\n",
            "static int last_minute = -1;\n"
            "\n"
            "/* Optional settings (--config PATH); see tools/app-settings/SCHEMA.md.\n"
            " * Without --config every value equals the previous hardcoded behavior. */\n"
            "#define AU8_SETTINGS_IMPL\n"
            "#include \"app-settings/settings.h\"\n"
            "static int clock_24h;                       /* settings: clock = 24h */\n"
            "static const char *files_start_dir = \"/\";   /* settings: files_start_dir */\n"
            "static int max_seconds_cli;                 /* --max-seconds given explicitly */\n",
            "globals")
    s = sub(s, "    int hour = tm.tm_hour % 12;\n    if (hour == 0)\n        hour = 12;\n"
               "    char clockbuf[8];\n    snprintf(clockbuf, sizeof clockbuf, \"%d:%02d\", hour, tm.tm_min);\n",
            "    int hour = tm.tm_hour % 12;\n    if (hour == 0)\n        hour = 12;\n"
            "    char clockbuf[8];\n"
            "    if (clock_24h) snprintf(clockbuf, sizeof clockbuf, \"%02d:%02d\", tm.tm_hour, tm.tm_min);\n"
            "    else snprintf(clockbuf, sizeof clockbuf, \"%d:%02d\", hour, tm.tm_min);\n",
            "clock format")
    s = sub(s, "    const char *ampm = tm.tm_hour < 12 ? \"AM\" : \"PM\";\n    draw_text(fb, cx + cw + 40, cy + 8 * cs - 8 * 7, 7, ampm, C_DIM);\n",
            "    const char *ampm = tm.tm_hour < 12 ? \"AM\" : \"PM\";\n    if (!clock_24h)\n        draw_text(fb, cx + cw + 40, cy + 8 * cs - 8 * 7, 7, ampm, C_DIM);\n",
            "ampm")
    s = sub(s, "        else if (!strcmp(argv[i], \"--max-seconds\") && i + 1 < argc)\n            max_seconds = atoi(argv[++i]);\n    }\n",
            "        else if (!strcmp(argv[i], \"--max-seconds\") && i + 1 < argc)\n            { max_seconds = atoi(argv[++i]); max_seconds_cli = 1; }\n"
            "        else if (!strcmp(argv[i], \"--config\") && i + 1 < argc)\n            config_path = argv[++i];\n"
            "    }\n"
            "    /* Precedence: explicit CLI option > --config file value > built-in default.\n"
            "     * No config file is read unless --config is given; nothing is ever written. */\n"
            "    static struct au8_settings cfg;\n"
            "    au8_settings_defaults(&cfg);\n"
            "    if (config_path) {\n"
            "        char cerr[256];\n"
            "        if (au8_settings_load(config_path, &cfg, settings_app_ok, cerr, sizeof cerr)) {\n"
            "            fprintf(stderr, \"config: %s\\n\", cerr); return 2;\n"
            "        }\n"
            "        if (!max_seconds_cli) max_seconds = cfg.max_seconds;\n"
            "        if (!start_app && cfg.initial_app[0]) start_app = cfg.initial_app;\n"
            "        clock_24h = cfg.clock_24h;\n"
            "        files_start_dir = cfg.files_start_dir;\n"
            "        printf(\"CONFIG %s tz=%s clock=%s app=%s files=%s max_seconds=%d\\n\", config_path, cfg.timezone,\n"
            "               clock_24h ? \"24h\" : \"12h\", start_app ? start_app : \"-\", files_start_dir, max_seconds);\n"
            "    }\n",
            "arg loop")
    s = sub(s, "    setenv(\"TZ\", \"EST5EDT,M3.2.0,M11.1.0\", 1);\n",
            "    setenv(\"TZ\", cfg.timezone, 1);   /* default is EST5EDT,M3.2.0,M11.1.0 as before */\n",
            "tz")
    s = sub(s, "    const char *start_app = NULL;\n",
            "    const char *start_app = NULL, *config_path = NULL;\n", "start_app decl")
    s = sub(s, "int main(int argc, char **argv)\n{\n",
            "static int settings_app_ok(const char *id)\n{\n"
            "    if (!strcmp(id, \"apps\")) return 1;\n"
            "    for (int i = 0; i < APP_COUNT; i++) if (!strcmp(id, app_catalog[i].id)) return 1;\n"
            "    return 0;\n}\n\n"
            "int main(int argc, char **argv)\n{\n", "validator")
    s = sub(s, "    if (argc > 1 && !strcmp(argv[1], \"--selftest-apps\")) return apps_selftest();\n",
            "    if (argc > 1 && !strcmp(argv[1], \"--selftest-apps\")) return apps_selftest();\n"
            "    if (argc > 2 && !strcmp(argv[1], \"--check-config\")) {   /* validate only; no display needed */\n"
            "        struct au8_settings c; char cerr[256], out[AU8_SETTINGS_MAX_BYTES];\n"
            "        if (au8_settings_load(argv[2], &c, settings_app_ok, cerr, sizeof cerr)) { fprintf(stderr, \"config: %s\\n\", cerr); return 2; }\n"
            "        if (au8_settings_format(&c, out, sizeof out) < 0) return 2;\n"
            "        fputs(out, stdout); puts(\"CONFIG_OK\"); return 0;\n"
            "    }\n", "check-config")
    wr(p, s)

    p = f"{mod}/tvui-apps.h"; s = rd(p)
    s = sub(s, "if (panel == 5) files_load(\"/\");",
            "if (panel == 5 && !files_load(files_start_dir)) files_load(\"/\");", "files start")
    wr(p, s)

    # Patch: diff base vs mod, rewritten to repo-relative a/ b/ paths.
    out = []
    for f in ["tvui-prototype.c", "tvui-apps.h"]:
        r = subprocess.run(["git", "diff", "--no-index", "--no-color", f"{base}/{f}", f"{mod}/{f}"],
                           capture_output=True, text=True, encoding="utf-8")
        d = r.stdout.replace(f"a{base}/{f}", f"a/tools/{f}").replace(f"b{mod}/{f}", f"b/tools/{f}")
        d = "\n".join(l for l in d.split("\n") if not l.startswith("index "))
        out.append(d)
    # tools/app-settings/settings.h is already in the tree (owned by Agent C),
    # so the patch references it rather than re-creating it.
    wr(PATCH, "".join(out))
    print("wrote", PATCH)


if __name__ == "__main__":
    main()
