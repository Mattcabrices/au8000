# os-platform — independent runtime slice

Minimal, static runtime for the AU8000 independent-userspace track.

## Components

- `au-init.c` — small PID-1/supervisor:
  - mounts `/proc`, `/sys`, devtmpfs when PID 1;
  - parses a bounded line config (`hostname`, `log`, `shutdown`,
    `shutdown_on_idle`, repeated `app`);
  - starts up to 8 apps, reaps, restarts failures up to 3 starts with bounded
    backoff, then gives up;
  - logs lifecycle and `/proc/self/status` capability lines;
  - on SIGTERM/SIGINT, stops children (TERM then KILL), syncs and
    powers off/reboots/exits.
- `au-demo.c` — sample app with `--self-test`, `--fail`, `--sleep-ms`.
- `au-init.conf` — example config; QEMU uses `shutdown poweroff`.
- `build.sh` — host and static ARMv7 (zig/musl) builds.
- `test-au-init.py` — host lifecycle tests: clean launch, 3-start restart/backoff,
  SIGTERM child stop and clean exit.
- `make-initramfs.py` — deterministic newc cpio + gzip containing `au-init`,
  `au-demo`, the existing `au-system` utility (from `local/core-utils`), BusyBox
  (from `local/downloads/busybox.static`), config and licenses.
- `run-qemu-demo.py` — boots the initramfs under QEMU `virt` with the existing
  Alpine 6.12.115 ARM kernel and asserts PID-1/app/capability/poweroff markers.
- `demo.sh` — runs build, host tests, initramfs and QEMU in order.
- `INTEGRATION.md` — primary-facing integration options and limits.

## Commands

```sh
sh tools/os-platform/build.sh
python3 -I tools/os-platform/test-au-init.py
python3 -I tools/os-platform/make-initramfs.py
python3 -I tools/os-platform/run-qemu-demo.py
```

Current outputs are under `local/os-platform-hardening/` (`build/`, initramfs, manifest, QEMU
log/result). QEMU is **generic ARMv7 emulation**, not AU8000 hardware and not
boot proof for the TV. No TV access is used by this slice.

## Config syntax

```
hostname NAME
log /dev/console
shutdown poweroff|reboot|exit
shutdown_on_idle 0|1
launcher /absolute/launcher [launcher args...]
app NAME /absolute/path [args...]
```

`launcher` is optional and global. When set, each app is executed as
`launcher... app-path app-args...` instead of direct `execv(app-path)`. This is
the hook for the TV's signed loader/dotnet prefix; it is a configuration feature,
not proof that unsigned child execution is unblocked.

Lines are whitespace-tokenized, bounded to 512 bytes; `#` starts a comment.
Args cannot contain spaces. At most 8 apps, 16 args each.

## Limits

- No service management, users, dynamic linking, cgroups, udev or network setup.
- Restart policy is fixed (3 starts, linear backoff) and per-app.
- PID1 now remains alive on configuration/reboot errors or requested exit;
  non-PID1 requires explicit `--sidecar`. See `INTEGRATION.md` for the complete
  mode, cooperative group cleanup and supervisor-only log-retention contract.
- QEMU config sets poweroff explicitly.
- BusyBox is an unmodified static binary from `local/downloads`; provenance and
  GPL-2.0 note are included in the initramfs.
