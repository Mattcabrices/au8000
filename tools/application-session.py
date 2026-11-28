"""Start an application session, then control it from the PC.
No autostart is installed. Headless is default; --visible explicitly opens a window.
"""
import argparse
import json
from pathlib import Path
import re
import secrets
import shlex
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
STATE = ROOT / "local/application-session.json"
RELEASE = re.compile(r"0[.][0-9]+-[0-9a-f]{12}")


def invoke(command, label, seconds=45):
    return subprocess.run([sys.executable, str(ROOT / "tools/tv-exec.py"),
        "--command", command, "--label", label, "--command-timeout", str(seconds)]).returncode


def validate(state):
    if not RELEASE.fullmatch(state.get("release", "")):
        raise ValueError("invalid release in session state")
    if not re.fullmatch(r"[0-9a-f]{16}", state.get("id", "")):
        raise ValueError("invalid session id")
    directory = "/tmp/au8000-app-" + state["id"]
    if state.get("directory") != directory or state.get("socket") != directory + "/control":
        raise ValueError("invalid session paths")
    return state


def start_command(state, seconds, visible=False, config=None, direct_input=False, input_path=None, allow_app_shortcuts=False):
    validate(state)
    if (direct_input and not visible) or (input_path and not direct_input):
        raise ValueError("direct input requires --visible --direct-input")
    base = "/opt/usr/local/au8000/releases/" + state["release"]
    directory = shlex.quote(state["directory"])
    sock = state["socket"]
    command = ["env", "DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1",
        "AU8000_LOADER=" + base + "/runtime/elf-run.dll", "/usr/bin/dotnet",
        base + "/runtime/elf-run.dll", base + "/bin/tvui", "--control", sock,
        "--max-seconds", str(seconds)]
    if visible:
        command += ["--path", "/run/wayland-0", "--mic-input"]
        if not allow_app_shortcuts:
            command += ["--block-app-shortcuts"]
    else:
        command += ["--headless"]
    if config:
        command += ["--config", config]
    if direct_input:
        command += ["--direct-input"]
        if input_path:
            command += ["--input-path", input_path]
    # Everything passed to the launcher is argv data. A private directory and
    # explicit bounded lifetime distinguish this session from installed services.
    child = shlex.join(["/bin/sh", "-c", "trap '' HUP; exec " + shlex.join(command)])
    return "\n".join([
        "set -eu", "umask 077",
        "BASE=" + shlex.quote(base), "D=" + directory,
        '[ -f "$BASE/bin/au8000-ctl" ]',
        "grep -q '\"headless-session\"' \"$BASE/manifest.json\"",
        'mkdir "$D"',
        child + ' </dev/null >"$D/session.log" 2>&1 &',
        'PID=$!; echo "$PID" >"$D/pid"',
        'for n in 1 2 3 4 5; do [ ! -S "$D/control" ] || break; '
        'kill -0 "$PID" 2>/dev/null || break; sleep 1; done',
        'if [ ! -S "$D/control" ]; then cat "$D/session.log"; '
        'echo SESSION_START_FAILED; exit 1; fi',
        'echo "SESSION_STARTED pid=$PID socket=$D/control"',
    ])


