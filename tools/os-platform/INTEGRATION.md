# os-platform integration notes

## Hardened runtime checkpoint (2026-11-27)

The original `local/os-platform/` binaries, initramfs, QEMU proof and manifests
are historical and preserved. Current recipes write to
`local/os-platform-hardening/`; do not interpret the original source manifest
as the current source snapshot.

Non-PID1 execution now requires explicit `--sidecar --config PATH`.
Sidecar config must omit `hostname` and use `shutdown exit` (or omit shutdown).
`hostname`, `shutdown poweroff` and `shutdown reboot` directives are rejected
before applications start. Sidecar performs no mounts, hostname change, sync,
reboot or poweroff. PID1 rejects `--sidecar`. PID1 never returns on fatal config
errors, requested exit, or failed reboot: it remains alive and reaps zombies.
This fallback is deliberately inert; external recovery is still required.

Example dedicated sidecar config:

```
log /dev/stderr
shutdown exit
shutdown_on_idle 1
launcher /usr/bin/dotnet /opt/usr/local/au8000/releases/<release>/runtime/elf-run.dll
app demo /absolute/path/to/au-demo --self-test
```

This is a locally tested contract, not TV validation. The existing sample
`au-init.conf` remains PID1-only and is rejected in sidecar mode.
TV integration requires a separate bounded primary-controlled test; no TV
launch, installation or service change is part of this work.

Each application gets its own process group. Linux child-subreaper support is
required in sidecar mode. Group members receive TERM, then KILL after five
seconds; reaping has a further one-second budget. Cleanup runs when a leader
exits, before restart, as well as on shutdown. An adopted orphan that exits
while the supervisor waits is reaped. A descendant that calls setsid/setpgid
can escape cleanup; this is cooperative lifecycle supervision, not isolation.
Uninterruptible tasks may survive and produce `group_cleanup_incomplete`.
No guarantee covers arbitrary external processes or escaped descendants.

Supervisor log lines are capped at 512 bytes; a regular-file log is truncated
on open and whenever the next line would exceed 64 KiB. Use only a dedicated,
pre-created file (never another service's log). Console/pipe retention belongs
to the caller. App stdout/stderr is inherited and is not covered by that cap.
Config is whitespace-tokenized without quoting; use absolute paths without
spaces. Launcher-prefix argv remains supported, without a shell.

Local verification: `sh tools/os-platform/demo.sh`; detailed hardening tests:
`python3 -I tools/os-platform/test-hardening.py`. These tests use syscall doubles
to verify PID1 failure survival without performing host-global operations.

This slice is standalone and does not modify primary-owned runtime, UI, SDK,
package catalog or release files.

## Historical slice integration notes (superseded by checkpoint above)

- `au-init` static ARM binary: a minimal PID-1/supervisor with a bounded config.
  It is intended for a future independent rootfs/initramfs, **not** for launching
  as a normal app under Tizen.
- `au-demo` static ARM binary: a small smoke app; can also be launched through the
  existing pinned loader for a non-PID-1 host/loader check if desired.
- Deterministic initramfs recipe and QEMU verification.

## Integration options for primary

1. **Artifact only (no merge):** use `local/os-platform/au8000-os-platform.cpio.gz`
   and the manifest as the independent-runtime proof. QEMU log/result identify
   exactly what passed.
2. **Source inclusion:** copy `tools/os-platform/{au-init.c,au-demo.c,build.sh,
   make-initramfs.py}` into a future rootfs build. No shared files are patched.
3. **TV-side smoke:** `au-demo` can be built static ARM and launched through the
   existing loader as a normal app; it prints `AU_DEMO_OK` and exits. Do not run
   `au-init` on the TV until a boot/rootfs path exists and is separately verified.
4. **Loader-prefixed supervision (proposed, untested on TV):** configure
   `launcher /usr/bin/dotnet /opt/usr/local/au8000/releases/<release>/runtime/elf-run.dll`
   so `au-init` starts each app through the signed loader instead of direct
   `execv`. This avoids requiring unsigned child execution, but it is not tested
   on hardware and does not grant PID-1 or boot ownership.

## Config contract

See `tools/os-platform/au-init.conf`. Lines are whitespace-tokenized and bounded.
`shutdown poweroff` is required for a real PID 1; `shutdown exit` is for host
tests. `shutdown_on_idle 1` powers off when all apps have exited.

## Verification

```sh
sh tools/os-platform/demo.sh
```

Expected: host tests `AU_INIT_HOST_TESTS_OK`, initramfs hash stable, QEMU result
`passed: true` with `AU_DEMO_OK` and `AU_INIT_POWEROFF`. QEMU output is generic
ARMv7 emulation, not AU8000 hardware/boot proof.

## Known gaps

- No TV boot/recovery/serial path; signature gate remains.
- The 4.1.10 baseline lacks initrd support; an isolated initrd-capable variant is
  built separately without touching the baseline. It is not deployed or booted.
- `au-init` has no service management, network setup, udev or dynamic linking.
- BusyBox is GPL-2.0. The local initramfs includes the unmodified binary and
  provenance; any distribution must include the corresponding source or a written
  offer, not just the binary.
