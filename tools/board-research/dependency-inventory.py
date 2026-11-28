#!/usr/bin/env python3
"""Reproducible Nike-L dependency inventory from the Samsung GPL archive.

Scans every nested component archive for a fixed target list, reports coverage,
and extracts only the selected files into local/board-research/dependencies/.
Uses the Python standard library only; no new dependencies.

Run from the project root:
    python tools/board-research/dependency-inventory.py
"""
import hashlib
import io
import json
import re
import sys
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ARCHIVE = ROOT / "local/board-research/21_DTV_NikeL.zip"
OUT = ROOT / "local/board-research/dependencies"
EXPECTED_SHA256 = "5124065508a6082f064c16086f708d7891d30ec07b307ab224b94464fd58b3d2"
MAX_NESTED_ZIP = 120 * 1024 * 1024  # skip oversized nested zips; report them

# category, exact member basename or regex
TARGETS = [
    ("drm", r"drm_tztv\.h$"),
    ("drm", r"sdp_drm_gem\.c$"),
    ("drm", r"sdp_drm_drv\.c$"),
    ("drm", r"sdp_drm_gem\.h$"),
    ("input", r"sdp_micom_irb\.c$"),
    ("input", r"sdp_micom_msgbox\.c$"),
    ("input", r"sdp_micom_irs\.c$"),
    ("wifi", r"WIFI_RAM_CODE_MT7668\.bin$"),
    ("wifi", r"WIFI_RAM_CODE2_USB_MT7668\.bin$"),
    ("wifi", r"wifi\.cfg$"),
    ("wifi", r"gl_init\.c$"),
    ("wifi", r"gl_kal\.c$"),
    ("audio", r"NIKEL_TDSP0\.bin$"),
    ("audio", r"NIKEL_TDSP1\.bin$"),
    ("audio", r"sdp_audio_machine\.c$"),
    ("audio", r"sdp_audio_platform\.c$"),
    ("audio", r"sdp_card_3_machine\.c$"),
    ("audio", r"sdp_sif_machine\.c$"),
    ("audio", r"alsa_tztv\.h$"),
]


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def matches(name):
    return [(cat, pat) for cat, pat in TARGETS if re.search(pat, name)]


def scan_tar(stream, outer, hits, selected):
    try:
        tf = tarfile.open(fileobj=stream, mode="r|gz")
    except tarfile.TarError:
        return
    for member in tf:
        if not member.isfile():
            continue
        for cat, pat in matches(member.name):
            key = outer + "::" + member.name
            hits.append({"category": cat, "pattern": pat, "outer": outer, "inner": member.name})
            if key not in selected:
                selected[key] = tf.extractfile(member).read()


def scan_zip(stream, outer, hits, selected):
    try:
        zf = zipfile.ZipFile(stream)
    except zipfile.BadZipFile:
        return
    for info in zf.infolist():
        if info.is_dir():
            continue
        for cat, pat in matches(info.filename):
            key = outer + "::" + info.filename
            hits.append({"category": cat, "pattern": pat, "outer": outer, "inner": info.filename})
            if key not in selected:
                selected[key] = zf.read(info)


def main():
    if not ARCHIVE.exists():
        sys.exit(f"archive missing: {ARCHIVE}")
    digest = hashlib.sha256()
    with ARCHIVE.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    digest = digest.hexdigest()
    if digest != EXPECTED_SHA256:
        sys.exit(f"archive SHA256 mismatch: {digest}")

    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "selected").mkdir(exist_ok=True)
    hits, selected, skipped = [], {}, []
    scanned = 0

    with zipfile.ZipFile(ARCHIVE) as outer_zip:
        members = [i for i in outer_zip.infolist() if not i.is_dir()]
        for info in members:
            name = info.filename
            if name.endswith((".tgz", ".tar.gz")):
                scanned += 1
                with outer_zip.open(info) as stream:
                    scan_tar(stream, name, hits, selected)
            elif name.endswith(".zip"):
                if info.file_size > MAX_NESTED_ZIP:
                    skipped.append({"outer": name, "size": info.file_size, "reason": "too large for in-memory zip scan"})
                    continue
                scanned += 1
                scan_zip(io.BytesIO(outer_zip.read(info)), name, hits, selected)
            elif name.endswith((".tar", ".tar.bz2", ".7z")):
                skipped.append({"outer": name, "size": info.file_size, "reason": "not scanned by this helper"})

    manifest = []
    for key, data in sorted(selected.items()):
        outer, inner = key.split("::", 1)
        base = re.sub(r"[^A-Za-z0-9._-]+", "_", (outer + "__" + inner).replace("/", "__"))
        path = OUT / "selected" / base
        path.write_bytes(data)
        manifest.append({"outer": outer, "inner": inner, "file": path.relative_to(ROOT).as_posix(),
                         "size": len(data), "sha256": sha256_bytes(data)})

    report = {
        "archive": ARCHIVE.relative_to(ROOT).as_posix(),
        "archive_size": ARCHIVE.stat().st_size,
        "archive_sha256": digest,
        "nested_archives_scanned": scanned,
        "hits": hits,
        "selected": manifest,
        "skipped": skipped,
        "targets_without_hits": sorted({pat for _, pat in TARGETS if not any(h["pattern"] == pat for h in hits)}),
    }
    (OUT / "inventory.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    lines = [
        "# Nike-L dependency inventory",
        "",
        f"Archive: `{report['archive']}` ({report['archive_size']} bytes)",
        f"SHA-256: `{report['archive_sha256']}`",
        f"Nested archives scanned: {scanned}",
        "",
        "## Hits",
        "",
        "| Category | Pattern | Outer archive | Inner path |",
        "| --- | --- | --- | --- |",
    ]
    for h in hits:
        lines.append(f"| {h['category']} | `{h['pattern']}` | `{h['outer']}` | `{h['inner']}` |")
    if report["targets_without_hits"]:
        lines += ["", "## Targets with no hits", ""]
        lines += [f"- `{p}`" for p in report["targets_without_hits"]]
    if skipped:
        lines += ["", "## Skipped archives", ""]
        lines += [f"- `{s['outer']}` ({s['size']} bytes): {s['reason']}" for s in skipped]
    lines += ["", "## Extracted files", ""]
    for m in manifest:
        lines.append(f"- `{m['inner']}` -> `{m['file']}` ({m['size']} bytes, `{m['sha256']}`)")
    (OUT / "inventory.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"scanned {scanned} nested archives, {len(hits)} hits, {len(manifest)} files extracted")
    print(OUT / "inventory.md")


if __name__ == "__main__":
    main()