def stop_command(state):
    validate(state)
    return "\n".join([
        "set -eu", "D=" + shlex.quote(state["directory"]),
        '[ -d "$D" ] || { echo SESSION_ALREADY_GONE; exit 0; }',
        'PID=$(cat "$D/pid")',
        'case "$PID" in ""|*[!0-9]*) echo INVALID_PID; exit 2;; esac',
        # Only signal a process whose command line still includes our unique
        # socket. A recycled PID must not target an unrelated process.
        'if kill -0 "$PID" 2>/dev/null; then',
        '  if ! grep -F -q -- "$D/control" "/proc/$PID/cmdline"; then '
        'echo PID_IDENTITY_CHANGED; exit 2; fi',
        '  kill -TERM "$PID"',
        '  for n in 1 2 3 4 5; do [ -e "$D/control" ] || break; sleep 1; done',
        'fi',
        '[ ! -e "$D/control" ] || { echo SOCKET_STILL_PRESENT; exit 1; }',
        'cat "$D/session.log"',
        'rm -f "$D/pid" "$D/session.log"',
        'rmdir "$D"',
        'echo SESSION_STOPPED',
    ])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="verb", required=True)
    start = sub.add_parser("start")
    start.add_argument("--release")
    start.add_argument("--seconds", type=int, default=0, help="0 keeps the UI open until explicitly closed")
    start.add_argument("--visible", action="store_true")
    start.add_argument("--allow-app-shortcuts", action="store_true", help="leave branded remote shortcuts enabled during the visible session")
    start.add_argument("--direct-input", action="store_true", help="use the owner-captured remote profile")
    start.add_argument("--input-path", help="explicit device path override; requires --direct-input")
    start.add_argument("--config", help="explicit settings path on the TV")
    sub.add_parser("stop")
    sub.add_parser("status")
    cmd = sub.add_parser("command")
    cmd.add_argument("text", nargs="?")
    cmd.add_argument("--file")
    out = sub.add_parser("output")
    out.add_argument("--since", type=int, default=0)
    out.add_argument("--max", type=int, default=16384)
    screen = sub.add_parser("screen")
    screen.add_argument("lines", type=int, nargs="?", default=30)
    app = sub.add_parser("app")
    app.add_argument("id")
    sub.add_parser("interrupt")
    args = parser.parse_args()
    if args.verb == "start":
        if (args.direct_input and not args.visible) or (args.input_path and not args.direct_input):
            parser.error("direct input requires --visible --direct-input")
        if not 0 <= args.seconds <= 240:
            parser.error("--seconds must be 0..240 (0 disables session expiry)")
        if STATE.exists():
            parser.error("a session record exists; use status/stop before starting another")
        release = args.release or (ROOT / "local/build/userspace-installed-release.txt").read_text().strip()
        state = {"id": secrets.token_hex(8), "release": release}
        state["directory"] = "/tmp/au8000-app-" + state["id"]
        state["socket"] = state["directory"] + "/control"
        state["max_seconds"] = args.seconds
        state["visible"] = args.visible
        state["direct_input"] = args.direct_input
        state["input_path"] = args.input_path
        state["block_app_shortcuts"] = bool(args.visible and not args.allow_app_shortcuts)
        validate(state)
        # Write the record before launching: an interrupted host command can
        # still be inspected/stopped. A failed launch is not assumed absent.
        STATE.parent.mkdir(parents=True, exist_ok=True)
        with STATE.open("x", encoding="utf-8") as stream:
            json.dump(state, stream, indent=2)
        rc = invoke(start_command(state, args.seconds, args.visible, args.config, args.direct_input, args.input_path, args.allow_app_shortcuts), "application-session-start")
        print("Session record:", STATE)
        if rc:
            print("Start was not confirmed; use stop to reconcile the saved session.", file=sys.stderr)
        return rc
    if not STATE.exists():
        parser.error("no session record; run start first")
    state = validate(json.loads(STATE.read_text(encoding="utf-8")))
    if args.verb == "stop":
        rc = invoke(stop_command(state), "application-session-stop")
        if not rc: STATE.unlink()
        return rc
    argv = [sys.executable, str(ROOT / "tools/app-control/appctl.py"),
        "--tv", "--release", state["release"], "--socket", state["socket"], args.verb]
    if args.verb == "command":
        if (args.text is None) == (args.file is None):
            parser.error("give TEXT or --file")
        argv += ["--file", args.file] if args.file else [args.text]
    elif args.verb == "output":
        argv += ["--since", str(args.since), "--max", str(args.max)]
    elif args.verb == "screen":
        argv += [str(args.lines)]
    elif args.verb == "app":
        argv += [args.id]
    return subprocess.run(argv).returncode


if __name__ == "__main__":
    raise SystemExit(main())
