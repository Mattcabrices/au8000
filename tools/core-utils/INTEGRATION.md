# au-system integration note (proposal only; no live runtime edits)

Binary: `local/core-utils/au-system-armv7` (static ARM EABIhf, musl, no DT_NEEDED). Packaged by Agent A as app id `au-system`, entry `bin/au-system`.

## Running through the existing managed launcher
The utility is a plain static ARM CLI, so it fits the existing hash-pinned launcher path for static payloads.
Proposed call (primary owns transport/runtime):

    au-system --json --max 128 all      # one JSON object on stdout, rc 0
    au-system --json summary            # cheap periodic call

Exit codes: 0 ok (individual sections may still be partial; check `null` fields and `warnings`), 1 stdout write failure, 2 usage error.
Runtime is single-pass, no sampling/sleeping, no subprocesses, no writes. Callers should still impose their own timeout (suggest 5 s) and output cap (suggest 256 KiB; at `--max 4096` worst case is roughly 1 MiB).

## Using it from the tvui System / Network views
Instead of adding more /proc parsing to tvui-prototype.c, the System and Network screens could render the `summary`, `network` and `storage` sections. Because the UI cannot assume unsigned child exec, the realistic options are:
1. Primary runs `au-system --json all` through the launcher and drops the output into a file the UI already reads (e.g. via the read-only Files path), or
2. Link the collector functions directly: au-system.c is self-contained; renaming `main` (e.g. `-Dmain=au_system_main`) or splitting collectors into a header is a straightforward follow-up on a private copy.

## App-control
tools/app-control/ (separate agent) was only listed, not read or modified. If that protocol gains a "run catalog CLI and capture stdout" verb, au-system's single-line JSON with a fixed `schema` field ("au-system/1") is designed to be passed through verbatim.

## Rates
All counters are cumulative raw kernel values. A caller computing rates should sample twice, subtract, divide by the `uptime_ms` delta, and treat a decrease (counter reset/wrap, interface recreated) as "unknown", not negative.
