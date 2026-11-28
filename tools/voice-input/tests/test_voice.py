#!/usr/bin/env python3
"""Offline tests for tools/voice-input.

Everything here is synthetic: WAV fixtures generated in a temp dir, a fake
AUC1 Unix socket, and a fake HTTPS ASR server on localhost with a test CA.
No real key, no TV, no external network, no microphone.
"""
import http.server
import json
import os
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import wave

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("VOICE_INPUT", os.path.join(ROOT, "local", "voice-input", "host", "voice-input"))
MAX_TEXT = 1500


def run(args, data=None, timeout=20, env_extra=None):
    env = os.environ.copy()
    env.pop("DEEPSEEK_API_KEY", None)
    if env_extra:
        env.update(env_extra)
    return subprocess.run(
        [BIN] + args,
        input=data,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
        env=env,
    )


def write_wav(path, rate=16000, channels=1, seconds=1.0, sample_width=2):
    frames = int(rate * seconds)
    with wave.open(path, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(sample_width)
        w.setframerate(rate)
        if sample_width == 2:
            payload = b"".join(struct.pack("<h", (i * 97) % 2000 - 1000) for i in range(frames * channels))
        else:
            payload = bytes((i % 251) for i in range(frames * channels))
        w.writeframes(payload)


def frame(payload, op=2, flags=0):
    return b"AUC1" + struct.pack("<III", op, flags, len(payload)) + payload


def reply(result, op=2, payload=b""):
    return b"AUR1" + struct.pack("<III", result, op, len(payload)) + payload


class FakeChat:
    """One scenario per instance; records every frame it receives."""

    def __init__(self, path, mode="ok", delay=0.0):
        self.path = path
        self.mode = mode
        self.delay = delay
        self.frames = []
        self.connections = 0
        self.stop_event = threading.Event()
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.bind(path)
        self.sock.listen(8)
        self.sock.settimeout(0.2)
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    @staticmethod
    def _read_exact(c, n):
        buf = b""
        while len(buf) < n:
            chunk = c.recv(n - len(buf))
            if not chunk:
                raise ConnectionError("short frame")
            buf += chunk
        return buf

    def _read_frame(self, c):
        hdr = self._read_exact(c, 16)
        if hdr[:4] != b"AUC1":
            raise ValueError("bad magic")
        op, flags, length = struct.unpack("<III", hdr[4:])
        payload = self._read_exact(c, length) if length else b""
        return op, flags, payload

    def _serve(self):
        while not self.stop_event.is_set():
            try:
                c, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            self.connections += 1
            with c:
                c.settimeout(5)
                try:
                    f = self._read_frame(c)
                except Exception:
                    continue
                self.frames.append(f)
                try:
                    if self.mode == "ok":
                        c.sendall(reply(0))
                    elif self.mode == "busy":
                        c.sendall(reply(5))
                    elif self.mode == "disconnect":
                        pass
                    elif self.mode == "slow":
                        time.sleep(self.delay)
                        c.sendall(reply(0))
                except OSError:
                    pass

    def close(self):
        self.stop_event.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=2)


class FakeAsr(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        self.server.requests.append(
            {"path": self.path, "headers": dict(self.headers), "body": body}
        )
        mode = self.server.mode
        if mode == "ok":
            payload = json.dumps(
                {"request_id": "req_test", "text": self.server.text, "duration_ms": 1234}
            ).encode()
            self._send(200, payload)
        elif mode == "http429":
            self._send(429, b'{"error":{"message":"rate limited","type":"rate_limit"}}')
        elif mode == "http504":
            self._send(504, b'{"error":{"message":"recognition timed out"}}')
        elif mode == "badjson":
            self._send(200, b"not json")
        elif mode == "big":
            self._send(200, b'{"text":"' + b"x" * 70000 + b'"}')
        elif mode == "delay":
            time.sleep(30)
            try:
                self._send(200, b'{"text":"late","duration_ms":1}')
            except OSError:
                pass

    def _send(self, status, body):
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True


class AsrServer:
    def __init__(self, cert, key, mode="ok", text="hello from fake asr"):
        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FakeAsr)
        self.httpd.daemon_threads = True
        self.httpd.mode = mode
        self.httpd.text = text
        self.httpd.requests = []
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(cert, key)
        self.httpd.socket = ctx.wrap_socket(self.httpd.socket, server_side=True)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        self.thread.join(timeout=3)


