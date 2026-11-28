# voice-input — bounded audio-to-text prototype

Owned by the 2026-11-27 voice assignment. It does not touch the GUI, CLI,
`chat-common`, launchers, the package registry or any TV service.

## What works (tested offline)

- Strict 16-bit PCM WAV loader: RIFF/WAVE, mono/stereo, the DeepSeek rate list,
  8 MiB and 120 s caps, malformed/truncated/oversized rejection.
- Headerless 16-bit PCM wrapped into a canonical WAV.
- Provider-neutral `capture → transcript` boundary:
  - `fixture`: deterministic transcript for tests, no network.
  - `deepseek`: official `POST https://api.deepseek.com/v1/tools/asr`
    multipart upload over TLS with certificate/host-name verification and
    embedded Mozilla roots. Bounded response, explicit HTTP error mapping.
- AUC1 SUBMIT client for `/tmp/au8000-<provider>-<uid>/control`:
  one connect, one send, no retry, exact 1500-byte text rules, UTF-8 preserved.
  A timeout after the frame is sent leaves the outcome unknown; the tool does
  not retry, and only the app's `OK` reply counts as success.
- Explicit send contract: `transcribe` never sends; `submit` sends one explicit
  transcript; `run` sends only with `--send`.
- No shell evaluation, command interpolation, clipboard use or auto-submit.

## Build

```sh
sh tools/voice-input/build.sh x86_64-linux-musl local/voice-input/host
sh tools/voice-input/build.sh arm-linux-musleabihf local/voice-input/arm
```

Uses `local/toolchains/zig-0.17.1/zig`, the same pinned Zig and Alpine
ca-certificates bundle as the existing chat apps. Outputs are static.

## Test

```sh
sh tools/voice-input/run-tests.sh
```

The 28-test suite generates only synthetic WAVs, runs a fake AUC1 Unix socket and a
fake HTTPS ASR server on localhost with a throwaway test CA, and uses the key
`test-key` (never a real credential). It also runs the same tests against the
ARM32 binary under `qemu-arm-static` when available.

## Commands

```sh
# Synthetic audio, no network.
local/voice-input/host/voice-input make-fixture --out /tmp/tone.wav
local/voice-input/host/voice-input transcribe --wav /tmp/tone.wav

# Preview, then explicitly submit to an app-owned socket.
local/voice-input/host/voice-input run --wav /tmp/tone.wav \
  --socket /tmp/au8000-claude-0/control          # prints only
local/voice-input/host/voice-input run --wav /tmp/tone.wav \
  --socket /tmp/au8000-claude-0/control --send   # one submission

# Direct explicit text.
local/voice-input/host/voice-input submit \
  --socket /tmp/au8000-deepseek-0/control --text "hello"
```

`transcribe --provider deepseek` needs `--key-file` or `DEEPSEEK_API_KEY`; the
key is only placed in the Authorization header and is never printed. The
default endpoint is the official one, but the assignment tests it only against
the local fake server.

## Exit codes

| Code | Meaning |
| --- | --- |
| 0 | success |
| 2 | usage / invalid text |
| 3 | control socket connect failure |
| 4 | timeout |
| 5 | AUC1 protocol failure |
| 6 | file I/O |
| 7 | WAV/PCM format rejected |
| 8 | audio too large (8 MiB) |
| 9 | audio too long (120 s) |
| 10+N | app returned AUC1 result N |
| 20 | network/TLS transport |
| 21 | ASR returned non-2xx (408/504 map to 4) |
| 22 | ASR response was not the documented JSON |
| 23 | cancelled (process killed at the deadline) |
| 24 | out of memory |

## Implemented vs mocked

Implemented and tested: WAV/PCM validation, fixture provider, DeepSeek ASR
request/response transport against a local fake HTTPS server, AUC1 client,
fake-socket error cases, host and ARM32 static builds.

Mocked/absent: real remote-microphone capture, real DeepSeek credentials/calls,
Tizen voice-service integration, UI/activation indicator. Live TV tests have
not been run. Nothing here claims working remote dictation.

## Remote-source seam

A future capture backend only needs to fill `struct vi_audio` with a canonical
WAV and its duration; `do_transcribe()` and the AUC1 submit path are unchanged.
The current source is a file (`--wav` / `--pcm`). See
`userspace/voice-input1127.md` for the owner-present experiment.
