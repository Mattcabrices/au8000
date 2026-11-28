#!/usr/bin/env python3
"""Build and run the headless AU8000 UI preview, export PNGs and an HTML index.

Runs inside Arch WSL (re-launches itself through wsl.exe when started on
Windows). Output: local/preview/ (PNG per screen, contact-sheet.png,
index.html, checks.txt, manifest.json). Nothing touches the TV or the network.

Exit status: 0 all checks pass; 1 images written but a layout check failed;
2 build/render error or timeout; 3 two renders were not byte-identical.
"""
import hashlib
import html
import json
import os
import shutil
import struct
import subprocess
import sys
import zlib

ROOT = "/mnt/c/AU8000"
DISTRO = "archlinux"
ZIG = f"{ROOT}/local/toolchains/zig-0.17.1/zig"
CFLAGS = ["-target", "x86_64-linux-musl", "-static", "-O1", "-Wall", "-UNDEBUG"]
SRC = f"{ROOT}/tools/preview/tvui-preview.c"
BIN = f"{ROOT}/local/build/tvui-preview"
OUT = f"{ROOT}/local/preview"
TOOLS = f"{ROOT}/tools"   # --tools DIR previews a patched copy of the UI sources
BUILD_TIMEOUT, RUN_TIMEOUT = 300, 120

CAPTIONS = {
    "01-overview": "Overview, CONSOLE tile focused, fixed clock 10:42 AM",
    "02-overview-apps-focus": "Overview, APPS tile focused",
    "03-console": "Console panel with canned uname capture",
    "04-network": "Network panel, synthetic interfaces (TEST-NET addresses)",
    "05-system": "System panel, synthetic kernel and memory",
    "06-apps": "Apps, TERMINAL focused via real key handler",
    "07-files": "Files on the temporary fixture, README.txt focused",
    "08-text-preview": "Text preview of README.txt",
    "09-terminal": "Terminal, real intro + canned output through the real ANSI parser, remote preset 'uptime'",
    "10-terminal-scrollback": "Terminal scrolled back 50 lines (cursor hidden)",
    "11-terminal-keyboard": "Terminal after a USB key press (keyboard editing mode)",
    "s1-terminal-full": "Stress: 400 wide lines, ring full",
    "s2-console-long": "Stress: 255-character command and 46 output lines",
    "s3-network-many": "Stress: 40 IPv4 interfaces",
    "s4-files-page2": "Stress: deep path, 40 long names, focus on page 2",
    "s5-preview-long": "Stress: 5000-character single-line file",
}


def reexec_in_wsl():
    script = f"{ROOT}/tools/preview/make-preview.py"
    return subprocess.call(["wsl.exe", "-d", DISTRO, "--", "python3", script] + sys.argv[1:])


def run(cmd, timeout, cwd=ROOT):
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout)
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired as e:
        return None, f"TIMEOUT after {timeout}s\n{e.stdout or ''}{e.stderr or ''}"


