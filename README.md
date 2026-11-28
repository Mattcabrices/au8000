# AU8000: making an old Samsung TV do real work

A custom launcher, apps and background services for a rooted **Samsung AU8000** smart TV
(2021, Tizen 6.0, 32-bit ARM, Linux 4.1). The goal is to turn a TV that normally just
runs streaming apps into a small, always-on Linux computer, without breaking Netflix.

It currently **hosts [mattcabrices.com](https://mattcabrices.com)** and runs a
**DeepSeek coding agent** directly on the TV.

## Purpose

1. **Use the hardware.** The TV has a quad-core ARM CPU, memory and a network connection
   that sit idle most of the day. This project runs useful things on it.
2. **Own the software.** It adds a launcher and native apps that the owner controls,
   instead of Samsung's ad-driven home screen.
3. **Keep it a TV.** Picture, sound, the remote and streaming apps must keep working.
   Every change is reversible, and nothing touches firmware or partitions.

## The compromise

The original goal was a **custom operating system** on the TV. That is parked because:

- **The kernel is signed.** The bootloader only boots Samsung's kernel, so a different
  kernel or OS can't be booted.
- **There's no recovery path.** There's no known way to restore the TV if a flash goes
  wrong, so writing to boot partitions isn't worth the risk.
- **UEP blocks unsigned programs.** Samsung's kernel refuses to execute any binary it
  didn't sign, even as root.

What runs instead is a **custom userspace on top of Tizen**:

- **Root** comes from [SamPwn](https://github.com/HackSucks/SamPwn) (MIT), which is
  required and not included here. Its boot hook (a gawk script, which UEP doesn't check)
  starts services at every boot.
- **Native programs** are built as static ARM binaries (with `zig cc` and musl). They run
  through a small .NET loader (`elf-run.dll`) inside Samsung's own signed `dotnet`, which
  is how they get past UEP.
- **Trimming Tizen** happens at runtime only, with `systemctl stop` and never `disable`
  or `mask`, so a reboot always restores the stock services. Some Samsung apps, such as
  Bixby, are relaunched by Samsung's app manager and can't be trimmed this way.
- **Some things are off the table.** Go binaries (for example `cloudflared`) crash under
  the loader, so the Cloudflare tunnel for the website runs on a PC on the same network.

## What it's used for

| Area | Folder | What it does |
| --- | --- | --- |
| Website | `tools/web-server/` | `auweb`, a tiny read-only static HTTP server in C (GET/HEAD only, no symlinks or dotfiles, timeouts, security headers). Serves mattcabrices.com through a Cloudflare tunnel. Autostarts at boot through one guarded line added to the SamPwn hook (`boot/`). `publish_site.py` publishes site edits from the PC. |
| DeepSeek agent | `tools/ai-cli/`, `tools/chat-common/` | DeepSeek chat and coding agent running natively on the TV, with file and shell tools and long conversations. It's controlled from the TV or from the PC (`chat.py`). Shares its chat core with `tools/claude-app/claude-core.*`. |
| Voice | `tools/voice-input/` | Hold-to-talk on the remote, with audio-to-text sent to the agent. |
| Launcher and apps | `tools/gui-app-sdk/`, `tools/app-*`, `tools/files-workspace/`, `tools/system-panels/`, `tools/player/`, `tools/media-bridge/` | Native GUI toolkit, app packaging and settings, a files app, system panels and media. |
| Control | `tools/app-control/`, `tools/browser-input/`, `tools/tv-exec.py` | Drive the TV from a PC: run commands, launch apps headless or on screen, send input. |
| Platform research | `tools/os-platform/`, `tools/platform-port/`, `tools/board-research/` | Groundwork for the parked custom-OS track: a minimal static init and runtime tested in QEMU, kernel and driver mapping, board source notes. |
| Utilities | `tools/core-utils/`, `tools/image-trim/`, `tools/preview/` | Small static tools, image helpers, host-side previews. |

**Not included yet:** the native **Claude** app for the TV is still being verified and
isn't in this repository.

## Safety rules the project follows

- No firmware, bootloader or partition writes.
- Service changes are runtime-only. A reboot restores stock Tizen.
- Anything added at boot has an off switch (for example, create the file
  `/opt/etc/au8000/auweb.disabled` to stop the website from starting) and keeps a copy
  of the original hook.
- Secrets such as API keys and tunnel tokens live only on the devices and are never
  committed.

## Requirements

- A Samsung AU8000 (Tizen 6.0) with Developer Mode and SamPwn installed.
- Windows with Python 3, Samsung's `sdb` and the Tizen CLI. Arch Linux in WSL with
  `zig` for cross-compiling.
- Device-specific state, downloads, evidence logs and SDK files go in the ignored
  `local/` folder. Third-party sources go in the ignored `vendor/` folder.

## Disclaimer

This is a personal hobby project for one TV the author owns. Rooting can void your
warranty and could damage your device. Use at your own risk. It isn't affiliated with
Samsung or the SamPwn authors.
