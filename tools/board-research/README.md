# Nike-L source and local build recipe

Reproducible local work for the AU8000 board research. No TV commands, no firmware changes.
The source archive and extracted trees live under ignored `local/board-research/`.

## Source archive

| Field | Value |
| --- | --- |
| Entry | Samsung Open Source → TV & Video → TV → DTV → LED → `21_DTV_NikeL` |
| Models | includes `UN**AU8000FX**` |
| File | `21_DTV_NikeL.zip` |
| Size | 883,231,113 bytes |
| SHA-256 | `5124065508a6082f064c16086f708d7891d30ec07b307ab224b94464fd58b3d2` |
| Integrity | `unzip -t` reports no errors |
| Source IDs | `uploadId=9659`, `attachId=30099` |

The portal uses a CSRF-protected listing POST, a separate `POST /downSrcMPop` for the file popup,
and a single-use token for `POST /downSrcCode`. A reused token returns HTTP 403.

## Extract

```sh
cd local/board-research
unzip -o 21_DTV_NikeL.zip '21_DTV_NikeL/linux-4.1.10.tgz' -d .
mkdir -p kernel
tar -xzf 21_DTV_NikeL/linux-4.1.10.tgz -C kernel
unzip -o 21_DTV_NikeL.zip '21_DTV_NikeL/tztv-media-nike.tgz' -d .
mkdir -p media
tar -xzf 21_DTV_NikeL/tztv-media-nike.tgz -C media tztv-media-nike/sdp_drm_nike
```

Some powerpc selftest symlinks fail to extract on Windows; they are unrelated to ARM and do not
affect the config or board files.

## Config baseline

Run under WSL from the project root:

```sh
sh tools/board-research/build-config.sh
```

or directly:

```sh
cd local/board-research/kernel/linux-4.1.10
make ARCH=arm Nike.M-Tizen_release_defconfig
```

Recorded result: **succeeds** with the host toolchain (gcc 16.2.1); `.config` 100,975 bytes.
Only a Kconfig `-Wdangling-pointer` warning appears.

Resolved values of interest:

```
CONFIG_ARCH_SDP_NIKE=y
CONFIG_MACH_SDP_DT=y
CONFIG_DRM_SDP=y
CONFIG_SECURITY_SFD_UEP=y
CONFIG_SECURITY_SFD_UEP_CHECK_MODULE=y
# CONFIG_KEXEC is not set
# CONFIG_DEVMEM is not set
# CONFIG_KALLSYMS is not set
# CONFIG_MODULE_SIG is not set
CONFIG_CMDLINE="root=/dev/ram0 initrd=0x40800000,8M console=ttyS0,115200n8 user_debug=31 vmalloc=400M"
```

## Kernel/DTB build blockers

- The defconfig requires `CONFIG_CROSS_COMPILE="armv7l-tizen-linux-gnueabi-"`. The host toolchain
  is x86_64; `make ARCH=arm dtbs` stops at `kernel/bounds.s` with
  `armv7l-tizen-linux-gnueabi-gcc: command not found`.
- The matching compiler is shipped as source in `21_DTV_NikeL/gcc.tar.gz`; the archive's
  `readme_gcc.txt` says unpack it and run `./run.sh`, then use `WORKSPACE/`. Building that
  toolchain is a large prerequisite and was not attempted.
- **No Nike DTS exists in the archive.** No file under `arch/arm/boot/dts/` mentions nike/nikel,
  and the DTS Makefile has no SDP/Nike entries. A board DTB cannot be produced from this source
  even with the right compiler. The live `/proc/device-tree` or a firmware `dtb.bin` is currently
  the only board-specific device-tree source.
- `tztv-media-nike/sdp_drm_nike/sdp_drm_drv.c` includes `<drm/drm_tztv.h>`, which is absent from
  the archive. The out-of-tree DRM module therefore cannot be rebuilt from this package alone.

## Source facts

- Kernel `4.1.10`, files dated 2021-04-28; media package 2021-05-14. The TV's running kernel was
  built 2025-07-29 and the firmware is T-NKLAAKUC-2301.1. The archive is a board-family source
  match, not the running firmware's exact source.
- `arch/arm/mach-sdp/board-nike-dt.c` declares `samsung,sdp-nikem`, `samsung,sdp-nikel` and
  `samsung,sdp-nikem2`.
- The only Nike defconfig is `Nike.M-Tizen_release_defconfig` (Nike-M), not Nike-L.
- `security/sfd/uep/SfdUepHookHandlers.c` contains `s_uepStatus`.
- No bootloader (S-Boot/U-Boot/iBoot) source is included anywhere in the archive.

## DRM analysis

The private dumb-buffer ENOMEM is traced in `userspace/drm-mapping-analysis.md`. The proposed
review-only fallback patch is `0001-sdp-drm-cma-mmap-fallback.patch` in this directory. It has not
been applied, compiled or deployed.
