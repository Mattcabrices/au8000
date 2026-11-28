//! voice-net.zig — bounded DeepSeek ASR transport for the AU8000 voice input.
//!
//! One multipart/form-data POST to an explicit https:// URL, using Zig's
//! std.http.Client with certificate and host-name verification. CA roots come
//! from an explicit PEM bundle or the pinned Mozilla bundle embedded by
//! build.sh. The caller owns the overall deadline (voice-input uses alarm(2))
//! and is the only place that can submit the transcript.
//!
//! The API key is only written to the Authorization header. It is never copied
//! into results, messages or logs.

const std = @import("std");
const Io = std.Io;
const http = std.http;
const json = std.json;

pub const Request = extern struct {
    url: [*:0]const u8,
    ca_file: [*:0]const u8,
    api_key: [*]const u8,
    api_key_len: usize,
    wav: [*]const u8,
    wav_len: usize,
    max_response: usize,
};

pub const Result = extern struct {
    status: c_int,
    http_status: c_int,
    request_id: [128]u8,
    message: [256]u8,
    duration_ms: u64,
    text: ?[*]u8, // malloc'd NUL-terminated UTF-8; caller frees
    text_len: usize,
};

pub const E_OK: c_int = 0;
pub const E_ARGS: c_int = 1;
pub const E_CA: c_int = 2;
pub const E_NET: c_int = 3;
pub const E_TOO_LARGE: c_int = 4;
pub const E_JSON: c_int = 5;
pub const E_MEMORY: c_int = 6;
pub const E_HTTP: c_int = 7; // non-2xx; http_status is set

const boundary = "----AU8000VoiceBoundary7f3a9c2e";
const gpa = std.heap.c_allocator;

/// Mozilla root store from the pinned Alpine ca-certificates bundle.
const embedded_roots = @embedFile("cacert.pem");

fn addCertsFromPem(cb: *std.crypto.Certificate.Bundle, pem: []const u8, now_sec: i64) !void {
    const begin_marker = "-----BEGIN CERTIFICATE-----";
    const end_marker = "-----END CERTIFICATE-----";
    const b64 = std.base64.standard.decoderWithIgnore(" \t\r\n");
    try cb.bytes.ensureUnusedCapacity(gpa, @intCast(pem.len));
    var start: usize = 0;
    while (std.mem.findPos(u8, pem, start, begin_marker)) |b| {
        const cert_start = b + begin_marker.len;
        const cert_end = std.mem.findPos(u8, pem, cert_start, end_marker) orelse
            return error.MissingEndCertificateMarker;
        start = cert_end + end_marker.len;
        const enc = std.mem.trim(u8, pem[cert_start..cert_end], " \t\r\n");
        const decoded_start: u32 = @intCast(cb.bytes.items.len);
        const dest = cb.bytes.allocatedSlice()[decoded_start..];
        cb.bytes.items.len += try b64.decode(dest, enc);
        try cb.parseCert(gpa, decoded_start, now_sec);
    }
}

fn setStr(dst: []u8, src: []const u8) void {
    const n = @min(dst.len - 1, src.len);
    @memcpy(dst[0..n], src[0..n]);
    dst[n] = 0;
}

fn setFmt(dst: []u8, comptime fmt: []const u8, args: anytype) void {
    const s = std.fmt.bufPrint(dst[0 .. dst.len - 1], fmt, args) catch dst[0 .. dst.len - 1];
    dst[s.len] = 0;
}

fn dupZ(src: []const u8) ?[*]u8 {
    const raw = std.c.malloc(src.len + 1) orelse return null;
    const p: [*]u8 = @ptrCast(raw);
    @memcpy(p[0..src.len], src);
    p[src.len] = 0;
    return p;
}

fn validArgs(r: *const Request) bool {
    const url = std.mem.span(r.url);
    if (url.len < 8 or url.len > 2048 or !std.mem.startsWith(u8, url, "https://")) return false;
    if (r.api_key_len == 0 or r.api_key_len > 512) return false;
    for (r.api_key[0..r.api_key_len]) |c| {
        if (!(std.ascii.isAlphanumeric(c) or c == '-' or c == '_')) return false;
    }
    if (r.wav_len < 44 or r.wav_len > 8 * 1024 * 1024) return false;
    if (r.max_response < 1024 or r.max_response > 1024 * 1024) return false;
    return true;
}

fn buildBody(w: *Io.Writer, r: *const Request) !void {
    try w.print(
        "--{s}\r\nContent-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n" ++
            "Content-Type: audio/wav\r\n\r\n",
        .{boundary},
    );
    try w.writeAll(r.wav[0..r.wav_len]);
    try w.print("\r\n--{s}--\r\n", .{boundary});
}

fn str(v: json.Value, key: []const u8) ?[]const u8 {
    if (v != .object) return null;
    const x = v.object.get(key) orelse return null;
    return if (x == .string) x.string else null;
}

