"""Install verified static ARM application packages and run them on the TV."""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
REGISTRY = ROOT / "local/native-apps.json"
BASE = "/opt/usr/local/au8000/apps"
LOADER_SHA = "e0ccf81720d49b0b52157c5a8453b187613b78336a429f172896c5d5a0acc046"
spec = importlib.util.spec_from_file_location("au_pkg", ROOT / "tools/app-packages/au_pkg.py")
pkg = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pkg)


def load_registry():
    if not REGISTRY.exists():
        return {"schema": 1, "apps": {}}
    data = json.loads(REGISTRY.read_text(encoding="utf-8"))
    if data.get("schema") != 1 or not isinstance(data.get("apps"), dict):
        raise ValueError("invalid native app registry")
    return data


def validate_record(record):
    app_id, version, digest = record["id"], record["version"], record["package_sha256"]
    if not pkg.ID_RE.fullmatch(app_id) or not pkg.VERSION_RE.fullmatch(version):
        raise ValueError("invalid application identity")
    if not re.fullmatch(r"[0-9a-f]{64}", digest):
        raise ValueError("invalid package hash")
    directory = BASE + "/packages/" + app_id + "-" + version + "-" + digest[:12]
    if record["directory"] != directory or record["entry"] != directory + "/bin/" + app_id:
        raise ValueError("invalid installed entry path")
    if not re.fullmatch(r"[0-9a-f]{64}", record["entry_sha256"]):
        raise ValueError("invalid entry hash")
    return record


def install_script(record, root_name, manifest_sha):
    validate_record(record)
    final = record["directory"]
    lines = ["#!/bin/sh", "set -eu", "umask 022",
        "BASE=" + shlex.quote(BASE), "FINAL=" + shlex.quote(final),
        'mkdir -p "$BASE/packages"',
        'if [ -e "$FINAL" ]; then',
        '  [ -d "$FINAL" ] && [ ! -L "$FINAL" ]',
        '  (cd "$FINAL" && sha256sum -c SHA256SUMS)',
        'else',
        '  TMP=$(mktemp -d "$BASE/packages/.stage.XXXXXX")',
        '  trap \'rm -rf "$TMP"\' EXIT',
        '  curl -fsS --max-time 30 "__ARTIFACT_URL__" -o "$TMP/package.tar"',
        '  echo "__ARTIFACT_SHA256__  $TMP/package.tar" | sha256sum -c -',
        '  tar -xf "$TMP/package.tar" -C "$TMP"',
        '  (cd "$TMP/' + root_name + '" && sha256sum -c SHA256SUMS)',
        '  mv "$TMP/' + root_name + '" "$FINAL"',
        'fi',
        'echo ' + shlex.quote(manifest_sha + "  " + final + "/manifest.json") + " | sha256sum -c -",
        'echo ' + shlex.quote(record["entry_sha256"] + "  " + record["entry"]) + " | sha256sum -c -",
        "echo " + shlex.quote("NATIVE_APP_INSTALLED=" + final)]
    def label(value, limit):
        return "".join(c if 32 <= ord(c) < 127 else "?" for c in value)[:limit]
    name = label(record.get("name", record["id"]), 64) or record["id"]
    description = label(record.get("manifest", {}).get("description", ""), 100) or "Installed native command."
    metadata = ["AUAPP1", "id=" + record["id"], "name=" + name,
        "description=" + description, "entry=" + record["entry"],
        "sha256=" + record["entry_sha256"]]
    kind = record.get("manifest", {}).get("kind", "cli")
    if kind not in ("cli", "gui"):
        raise ValueError("unsupported application kind")
    metadata.append("kind=" + kind)
    default_args = record.get("default_args", [])
    if any(not re.fullmatch(r"[A-Za-z0-9_./:+=-]{1,64}", arg) for arg in default_args) or len(" ".join(default_args)) > 128:
        raise ValueError("catalog default arguments must be simple tokens, at most 128 bytes combined")
    if default_args:
        metadata.append("arguments=" + " ".join(default_args))
    active = BASE + "/active/" + record["id"] + ".app"
    lines += ['mkdir -p "$BASE/active"',
        "cat > " + shlex.quote(active + ".tmp") + " <<'AU8000_APP_METADATA'",
        *metadata, "AU8000_APP_METADATA",
        "chmod 0644 " + shlex.quote(active + ".tmp"),
        "mv " + shlex.quote(active + ".tmp") + " " + shlex.quote(active),
        "echo " + shlex.quote("APP_CATALOG_UPDATED=" + record["id"])]
    return "\n".join(lines) + "\n"


