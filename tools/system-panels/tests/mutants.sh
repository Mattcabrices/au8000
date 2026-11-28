#!/bin/sh
# Mutation check: each mutant of a private sysdata.c copy must make the suite fail.
#   sh /mnt/c/AU8000/tools/system-panels/tests/mutants.sh
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ZIG=${ZIG:-/mnt/c/AU8000/local/toolchains/zig-0.17.1/zig}
W=$(mktemp -d /tmp/sysdata-mut.XXXXXX); mkdir -p "$W/tests"
cp "$HERE/test_sysdata.c" "$W/tests/"; cp "$HERE/../sysdata.h" "$W/"
export TMPDIR="$W/tmp"; mkdir -p "$TMPDIR"
killed=0; total=0
mut() { # name, sed expression
  total=$((total+1))
  sed "$2" "$HERE/../sysdata.c" > "$W/sysdata.c"
  if cmp -s "$W/sysdata.c" "$HERE/../sysdata.c"; then echo "MUTANT $1: sed did not apply (INVALID)"; return; fi
  if ! $ZIG cc -target x86_64-linux-musl -static -O1 -w -I"$W" -o "$W/t" "$W/tests/test_sysdata.c" 2>"$W/err"; then
    echo "MUTANT $1: build failed (INVALID)"; head -3 "$W/err"; return; fi
  if timeout 120 "$W/t" > "$W/out" 2>&1; then echo "MUTANT $1: SURVIVED"; else killed=$((killed+1)); echo "MUTANT $1: killed ($(grep -c '^FAIL' "$W/out") failing checks)"; fi
}
mut comm-strchr        's/rp = strrchr(buf, /rp = strchr(buf, /'
mut no-reset-check     's/if (cur.v < prev.v) { \*reset = 1; return sp_none(); }/if (0) {}/'
mut no-ifindex-identity 's/|| P->ifindex != I->ifindex.v) continue;/) continue;/'
mut no-start-identity  's/q->start != p->start_ticks.v || //'
mut abort-keeps-dir    's/    if (s->dir) closedir(s->dir);\n    s->dir = NULL;\n    s->pass_active = 0;//; /^SYSDATA_API void sp_sampler_abort/,/^}/ s/closedir(s->dir)/(void)0/'
mut no-min-interval    's/dt_ms < SP_RATE_MIN_MS || //'
mut no-proc-cap        's/if (y->nproc >= SP_PROC_MAX) { y->proc_omitted++; continue; }/if (y->nproc >= SP_PROC_MAX + 100000) {}/'
mut route-no-len-check 's/|| strlen(h) != 8 //'
mut ipv6-prefix-dec    's/sp_parse_u64(pf, \&e1, 16)/sp_parse_u64(pf, \&e1, 10)/'
mut cpu-no-backwards   's/if (total.v < s->prev_cpu_total || idle.v < s->prev_cpu_idle) y->cpu_reset = 1;/if (0) {}/'
mut step-ignores-budget 's/if (max_procs \&\& done >= max_procs) return SP_STEP_MORE;//'
rm -rf "$W"
echo "mutants killed $killed/$total"
[ $killed -eq $total ]