def ppm_to_png(src, dst):
    with open(src, "rb") as f:
        data = f.read()
    parts = data.split(b"\n", 3)
    assert parts[0] == b"P6" and parts[2] == b"255", src
    w, h = map(int, parts[1].split())
    px = parts[3]
    assert len(px) == w * h * 3, src
    raw = b"".join(b"\x00" + px[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
    with open(dst, "wb") as f:
        f.write(png)
    return w, h


def sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def write_index(images, checks, repro_ok):
    rows = []
    for status, cid, detail in checks:
        rows.append(f'<tr class="{status.lower()}"><td>{status}</td><td>{html.escape(cid)}</td><td>{html.escape(detail)}</td></tr>')
    figs = []
    for name, (w, h) in images.items():
        if name == "contact-sheet":
            continue
        cap = html.escape(CAPTIONS.get(name, name))
        figs.append(f'<figure><a href="{name}.png"><img src="{name}.png" width="480" height="270" alt="{cap}"></a>'
                    f'<figcaption><b>{name}</b> {w}x{h}<br>{cap}</figcaption></figure>')
    counts = {s: sum(1 for c in checks if c[0] == s) for s in ("PASS", "FAIL", "WARN", "INFO")}
    page = f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>AU8000 host UI preview</title>
<style>
body{{background:#101418;color:#e6edf3;font:15px/1.45 system-ui,sans-serif;margin:24px;max-width:1560px}}
h1{{font-size:22px;margin:0 0 4px}} p{{color:#8b949e;margin:4px 0 16px}}
.grid{{display:grid;grid-template-columns:repeat(auto-fill,minmax(min(480px,100%),1fr));gap:18px}}
figure{{margin:0;background:#1e2833;border:1px solid #304052;padding:8px}}
img{{display:block;width:100%;height:auto;image-rendering:auto}}
figcaption{{font-size:13px;color:#8b949e;padding-top:6px}} figcaption b{{color:#e6edf3}}
table{{border-collapse:collapse;width:100%;font-size:13px;margin-top:8px}}
td{{border-bottom:1px solid #304052;padding:4px 8px;vertical-align:top}}
tr.fail td:first-child{{color:#ff7b72;font-weight:600}} tr.warn td:first-child{{color:#f5a623}}
tr.pass td:first-child{{color:#7ee787}} tr.info td:first-child{{color:#8b949e}}
.sheet{{width:100%;border:1px solid #304052}}
</style></head><body>
<h1>AU8000 host UI preview</h1>
<p>UI sources: {html.escape(TOOLS)}. Rendered by the real drawing code in tools/tvui-prototype.c, tvui-apps.h and tvui-terminal.h into an in-memory 1920x1080
framebuffer. Clock, network, system and terminal data are synthetic; Files uses a temporary /tmp fixture. No Wayland, no shell.
Checks: {counts['PASS']} pass, {counts['FAIL']} fail, {counts['WARN']} warn, {counts['INFO']} info.
Two renders byte-identical: {'yes' if repro_ok else 'NO'}. Click an image for full size.</p>
<a href="contact-sheet.png"><img class="sheet" src="contact-sheet.png" alt="Contact sheet of all screens"></a>
<h2>Screens</h2><div class="grid">{''.join(figs)}</div>
<h2>Checks</h2><table>{''.join(rows)}</table>
</body></html>
"""
    with open(f"{OUT}/index.html", "w", encoding="utf-8") as f:
        f.write(page)


def parse_args():
    global BIN, OUT, TOOLS
    args = sys.argv[1:]
    while args:
        opt = args.pop(0)
        if opt in ("--tools", "--out") and args:
            val = os.path.abspath(args.pop(0))
            if opt == "--tools":
                TOOLS = val
                BIN = f"{ROOT}/local/build/tvui-preview-alt"
            else:
                OUT = val
        else:
            print(__doc__)
            print("options: --tools DIR (alternate tools/ copy)  --out DIR (default local/preview)")
            sys.exit(2)


def main():
    if os.name == "nt":
        return reexec_in_wsl()
    parse_args()
    os.makedirs(f"{ROOT}/local/build", exist_ok=True)
    os.makedirs(OUT, exist_ok=True)
    work = [f"{OUT}/.work-1", f"{OUT}/.work-2"]
    for w in work:
        shutil.rmtree(w, ignore_errors=True)
        os.makedirs(w)

    cmd = [ZIG, "cc"] + CFLAGS + ["-o", BIN, SRC]
    if TOOLS != f"{ROOT}/tools":
        cmd[2:2] = [f'-DPREVIEW_PROTOTYPE="{TOOLS}/tvui-prototype.c"']
    print("BUILD", " ".join(cmd))
    rc, log = run(cmd, BUILD_TIMEOUT)
    if rc != 0:
        print(log)
        print("ERROR: build failed" if rc is not None else "ERROR: build timed out")
        return 2
    if log.strip():
        print(log.strip())

    outputs = []
    for w in work:
        print("RUN", BIN, w)
        rc, log = run([BIN, w], RUN_TIMEOUT)
        if rc is None or rc not in (0, 1):
            print(log)
            print(f"ERROR: render exited {rc}")
            return 2
        outputs.append((rc, log))
    render_rc, log = outputs[0]

    names = sorted(f[:-4] for f in os.listdir(work[0]) if f.endswith(".ppm"))
    repro_ok = all(os.path.exists(f"{work[1]}/{n}.ppm") and sha(f"{work[0]}/{n}.ppm") == sha(f"{work[1]}/{n}.ppm")
                   for n in names) and outputs[0][1] == outputs[1][1]

    for f in os.listdir(OUT):
        if f.endswith(".png"):
            os.remove(f"{OUT}/{f}")
    images, manifest = {}, {"screens": {}, "source_sha256": {}}
    for n in names:
        images[n] = ppm_to_png(f"{work[0]}/{n}.ppm", f"{OUT}/{n}.png")
        manifest["screens"][n] = {"png": f"{os.path.relpath(OUT, ROOT)}/{n}.png", "size": list(images[n]),
                                  "ppm_sha256": sha(f"{work[0]}/{n}.ppm"), "png_sha256": sha(f"{OUT}/{n}.png")}
    for src in ("tools/tvui-prototype.c", "tools/tvui-overview.h", "tools/tvui-apps.h", "tools/tvui-terminal.h",
                "tools/font8x8_basic.h", "tools/preview/tvui-preview.c"):
        base = TOOLS if src.startswith("tools/") and "preview/" not in src else f"{ROOT}/tools"
        manifest["source_sha256"][src] = sha(f"{base}/{src[len('tools/'):]}")
    manifest["tools_dir"] = TOOLS

    checks = []
    for line in log.splitlines():
        if line.startswith("CHECK "):
            _, status, cid, detail = line.split(" ", 3)
            checks.append((status, cid, detail))
    checks.append(("PASS" if repro_ok else "FAIL", "reproducible",
                   f"two independent renders byte-identical for {len(names)} images" if repro_ok
                   else "renders differ between runs"))
    manifest["checks"] = [{"status": s, "id": i, "detail": d} for s, i, d in checks]
    manifest["reproducible"] = repro_ok
    with open(f"{OUT}/checks.txt", "w", encoding="utf-8") as f:
        f.write(log)
    with open(f"{OUT}/manifest.json", "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2, sort_keys=True)
    write_index(images, checks, repro_ok)
    for w in work:
        shutil.rmtree(w, ignore_errors=True)

    for s, i, d in checks:
        if s != "PASS":
            print(f"{s} {i}: {d}")
    fails = sum(1 for c in checks if c[0] == "FAIL")
    print(f"PREVIEW {len(names)} images in {os.path.relpath(OUT, ROOT)}/ ; checks: {sum(1 for c in checks if c[0]=='PASS')} pass, "
          f"{fails} fail, {sum(1 for c in checks if c[0]=='WARN')} warn ; reproducible={repro_ok}")
    if not repro_ok:
        return 3
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