def run_script(record, release, argv):
    validate_record(record)
    if not re.fullmatch(r"0[.][0-9]+-[0-9a-f]{12}", release):
        raise ValueError("invalid runtime release")
    loader = "/opt/usr/local/au8000/releases/" + release + "/runtime/elf-run.dll"
    command = ["env", "DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1", "/usr/bin/dotnet",
               loader, record["entry"], *argv]
    return "\n".join(["set -eu",
        "echo " + shlex.quote(LOADER_SHA + "  " + loader) + " | sha256sum -c - >&2",
        "echo " + shlex.quote(record["entry_sha256"] + "  " + record["entry"]) + " | sha256sum -c - >&2",
        "exec " + shlex.join(command)]) + "\n"


def transport(script, label, artifact=None, timeout=60, output=None):
    with tempfile.TemporaryDirectory(prefix="au8000-native-command-") as temporary:
        path = Path(temporary) / "command.sh"
        path.write_text(script, encoding="utf-8", newline="\n")
        command = [sys.executable, str(ROOT / "tools/tv-exec.py"), "--script", str(path),
                   "--label", label, "--command-timeout", str(timeout)]
        if artifact:
            command += ["--artifact", str(artifact)]
        if output is None:
            return subprocess.run(command).returncode
        result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")
        print(result.stdout, end="")
        print(result.stderr, end="", file=sys.stderr)
        matches = re.findall(r"^Evidence: (.+[.]json)\s*$", result.stdout, re.MULTILINE)
        if result.returncode == 0 and matches:
            evidence_path = Path(matches[-1].strip()).resolve()
            if evidence_path.parent != (ROOT / "local/evidence").resolve():
                raise ValueError("unexpected evidence location")
            evidence = json.loads(evidence_path.read_text(encoding="utf-8"))
            commands = evidence.get("commands", [])
            if len(commands) != 1 or commands[0].get("timed_out") is not False or commands[0].get("exit_code") != 0:
                raise ValueError("incomplete command output evidence")
            destination = Path(output)
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_text(commands[0]["stdout"], encoding="utf-8", newline="\n")
            print("Saved application stdout:", destination)
        elif result.returncode == 0:
            raise ValueError("missing command evidence; output not saved")
        return result.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest="verb", required=True)
    install = subs.add_parser("install")
    install.add_argument("package", type=Path)
    install.add_argument("--default-arg", action="append", default=[],
                         help="simple default argv token for the Apps entry (repeatable)")
    subs.add_parser("list")
    run = subs.add_parser("run")
    run.add_argument("--release")
    run.add_argument("--timeout", type=int, default=15)
    run.add_argument("--output", type=Path, help="save only actual application stdout")
    run.add_argument("id")
    run.add_argument("args", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    data = load_registry()
    if args.verb == "list":
        for app_id, record in sorted(data["apps"].items()):
            validate_record(record)
            print(app_id, record["version"], record["name"], record["directory"], sep="\t")
        return 0
    if args.verb == "install":
        # Verify and send the same immutable snapshot, rather than re-reading a
        # package the producer could overwrite while the transport starts.
        with tempfile.TemporaryDirectory(prefix="au8000-native-package-") as temporary:
            snapshot = Path(temporary) / "package.tar"
            if args.package.stat().st_size > pkg.MAX_BINARY + 16 * pkg.MAX_EXTRA:
                raise ValueError("package exceeds supported size")
            snapshot.write_bytes(args.package.read_bytes())
            manifest, members, dirs, root_name, problems = pkg.read_package(snapshot)
            problems = pkg.verify_manifest(manifest, members, dirs, root_name, problems)
            if problems:
                raise ValueError("package rejected: " + "; ".join(problems))
            digest = hashlib.sha256(snapshot.read_bytes()).hexdigest()
            directory = BASE + "/packages/" + root_name + "-" + digest[:12]
            record = {"id": manifest["id"], "name": manifest["name"],
                "version": manifest["version"], "package_sha256": digest,
                "directory": directory, "entry": directory + "/" + manifest["entry"],
                "entry_sha256": manifest["files"][manifest["entry"]]["sha256"],
                "manifest": manifest, "default_args": args.default_arg}
            manifest_sha = hashlib.sha256(members[root_name + "/manifest.json"][1]).hexdigest()
            rc = transport(install_script(record, root_name, manifest_sha),
                           "native-install-" + record["id"], snapshot)
        if not rc:
            data["apps"][record["id"]] = record
            REGISTRY.parent.mkdir(parents=True, exist_ok=True)
            temp = REGISTRY.with_suffix(".json.tmp")
            temp.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
            temp.replace(REGISTRY)
        return rc
    if not 1 <= args.timeout <= 300:
        parser.error("--timeout must be 1..300")
    if args.id not in data["apps"]:
        parser.error("application not in local installed registry")
    release = args.release or (ROOT / "local/build/userspace-installed-release.txt").read_text().strip()
    argv = args.args[1:] if args.args[:1] == ["--"] else args.args
    return transport(run_script(data["apps"][args.id], release, argv),
                     "native-run-" + args.id, timeout=args.timeout, output=args.output)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (ValueError, KeyError, TypeError, OSError, pkg.PkgError) as error:
        print("native-app:", error, file=sys.stderr)
        raise SystemExit(2)
