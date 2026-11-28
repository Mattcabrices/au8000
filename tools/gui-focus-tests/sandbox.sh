#!/bin/sh
# Run a command in a private mount namespace (root in WSL only; nothing on the
# host changes):
#   * /usr/bin gains a test-only `dotnet` (overlay lowerdir STAGE/bin first), so
#     the production package command `/usr/bin/dotnet LOADER ENTRY ARGS` runs
#     the fixture entry directly instead of the TV's managed loader;
#   * /opt is a private tmpfs populated from STAGE/root/opt (fixture packages,
#     catalog and a copy of the hash-pinned loader file).
# Usage: sandbox.sh STAGE COMMAND [ARGS...]
set -eu
STAGE=$1; shift
export GF_STAGE="$STAGE"
exec unshare -m --propagation private sh -c '
  set -eu
  mount -t overlay overlay -o lowerdir="$GF_STAGE/bin":/usr/bin /usr/bin
  mount -t tmpfs -o mode=0755 tmpfs /opt
  cp -a "$GF_STAGE/root/opt/." /opt/
  exec "$@"' sandbox "$@"
