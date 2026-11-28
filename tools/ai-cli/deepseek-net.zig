//! claude-net.zig — HTTPS + JSON half of the AU8000 Claude app.
//!
//! Exposes one C ABI function, claude_net_exchange(), that builds a Messages
//! API request body from a bounded conversation, POSTs it over TLS with
//! certificate and host-name verification (Zig std.crypto.tls via
//! std.http.Client, CA roots loaded only from an explicit PEM bundle), and
//! parses the response. It is meant to run inside a short-lived forked child
//! of the GUI process: the parent owns the deadline and can SIGKILL it.
//!
//! The API key is passed in by the caller and only ever written into the
//! x-api-key request header. It is never copied into results or messages.

const std = @import("std");
const Io = std.Io;
const http = std.http;
const json = std.json;

pub const ROLE_USER: u8 = 0;
pub const ROLE_ASSISTANT: u8 = 1;

/// One conversation turn. User turns carry plain UTF-8 text. Assistant turns
/// carry the raw JSON `content` array exactly as the API returned it, so
/// thinking blocks, signatures and fallback blocks are echoed unchanged.
pub const Turn = extern struct {
    role: u8,
    data: [*]const u8,
    len: usize,
};

pub const Request = extern struct {
    url: [*:0]const u8,
    ca_file: [*:0]const u8,
    api_key: [*]const u8,
    api_key_len: usize,
    model: [*:0]const u8,
    system: [*:0]const u8,
    effort: [*:0]const u8, // "" omits output_config
    beta: [*:0]const u8, // "" omits anthropic-beta and fallbacks
    max_tokens: u32,
    turns: [*]const Turn,
    turn_count: usize,
    max_response: usize, // cap on the HTTP response body
};

pub const E_OK: c_int = 0;
pub const E_ARGS: c_int = 1;
pub const E_CA: c_int = 2;
pub const E_NET: c_int = 3; // DNS/connect/TLS/HTTP transport
pub const E_TOO_LARGE: c_int = 4;
pub const E_JSON: c_int = 5; // 2xx body that is not a valid message
pub const E_MEMORY: c_int = 6;
pub const E_HTTP: c_int = 7; // non-2xx; http_status and message are set

pub const Result = extern struct {
    status: c_int, // E_*
    http_status: c_int,
    stop_reason: [32]u8,
    model: [64]u8,
    output_tokens: u32,
    input_tokens: u32,
    message: [256]u8, // local error or API error type: message
    text: ?[*]u8, // malloc'd, NUL-terminated; caller frees
    text_len: usize,
    content: ?[*]u8, // malloc'd raw JSON content array; caller frees
    content_len: usize,
};

const gpa = std.heap.c_allocator;

/// Mozilla root store (from the pinned Alpine ca-certificates bundle), staged
/// next to this file by build.sh. Used when the caller passes ca_file = "".
const embedded_roots = @embedFile("cacert.pem");

