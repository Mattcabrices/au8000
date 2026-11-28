# Sidecar smoke test coordination

Hardware result: 11/11 checks pass on the AU8000 via the pinned loader. See userspace/platform-independence1127.md and local/os-platform-hardening/sidecar-smoke-20261127T162353Z/tv-result.json. The native fixture returned exit3 unchanged, app/descendant PGIDs matched their expected groups, deadline SIGTERM propagated, and all recorded identities were gone before exit. Temporary files were removed. No installed runtime or UI supervisor was changed.


This workstream owns tools/os-platform/sidecar-* and the matching build/test drivers, plus new local/os-platform-hardening/sidecar-smoke-<UTC>/ artifacts. The accepted UI 0.16 and its supervisor are untouched.

The nonvisual TV test uses tools/tv-exec.py and its shared TVSession lock. If the native-boot/integration agent holds that lock, no concurrent transport command is sent. Each run creates a unique /tmp/au8000-sidecar.* directory and private process groups. It never restarts or stops existing services or changes a key map, firmware, kernel, modules or startup configuration.

Scenarios: loader-native sample app; exact nonzero exit; sidecar launch/output; three-start failure accounting; supervisor deadline with TERM propagation; parent exit with a TERM-ignoring descendant and complete cleanup. Identity files record PID, PGID and /proc start time; fallback signals require matching identity. The controller bounds output to 64 KiB per scenario and each case has a deadline with an 8-second cleanup allowance. These are cooperative lifecycle tests; escaped process groups and uninterruptible tasks remain outside guarantees.

Run from Windows in C:\AU8000:

    python tools/os-platform/build-sidecar-smoke.py
    python tools/os-platform/validate-sidecar-smoke.py
    python tools/os-platform/test-sidecar-tv.py

Only run TV driver after checking current primary coordination notes. Host validation must pass; the selected TV script pins the preserved 0.16 loader by exact SHA256. No owner remote input or visible window is needed. TV JSON, per-case logs/configs/identity files and artifact/source hashes are saved in the isolated local run directory. Test evidence is also saved under local/evidence by the shared transport.

The supervisor itself exits 0 after it gives up on a repeatedly failing app: child code 3 and three launches are independently asserted in its captured log. A supervisor exit 0 alone does not mean application success. Timeout success requires the fixture seeing SIGTERM and no fallback KILL; orphan cleanup requires every recorded identity to be gone.
