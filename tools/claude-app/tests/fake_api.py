"""Fake Anthropic Messages API over real TLS for claude-app host tests.

Serves POST /v1/messages on 127.0.0.1 with a test certificate. Each test sets
`api.scenario`; every request is recorded with its headers and parsed JSON
body. The x-api-key value is compared with the expected test key and only a
boolean is recorded, so no key value is ever written to evidence files.
"""
import json
import socket
import ssl
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MESSAGE_ID = "msg_test_0001"


def message(content, stop="end_turn", model="claude-opus-5-5", out_tokens=17):
    return {"id": MESSAGE_ID, "type": "message", "role": "assistant", "model": model,
            "content": content, "stop_reason": stop, "stop_sequence": None,
            "usage": {"input_tokens": 42, "output_tokens": out_tokens}}


def reply_content(n):
    return [{"type": "thinking", "thinking": "", "signature": f"sig-{n}-é\"\\/"},
            {"type": "text", "text": f"Reply {n}: “plain” text — café."},
            {"type": "text", "text": " Second block."}]


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):  # quiet
        pass

    def do_POST(self):
        api = self.server.api
        length = int(self.headers.get("content-length", "0") or 0)
        raw = self.rfile.read(length) if length else b""
        try:
            body = json.loads(raw)
        except ValueError:
            body = None
        headers = {k.lower(): v for k, v in self.headers.items()}
        record = {
            "path": self.path,
            "key_ok": headers.pop("x-api-key", None) == api.expected_key,
            "headers": headers,
            "body": body,
            "raw_len": len(raw),
            "t": time.monotonic(),
        }
        api.requests.append(record)
        getattr(self, "s_" + api.scenario.replace("-", "_"))(api, body)

    def send_json(self, code, obj, extra=None):
        data = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(data)))
        self.send_header("request-id", "req_test")
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(data)

    # ---- scenarios
    def s_ok(self, api, body):
        n = len(api.requests)
        if not api.requests[-1]["key_ok"]:
            return self.send_json(401, {"type": "error", "error": {"type": "authentication_error", "message": "invalid x-api-key"}})
        self.send_json(200, message(reply_content(n)))

    def s_chunked(self, api, body):
        data = json.dumps(message(reply_content(1))).encode()
        self.send_response(200)
        self.send_header("content-type", "application/json")
        self.send_header("transfer-encoding", "chunked")
        self.end_headers()
        for i in range(0, len(data), 37):
            part = data[i:i + 37]
            self.wfile.write(b"%x\r\n" % len(part) + part + b"\r\n")
        self.wfile.write(b"0\r\n\r\n")

    def s_auth(self, api, body):
        self.send_json(401, {"type": "error", "error": {"type": "authentication_error", "message": "invalid x-api-key"}})

    def s_overloaded(self, api, body):
        self.send_json(529, {"type": "error", "error": {"type": "overloaded_error", "message": "Overloaded"}})

    def s_html500(self, api, body):
        data = b"<html><body>Bad gateway</body></html>"
        self.send_response(502)
        self.send_header("content-type", "text/html")
        self.send_header("content-length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def s_refusal(self, api, body):
        self.send_json(200, message([], stop="refusal"))

    def s_max_tokens(self, api, body):
        self.send_json(200, message([{"type": "text", "text": "Partial answer"}], stop="max_tokens"))

    def s_badjson(self, api, body):
        data = b'{"type":"message","content":[{"type":"text","text":"unterminated'
        self.send_response(200)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def s_slow(self, api, body):
        api.release.wait(60)
        try:
            self.send_json(200, message(reply_content(1)))
        except OSError:
            pass

    def s_truncated(self, api, body):
        data = json.dumps(message(reply_content(1))).encode()
        self.send_response(200)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(data) + 500))
        self.end_headers()
        self.wfile.write(data[: len(data) // 2])
        self.wfile.flush()
        self.close_connection = True
        try:
            self.connection.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass

    def s_huge(self, api, body):
        text = "x" * (5 * 1024 * 1024)
        self.send_json(200, message([{"type": "text", "text": text}]))


class FakeApi:
    def __init__(self, certfile, keyfile, expected_key):
        self.expected_key = expected_key
        self.scenario = "ok"
        self.requests = []
        self.release = threading.Event()
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.httpd.daemon_threads = True
        self.httpd.api = self
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(certfile, keyfile)
        self.httpd.socket = ctx.wrap_socket(self.httpd.socket, server_side=True)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()

    def url(self, host="localhost"):
        return f"https://{host}:{self.port}/v1/messages"

    def reset(self, scenario):
        self.scenario = scenario
        self.requests = []
        self.release.clear()

    def stop(self):
        self.release.set()
        self.httpd.shutdown()
        self.httpd.server_close()