/// In-memory variant of Certificate.Bundle.addCertsFromFile.
fn addCertsFromPem(cb: *std.crypto.Certificate.Bundle, pem: []const u8, now_sec: i64) !void {
    const begin_marker = "-----BEGIN CERTIFICATE-----";
    const end_marker = "-----END CERTIFICATE-----";
    const b64 = std.base64.standard.decoderWithIgnore(" \t\r\n");
    // Decoded DER is always shorter than its PEM text.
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

/// Build the request JSON. Exposed for host tests (claude_net_build_body).
fn buildBody(w: *Io.Writer, r: *const Request) !void {
    const opts: json.Stringify.Options = .{};
    try w.writeAll("{\"model\":");
    try json.Stringify.encodeJsonString(std.mem.span(r.model), opts, w);
    try w.print(",\"max_tokens\":{d}", .{r.max_tokens});
    try w.writeAll(",\"thinking\":{\"type\":\"disabled\"}");
    const system = std.mem.span(r.system);
    if (system.len > 0) {
        try w.writeAll(",\"system\":");
        try json.Stringify.encodeJsonString(system, opts, w);
    }
    const effort = std.mem.span(r.effort);
    if (effort.len > 0) {
        try w.writeAll(",\"output_config\":{\"effort\":");
        try json.Stringify.encodeJsonString(effort, opts, w);
        try w.writeAll("}");
    }
    if (std.mem.span(r.beta).len > 0) try w.writeAll(",\"fallbacks\":\"default\"");
    if (std.mem.startsWith(u8, std.mem.span(r.system), "AU8000_AGENT_V1\n")) {
        try w.writeAll(",\"tools\":");
        try w.writeAll(@embedFile("agent-tools.json"));
    }
    try w.writeAll(",\"messages\":[");
    for (r.turns[0..r.turn_count], 0..) |t, i| {
        if (i > 0) try w.writeAll(",");
        const data = t.data[0..t.len];
        if (t.role == ROLE_USER) {
            try w.writeAll("{\"role\":\"user\",\"content\":");
            try json.Stringify.encodeJsonString(data, opts, w);
            try w.writeAll("}");
        } else if (t.role == ROLE_ASSISTANT or t.role == 2) {
            // Must be a JSON array; validate before echoing verbatim.
            var parsed = json.parseFromSlice(json.Value, gpa, data, .{}) catch return error.BadTurn;
            defer parsed.deinit();
            if (parsed.value != .array) return error.BadTurn;
            try w.writeAll(if (t.role == 2) "{\"role\":\"user\",\"content\":" else "{\"role\":\"assistant\",\"content\":");
            try w.writeAll(data);
            try w.writeAll("}");
        } else return error.BadTurn;
    }
    try w.writeAll("]}");
}

fn validArgs(r: *const Request) bool {
    if (r.api_key_len == 0 or r.api_key_len > 512) return false;
    for (r.api_key[0..r.api_key_len]) |c| {
        if (!(std.ascii.isAlphanumeric(c) or c == '-' or c == '_')) return false;
    }
    if (r.turn_count == 0 or r.turn_count > 4096) return false;
    if (r.turns[r.turn_count - 1].role != ROLE_USER and r.turns[r.turn_count - 1].role != 2) return false;
    if (r.max_response < 1024 or r.max_response > 64 * 1024 * 1024) return false;
    return true;
}

fn str(v: json.Value, key: []const u8) ?[]const u8 {
    if (v != .object) return null;
    const x = v.object.get(key) orelse return null;
    return if (x == .string) x.string else null;
}

fn parseMessage(body: []const u8, out: *Result) c_int {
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
    const content = v.object.get("content") orelse {
        setStr(&out.message, "response has no content");
        return E_JSON;
    };
    if (content != .array) {
        setStr(&out.message, "response content is not an array");
        return E_JSON;
    }
    if (str(v, "stop_reason")) |s| setStr(&out.stop_reason, s);
    if (str(v, "model")) |s| setStr(&out.model, s);
    if (v.object.get("usage")) |u| if (u == .object) {
        if (u.object.get("output_tokens")) |n| if (n == .integer and n.integer >= 0) {
            out.output_tokens = @intCast(@min(n.integer, std.math.maxInt(u32)));
        };
        if (u.object.get("input_tokens")) |n| if (n == .integer and n.integer >= 0) {
            out.input_tokens = @intCast(@min(n.integer, std.math.maxInt(u32)));
        };
    };
    var text: std.ArrayList(u8) = .empty;
    defer text.deinit(gpa);
    for (content.array.items) |block| {
        const t = str(block, "type") orelse continue;
        if (!std.mem.eql(u8, t, "text")) continue;
        const s = str(block, "text") orelse continue;
        text.appendSlice(gpa, s) catch return E_MEMORY;
    }
    const raw = json.Stringify.valueAlloc(gpa, content, .{}) catch return E_MEMORY;
    defer gpa.free(raw);
    out.text = dupZ(text.items) orelse return E_MEMORY;
    out.text_len = text.items.len;
    out.content = dupZ(raw) orelse return E_MEMORY;
    out.content_len = raw.len;
    return E_OK;
}

fn parseError(body: []const u8, out: *Result) void {
    var parsed = json.parseFromSlice(json.Value, gpa, body, .{}) catch {
        setFmt(&out.message, "HTTP {d} (no JSON error body)", .{out.http_status});
        return;
    };
    defer parsed.deinit();
    const e = if (parsed.value == .object) parsed.value.object.get("error") else null;
    if (e) |ev| {
        const t = str(ev, "type") orelse "error";
        const m = str(ev, "message") orelse "";
        setFmt(&out.message, "{s}: {s}", .{ t, m });
    } else setFmt(&out.message, "HTTP {d}", .{out.http_status});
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
    client.now = now; // roots are fixed; never rescan system paths

    const resp_buf = gpa.alloc(u8, r.max_response) catch return E_MEMORY;
    defer gpa.free(resp_buf);
    var resp_w: Io.Writer = .fixed(resp_buf);

    // Zig 0.17.1 std.http.Client never writes `privileged_headers` (it only
    // strips them on redirects), so the key goes in extra_headers. Redirects
    // are not followed (.unhandled), so it is only ever sent to `url`.
    const extra = [_]http.Header{
        .{ .name = "x-api-key", .value = r.api_key[0..r.api_key_len] },
        .{ .name = "anthropic-version", .value = "2026-10-21" },
        .{ .name = "accept", .value = "application/json" },
        .{ .name = "anthropic-beta", .value = std.mem.span(r.beta) },
    };
    const nextra: usize = if (std.mem.span(r.beta).len > 0) 4 else 3;
    const res = client.fetch(.{
        .location = .{ .url = std.mem.span(r.url) },
        .method = .POST,
        .payload = body_w.written(),
        .keep_alive = false,
        .redirect_behavior = .unhandled,
        .response_writer = &resp_w,
        .headers = .{
            .content_type = .{ .override = "application/json" },
            .user_agent = .{ .override = "au8000-deepseek-cli/0.1" },
            .accept_encoding = .{ .override = "identity" },
        },
        .extra_headers = extra[0..nextra],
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
    return parseMessage(body, out);
}

export fn claude_net_exchange(r: *const Request, out: *Result) c_int {
    out.* = std.mem.zeroes(Result);
    if (!validArgs(r)) {
        setStr(&out.message, "invalid request arguments");
        out.status = E_ARGS;
        return E_ARGS;
    }
    out.status = exchange(r, out);
    return out.status;
}

/// Host-test hook: build the request body into a malloc'd buffer.
export fn claude_net_build_body(r: *const Request, out_len: *usize) ?[*]u8 {
    var w: Io.Writer.Allocating = .init(gpa);
    defer w.deinit();
    buildBody(&w.writer, r) catch return null;
    out_len.* = w.written().len;
    return dupZ(w.written());
}

export fn claude_net_free(p: ?[*]u8) void {
    if (p) |q| std.c.free(q);
}

// Agent-only C ABI. Shared Claude request/worker layouts remain unchanged.
const ToolCall = extern struct {
    id: [129]u8, name: [32]u8, path: [256]u8, program: [32]u8,
    text: ?[*]u8, text_len: usize,
    args: [8][256]u8, argc: u32, timeout_ms: u32,
    offset: u32, limit: u32, old_text: [4097]u8, input: [8193]u8,
};
fn toolString(dst: []u8, value: []const u8) bool {
    if (value.len >= dst.len or std.mem.indexOfScalar(u8, value, 0) != null) return false;
    setStr(dst, value); return true;
}
export fn deepseek_tool_parse(raw: [*]const u8, len: usize, index: u32, out: *ToolCall) c_int {
    out.* = std.mem.zeroes(ToolCall); out.timeout_ms = 3000; out.limit = 16384;
    var parsed = json.parseFromSlice(json.Value, gpa, raw[0..len], .{}) catch return -1;
    defer parsed.deinit(); if (parsed.value != .array) return -1;
    var found: u32 = 0;
    for (parsed.value.array.items) |block| {
        const typ = str(block, "type") orelse continue;
        if (!std.mem.eql(u8, typ, "tool_use")) continue;
        if (found != index) { found += 1; continue; }
        const id = str(block, "id") orelse return -1;
        if (id.len == 0 or !toolString(&out.id, id)) return -1;
        for (id) |c| if (!(std.ascii.isAlphanumeric(c) or c == '_' or c == '-')) { return -1; };
        if (!toolString(&out.name, str(block, "name") orelse return -1)) return -1;
        const name = std.mem.span(@as([*:0]const u8, @ptrCast(&out.name)));
        if (std.mem.eql(u8,name,"shell")) out.timeout_ms = 30000;
        if (std.mem.eql(u8,name,"start_job")) out.timeout_ms = 120000;
        if (std.mem.eql(u8,name,"system_info")) out.timeout_ms = 10000;
        const input = block.object.get("input") orelse return -1;
        if (input != .object) return -1;
        if (input.object.get("path")) |v| { if (v != .string or !toolString(&out.path, v.string)) return -1; }
        if (input.object.get("program")) |v| { if (v != .string or !toolString(&out.program, v.string)) return -1; }
        if (input.object.get("timeout_ms")) |v| {
            if (v != .integer or v.integer < 100 or v.integer > 600000) return -1;
            out.timeout_ms = @intCast(v.integer);
        }
        if (input.object.get("arguments")) |v| {
            if (v != .array or v.array.items.len > 8) return -1;
            for (v.array.items, 0..) |arg, i| {
                if (arg != .string or !toolString(&out.args[i], arg.string)) return -1;
            }
            out.argc = @intCast(v.array.items.len);
        }
        if (input.object.get("old_text")) |v| { if (v != .string or !toolString(&out.old_text,v.string)) return -1; }
        if (input.object.get("stdin")) |v| { if (v != .string or !toolString(&out.input,v.string)) return -1; }
        if (input.object.get("offset")) |v| { if (v != .integer or v.integer < 0 or v.integer > 1048576) return -1; out.offset = @intCast(v.integer); }
        if (input.object.get("limit")) |v| { if (v != .integer or v.integer < 1 or v.integer > 16384) return -1; out.limit = @intCast(v.integer); }
        // Allocate last: all previous validation failures leave no allocation.
        if (input.object.get("text")) |v| {
            if (v != .string or v.string.len > 16384 or std.mem.indexOfScalar(u8, v.string, 0) != null) return -1;
            out.text = dupZ(v.string) orelse return -1; out.text_len = v.string.len;
        }
        return 1;
    }
    return 0;
}
export fn deepseek_tool_result(id: [*:0]const u8, text: [*]const u8, len: usize, bad: c_int, size: *usize) ?[*]u8 {
    var writer: Io.Writer.Allocating = .init(gpa); defer writer.deinit();
    const w = &writer.writer;
    w.writeAll("{\"type\":\"tool_result\",\"tool_use_id\":") catch return null;
    json.Stringify.encodeJsonString(std.mem.span(id), .{}, w) catch return null;
    w.writeAll(",\"content\":") catch return null;
    json.Stringify.encodeJsonString(text[0..len], .{}, w) catch return null;
    if (bad != 0) w.writeAll(",\"is_error\":true") catch return null;
    w.writeAll("}") catch return null;
    size.* = writer.written().len; return dupZ(writer.written());
}

export fn deepseek_utf8_valid(data: [*]const u8, len: usize) c_int { return if (std.unicode.utf8ValidateSlice(data[0..len])) 1 else 0; }