fn parseAsr(body: []const u8, out: *Result) c_int {
    var parsed = json.parseFromSlice(json.Value, gpa, body, .{}) catch {
        setStr(&out.message, "response is not JSON");
        return E_JSON;
    };
    defer parsed.deinit();
    const v = parsed.value;
    if (v != .object) {
        setStr(&out.message, "response is not a JSON object");
        return E_JSON;
    }
    const t = str(v, "text") orelse {
        setStr(&out.message, "response has no text field");
        return E_JSON;
    };
    if (str(v, "request_id")) |s| setStr(&out.request_id, s);
    if (v.object.get("duration_ms")) |n| {
        if (n == .integer and n.integer >= 0) {
            out.duration_ms = @intCast(n.integer);
        }
    }
    out.text = dupZ(t) orelse return E_MEMORY;
    out.text_len = t.len;
    return E_OK;
}

fn parseError(body: []const u8, out: *Result) void {
    var parsed = json.parseFromSlice(json.Value, gpa, body, .{}) catch {
        setFmt(&out.message, "HTTP {d}", .{out.http_status});
        return;
    };
    defer parsed.deinit();
    const v = parsed.value;
    if (v == .object) {
        if (v.object.get("error")) |e| {
            if (str(e, "message")) |m| {
                setFmt(&out.message, "{s}", .{m});
                return;
            }
            if (e == .string) {
                setFmt(&out.message, "{s}", .{e.string});
                return;
            }
        }
        if (str(v, "message")) |m| {
            setFmt(&out.message, "{s}", .{m});
            return;
        }
    }
    setFmt(&out.message, "HTTP {d}", .{out.http_status});
}

fn exchange(r: *const Request, out: *Result) c_int {
    const io = Io.Threaded.global_single_threaded.io();

    var body_w: Io.Writer.Allocating = .init(gpa);
    defer body_w.deinit();
    buildBody(&body_w.writer, r) catch |err| {
        setFmt(&out.message, "cannot build request: {s}", .{@errorName(err)});
        return E_ARGS;
    };

    var client: http.Client = .{ .allocator = gpa, .io = io };
    defer client.deinit();
    const now = Io.Clock.real.now(io);
    const ca_path = std.mem.span(r.ca_file);
    if (ca_path.len == 0) {
        addCertsFromPem(&client.ca_bundle, embedded_roots, now.toSeconds()) catch |err| {
            setFmt(&out.message, "built-in CA roots: {s}", .{@errorName(err)});
            return E_CA;
        };
    } else client.ca_bundle.addCertsFromFilePathAbsolute(gpa, io, now, ca_path) catch |err| {
        setFmt(&out.message, "CA bundle {s}: {s}", .{ ca_path, @errorName(err) });
        return E_CA;
    };
    if (client.ca_bundle.map.count() == 0) {
        setStr(&out.message, "CA bundle has no usable root certificates");
        return E_CA;
    }
    client.now = now;

    const resp_buf = gpa.alloc(u8, r.max_response) catch return E_MEMORY;
    defer gpa.free(resp_buf);
    var resp_w: Io.Writer = .fixed(resp_buf);

    var ctype_buf: [128]u8 = undefined;
    const ctype = std.fmt.bufPrint(&ctype_buf, "multipart/form-data; boundary={s}", .{boundary}) catch {
        setStr(&out.message, "content type overflow");
        return E_ARGS;
    };
    // Prefix "Bearer " without allocating: the HTTP header value needs one
    // contiguous slice, so build it in a small stack buffer.
    var auth_buf: [512 + 7]u8 = undefined;
    @memcpy(auth_buf[0..7], "Bearer ");
    @memcpy(auth_buf[7 .. 7 + r.api_key_len], r.api_key[0..r.api_key_len]);
    const extra = [_]http.Header{
        .{ .name = "authorization", .value = auth_buf[0 .. 7 + r.api_key_len] },
        .{ .name = "accept", .value = "application/json" },
    };
    defer @memset(auth_buf[0..], 0);

    const res = client.fetch(.{
        .location = .{ .url = std.mem.span(r.url) },
        .method = .POST,
        .payload = body_w.written(),
        .keep_alive = false,
        .redirect_behavior = .unhandled,
        .response_writer = &resp_w,
        .headers = .{
            .content_type = .{ .override = ctype },
            .user_agent = .{ .override = "au8000-voice-input/0.1" },
            .accept_encoding = .{ .override = "identity" },
        },
        .extra_headers = extra[0..],
    }) catch |err| {
        if (err == error.WriteFailed) {
            setFmt(&out.message, "response larger than {d} bytes", .{r.max_response});
            return E_TOO_LARGE;
        }
        setFmt(&out.message, "connection failed: {s}", .{@errorName(err)});
        return E_NET;
    };
    out.http_status = @intFromEnum(res.status);
    const body = resp_w.buffered();
    if (out.http_status < 200 or out.http_status > 299) {
        parseError(body, out);
        return E_HTTP;
    }
    return parseAsr(body, out);
}

export fn voice_asr_transcribe(r: *const Request, out: *Result) c_int {
    out.* = std.mem.zeroes(Result);
    if (!validArgs(r)) {
        setStr(&out.message, "invalid request arguments");
        out.status = E_ARGS;
        return E_ARGS;
    }
    out.status = exchange(r, out);
    return out.status;
}

// The result text is freed by voice_asr_free() in C (same libc allocator).
