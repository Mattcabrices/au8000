#!/bin/sh
# Regenerate the Nike.M baseline config from the Samsung GPL tree.
# Run under WSL from the project root:
#   sh tools/board-research/build-config.sh [/mnt/c/AU8000]
# Does not build a kernel or DTB; see README.md for those blockers.
set -eu
ROOT=${1:-/mnt/c/AU8000}
K="$ROOT/local/board-research/kernel/linux-4.1.10"
[ -d "$K" ] || { echo "kernel tree missing: $K" >&2; exit 2; }
cd "$K"
make ARCH=arm Nike.M-Tizen_release_defconfig
echo "--- selected options ---"
grep -E "CONFIG_(ARCH_SDP_NIKE|MACH_SDP_DT|DRM_SDP|SECURITY_SFD_UEP|KEXEC|DEVMEM|KALLSYMS|MODULE_SIG|CMDLINE=)" .config || true