def make_certs(d):
    ca_key = os.path.join(d, "ca.key")
    ca_pem = os.path.join(d, "ca.pem")
    srv_key = os.path.join(d, "server.key")
    srv_csr = os.path.join(d, "server.csr")
    srv_pem = os.path.join(d, "server.pem")
    ext = os.path.join(d, "server.ext")
    with open(ext, "w") as f:
        f.write(
            "basicConstraints=CA:FALSE\n"
            "keyUsage=digitalSignature,keyEncipherment\n"
            "extendedKeyUsage=serverAuth\n"
            "subjectAltName=DNS:localhost,IP:127.0.0.1\n"
        )
    subprocess.run(
        ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
         "-keyout", ca_key, "-out", ca_pem, "-days", "2",
         "-subj", "/CN=AU8000 Voice Test CA",
         "-addext", "basicConstraints=critical,CA:TRUE",
         "-addext", "keyUsage=critical,keyCertSign,cRLSign"],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    subprocess.run(
        ["openssl", "req", "-newkey", "rsa:2048", "-nodes",
         "-keyout", srv_key, "-out", srv_csr, "-subj", "/CN=localhost"],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    subprocess.run(
        ["openssl", "x509", "-req", "-in", srv_csr, "-CA", ca_pem,
         "-CAkey", ca_key, "-CAcreateserial", "-out", srv_pem,
         "-days", "2", "-extfile", ext],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    return ca_pem, srv_pem, srv_key


class VoiceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not os.path.isfile(BIN):
            raise unittest.SkipTest(f"missing binary: {BIN}")
        cls.certdir = tempfile.mkdtemp(prefix="voice-certs-")
        cls.ca, cls.cert, cls.key = make_certs(cls.certdir)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.certdir, ignore_errors=True)

    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="voice-test-")
        self.wav = os.path.join(self.dir, "tone.wav")
        write_wav(self.wav, seconds=1.0)

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def test_help_exits_zero(self):
        p = run(["--help"])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn(b"transcribe", p.stdout)

    def test_control_character_rejected(self):
        srv, path = self._chat()
        p = run(["submit", "--socket", path, "--text", "a\x01b"])
        self.assertEqual(p.returncode, 2, p.stderr)
        time.sleep(0.2)
        self.assertEqual(srv.connections, 0)

    def test_fixture_transcribe_exact(self):
        p = run(["transcribe", "--wav", self.wav, "--fixture-text", "héllo 世界"])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout, "héllo 世界\n".encode())

    def test_fixture_json(self):
        p = run(["transcribe", "--wav", self.wav, "--json", "--fixture-text", 'a"b'])
        self.assertEqual(p.returncode, 0, p.stderr)
        doc = json.loads(p.stdout)
        self.assertEqual(doc["text"], 'a"b')
        self.assertEqual(doc["duration_ms"], 1000)

    def test_stereo_wav(self):
        stereo = os.path.join(self.dir, "stereo.wav")
        write_wav(stereo, channels=2, seconds=1.0)
        p = run(["transcribe", "--wav", stereo, "--fixture-text", "stereo"])
        self.assertEqual(p.returncode, 0, p.stderr)

    def test_pcm_wrap(self):
        pcm = os.path.join(self.dir, "raw.pcm")
        with open(pcm, "wb") as f:
            f.write(b"\x00\x00" * 16000)
        p = run(["transcribe", "--pcm", pcm, "--rate", "16000", "--fixture-text", "pcm"])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout, b"pcm\n")

    def test_reject_8bit(self):
        bad = os.path.join(self.dir, "bad8.wav")
        write_wav(bad, sample_width=1)
        p = run(["transcribe", "--wav", bad])
        self.assertEqual(p.returncode, 7, p.stderr)

    def test_reject_rate(self):
        bad = os.path.join(self.dir, "badrate.wav")
        write_wav(bad, rate=11025)
        p = run(["transcribe", "--wav", bad])
        self.assertEqual(p.returncode, 7, p.stderr)

    def test_reject_empty(self):
        bad = os.path.join(self.dir, "empty.wav")
        with wave.open(bad, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(16000)
            w.writeframes(b"")
        p = run(["transcribe", "--wav", bad])
        self.assertEqual(p.returncode, 7, p.stderr)

    def test_reject_truncated(self):
        bad = os.path.join(self.dir, "trunc.wav")
        with open(self.wav, "rb") as f:
            data = f.read()
        with open(bad, "wb") as f:
            f.write(data[:-100])
        p = run(["transcribe", "--wav", bad])
        self.assertEqual(p.returncode, 7, p.stderr)

    def test_reject_too_long(self):
        bad = os.path.join(self.dir, "long.wav")
        write_wav(bad, rate=8000, seconds=121)
        p = run(["transcribe", "--wav", bad])
        self.assertEqual(p.returncode, 9, p.stderr)

    def test_reject_too_large(self):
        bad = os.path.join(self.dir, "big.wav")
        with open(bad, "wb") as f:
            f.write(b"RIFF" + struct.pack("<I", 8 * 1024 * 1024) + b"WAVE")
            f.seek(8 * 1024 * 1024)
            f.write(b"\0")
        p = run(["transcribe", "--wav", bad])
        self.assertEqual(p.returncode, 8, p.stderr)

    def _chat(self, mode="ok", delay=0.0):
        path = os.path.join(self.dir, "control")
        srv = FakeChat(path, mode=mode, delay=delay)
        self.addCleanup(srv.close)
        return srv, path

    def test_auc1_utf8_exact_once(self):
        srv, path = self._chat()
        text = "Olá, 世界.\nSecond line."
        p = run(["submit", "--socket", path, "--text", text])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(srv.connections, 1)
        op, flags, payload = srv.frames[0]
        self.assertEqual((op, flags), (2, 0))
        self.assertEqual(payload.decode(), text)

    def test_auc1_busy(self):
        srv, path = self._chat(mode="busy")
        p = run(["submit", "--socket", path, "--text", "hello"])
        self.assertEqual(p.returncode, 15, p.stderr)
        self.assertIn(b"BUSY", p.stderr)
        self.assertEqual(srv.connections, 1)

    def test_auc1_missing(self):
        p = run(["submit", "--socket", os.path.join(self.dir, "nope"), "--text", "hello"])
        self.assertEqual(p.returncode, 3, p.stderr)

    def test_auc1_disconnect(self):
        srv, path = self._chat(mode="disconnect")
        p = run(["submit", "--socket", path, "--text", "hello"])
        self.assertEqual(p.returncode, 5, p.stderr)
        self.assertEqual(srv.connections, 1)

    def test_auc1_oversize_rejected_before_connect(self):
        srv, path = self._chat()
        p = run(["submit", "--socket", path, "--text", "a" * (MAX_TEXT + 1)])
        self.assertEqual(p.returncode, 8, p.stderr)
        time.sleep(0.2)
        self.assertEqual(srv.connections, 0)

    def test_auc1_text_file(self):
        srv, path = self._chat()
        tf = os.path.join(self.dir, "text.txt")
        with open(tf, "wb") as f:
            f.write("from file\n".encode())
        p = run(["submit", "--socket", path, "--text-file", tf])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(srv.frames[0][2], b"from file\n")

    def test_auc1_timeout_no_retry(self):
        srv, path = self._chat(mode="slow", delay=3)
        start = time.time()
        p = run(["submit", "--socket", path, "--text", "hello", "--timeout-ms", "300"])
        self.assertEqual(p.returncode, 4, p.stderr)
        self.assertLess(time.time() - start, 3)
        self.assertEqual(srv.connections, 1)

    def test_run_without_send_does_not_contact_app(self):
        srv, path = self._chat()
        p = run(["run", "--wav", self.wav, "--socket", path, "--fixture-text", "preview"])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout, b"preview\n")
        self.assertIn(b"not sent", p.stderr)
        time.sleep(0.2)
        self.assertEqual(srv.connections, 0)

    def test_run_send(self):
        srv, path = self._chat()
        p = run(["run", "--wav", self.wav, "--socket", path, "--send", "--fixture-text", "run send"])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(srv.frames[0][2], b"run send")
        self.assertEqual(srv.connections, 1)

    def test_deepseek_fake_https(self):
        asr = AsrServer(self.cert, self.key, text="transcribed by fake ASR")
        self.addCleanup(asr.close)
        keyfile = os.path.join(self.dir, "key")
        with open(keyfile, "w") as f:
            f.write("test-key\n")
        p = run([
            "transcribe", "--wav", self.wav, "--provider", "deepseek",
            "--url", f"https://localhost:{asr.port}/v1/tools/asr",
            "--ca", self.ca, "--key-file", keyfile,
        ])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout, b"transcribed by fake ASR\n")
        self.assertEqual(len(asr.httpd.requests), 1)
        req = asr.httpd.requests[0]
        headers = {k.lower(): v for k, v in req["headers"].items()}
        self.assertEqual(headers.get("authorization"), "Bearer test-key")
        ctype = headers.get("content-type", "")
        self.assertTrue(ctype.startswith("multipart/form-data; boundary="), ctype)
        boundary = ctype.split("boundary=", 1)[1].encode()
        parts = req["body"].split(b"--" + boundary)
        filepart = next(x for x in parts if b'name="file"' in x)
        head, payload = filepart.split(b"\r\n\r\n", 1)
        self.assertTrue(payload.endswith(b"\r\n"))
        with open(self.wav, "rb") as f:
            self.assertEqual(payload[:-2], f.read())

    def test_deepseek_http_error(self):
        asr = AsrServer(self.cert, self.key, mode="http429")
        self.addCleanup(asr.close)
        keyfile = os.path.join(self.dir, "key")
        with open(keyfile, "w") as f:
            f.write("secret-test-key\n")
        p = run([
            "transcribe", "--wav", self.wav, "--provider", "deepseek",
            "--url", f"https://localhost:{asr.port}/v1/tools/asr",
            "--ca", self.ca, "--key-file", keyfile,
        ])
        self.assertEqual(p.returncode, 21, p.stderr)
        self.assertIn(b"rate limited", p.stderr)
        self.assertIn(b"429", p.stderr)
        self.assertNotIn(b"secret-test-key", p.stderr + p.stdout)

    def test_deepseek_timeout_http(self):
        asr = AsrServer(self.cert, self.key, mode="http504")
        self.addCleanup(asr.close)
        keyfile = os.path.join(self.dir, "key")
        with open(keyfile, "w") as f:
            f.write("test-key")
        p = run([
            "transcribe", "--wav", self.wav, "--provider", "deepseek",
            "--url", f"https://localhost:{asr.port}/v1/tools/asr",
            "--ca", self.ca, "--key-file", keyfile,
        ])
        self.assertEqual(p.returncode, 4, p.stderr)
        self.assertIn(b"504", p.stderr)

    def test_deepseek_bad_json(self):
        asr = AsrServer(self.cert, self.key, mode="badjson")
        self.addCleanup(asr.close)
        keyfile = os.path.join(self.dir, "key")
        with open(keyfile, "w") as f:
            f.write("test-key")
        p = run([
            "transcribe", "--wav", self.wav, "--provider", "deepseek",
            "--url", f"https://localhost:{asr.port}/v1/tools/asr",
            "--ca", self.ca, "--key-file", keyfile,
        ])
        self.assertEqual(p.returncode, 22, p.stderr)

    def test_deepseek_response_cap(self):
        asr = AsrServer(self.cert, self.key, mode="big")
        self.addCleanup(asr.close)
        keyfile = os.path.join(self.dir, "key")
        with open(keyfile, "w") as f:
            f.write("test-key")
        p = run([
            "transcribe", "--wav", self.wav, "--provider", "deepseek",
            "--url", f"https://localhost:{asr.port}/v1/tools/asr",
            "--ca", self.ca, "--key-file", keyfile,
        ])
        self.assertEqual(p.returncode, 8, p.stderr)

    def test_deepseek_deadline_kills_request(self):
        asr = AsrServer(self.cert, self.key, mode="delay")
        self.addCleanup(asr.close)
        keyfile = os.path.join(self.dir, "key")
        with open(keyfile, "w") as f:
            f.write("test-key")
        start = time.time()
        p = run([
            "transcribe", "--wav", self.wav, "--provider", "deepseek",
            "--url", f"https://localhost:{asr.port}/v1/tools/asr",
            "--ca", self.ca, "--key-file", keyfile, "--deadline", "1",
        ], timeout=8)
        self.assertEqual(p.returncode, -14, "expected SIGALRM, got %r" % (p.returncode,))
        self.assertLess(time.time() - start, 6)
        self.assertEqual(p.stdout, b"")

    def test_default_endpoint_is_not_contacted_without_provider(self):
        # Fixture provider is the default; no socket, no network.
        p = run(["transcribe", "--wav", self.wav])
        self.assertEqual(p.returncode, 0, p.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
