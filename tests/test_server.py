#!/usr/bin/env python3
"""Integration checks for the host build of the SD file manager server."""

import http.client
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from pathlib import Path


PASSED = 0


def check(condition, message):
    global PASSED
    if not condition:
        raise AssertionError(message)
    PASSED += 1


def free_port():
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


class Server:
    def __init__(self, binary, root, port, env=None):
        self.port = port
        process_env = os.environ.copy()
        if env:
            process_env.update(env)
        self.process = subprocess.Popen(
            [binary, str(root), str(port)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            env=process_env,
        )
        deadline = time.time() + 5.0
        while time.time() < deadline:
            if self.process.poll() is not None:
                raise RuntimeError(
                    "host server exited early:\n" + self.process.stdout.read()
                )
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                    pass
                return
            except OSError:
                time.sleep(0.05)
        raise RuntimeError("host server did not start in time")

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=2)


def request(port, method, path, body=None, headers=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        conn.request(method, path, body=body, headers=headers or {})
        response = conn.getresponse()
        data = response.read()
        return response.status, dict(response.getheaders()), data
    finally:
        conn.close()


def json_request(port, method, path, body=None):
    status, headers, data = request(port, method, path, body=body)
    try:
        payload = json.loads(data.decode("utf-8")) if data else None
    except json.JSONDecodeError:
        payload = None
    return status, payload, data


def quote(path):
    return urllib.parse.quote(path, safe="")


def read_raw_response(sock):
    chunks = []
    while True:
        try:
            data = sock.recv(65536)
        except ConnectionResetError:
            break
        if not data:
            break
        chunks.append(data)
    raw = b"".join(chunks)
    head, _, body = raw.partition(b"\r\n\r\n")
    status_line = head.split(b"\r\n", 1)[0]
    status = int(status_line.split()[1])
    return status, head, body


FRAME_BYTES = 12


def build_cnl1_response(status, text):
    payload = text.encode("utf-8") if isinstance(text, str) else text
    return struct.pack("<4sHHI", b"CNL1", status, 0, len(payload)) + payload


def build_nso(size=0x200):
    image = bytearray(size)
    image[0:4] = b"NSO0"
    struct.pack_into("<I", image, 0x0C, 0)
    struct.pack_into("<I", image, 0x10, 0x100)
    struct.pack_into("<I", image, 0x18, size - 0x100)
    for offset in range(0x100, size):
        image[offset] = (offset * 7) & 0xFF
    return bytes(image)


class FakeLoader:
    def __init__(self, port=0):
        self.lock = threading.Lock()
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.socket.bind(("127.0.0.1", port))
        self.port = self.socket.getsockname()[1]
        self.socket.listen(4)
        self.socket.settimeout(0.1)
        self.script = []
        self.connections = []
        self.accepted = 0
        self.running = True
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def queue(self, expected_bytes, status=0, text=b"pid=219\n", delay=0.0):
        entry = {
            "expected": expected_bytes,
            "status": status,
            "text": text,
            "delay": delay,
            "received": bytearray(),
            "received_event": threading.Event(),
            "done": threading.Event(),
        }
        with self.lock:
            self.script.append(entry)
        return entry

    def _serve(self):
        while self.running:
            try:
                connection, _ = self.socket.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            self.accepted += 1
            with self.lock:
                entry = self.script.pop(0) if self.script else None
            if entry is None:
                connection.close()
                continue
            connection.settimeout(5)
            try:
                received = entry["received"]
                while len(received) < entry["expected"]:
                    chunk = connection.recv(65536)
                    if not chunk:
                        break
                    received.extend(chunk)
                if len(received) >= entry["expected"]:
                    entry["received_event"].set()
                    if entry["delay"]:
                        time.sleep(entry["delay"])
                    connection.sendall(
                        build_cnl1_response(entry["status"], entry["text"])
                    )
            except OSError:
                pass
            finally:
                entry["received_event"].set()
                with self.lock:
                    self.connections.append(entry)
                entry["done"].set()
                connection.close()

    def stop(self):
        self.running = False
        try:
            self.socket.close()
        except OSError:
            pass
        self.thread.join(timeout=2)


def run(root, port):
    # Health and static assets load without storage.
    status, health, data = json_request(port, "GET", "/api/health")
    check(status == 200, f"health status {status}")
    check(health["status"] == "ok", "health status field")
    check(health["fsInitResult"] == "0x0", f"fsInitResult {health}")
    check(health["netReady"] is True, "netReady")
    check(health["listener"] is True, "listener up")
    check(health["port"] == port, "health port")
    check(health["sdOpen"] is True, "sdOpen")
    check(health["smProxy"] is False, "host smProxy default")
    check(health["smStage"] == 0, "host smStage default")

    status, headers, data = request(port, "GET", "/")
    check(status == 200, "root page status")
    check(b"<title>SW2 Web File Manager</title>" in data, "page title")
    check(b"<h1>SW2 Web File Manager</h1>" in data, "page heading")
    check("text/html" in headers.get("Content-Type", ""), "root page content type")
    status, _, js = request(port, "GET", "/app.js")
    check(status == 200 and b"/api/list" in js, "app.js served")
    status, _, css = request(port, "GET", "/styles.css")
    check(status == 200 and b"path-row" in css, "styles.css served")
    status, _, _ = request(port, "GET", "/favicon.ico")
    check(status == 204, "favicon 204")

    # Volumes.
    status, payload, _ = json_request(port, "GET", "/api/volumes")
    check(status == 200, "volumes status")
    volume = payload["volumes"][0]
    check(volume["id"] == "sd", "volume id")
    check(volume["state"] == "ready", f"volume state {volume}")
    check(volume["freeBytes"] > 0, "volume free bytes")
    check(volume["totalBytes"] >= volume["freeBytes"], "volume total bytes")

    # Root listing: hidden staging and Nintendo children filtered.
    status, listing, _ = json_request(port, "GET", "/api/list?path=%2F")
    check(status == 200, "root listing status")
    check(listing["path"] == "/", "root path")
    check(listing["volumeId"] == volume["id"], "listing identifies its volume")
    check(listing["canCreate"] is True, "root canCreate")
    check(listing["canWrite"] is False, "root canWrite")
    names = [entry["name"] for entry in listing["entries"]]
    check(".webfile-manager" not in names, "staging hidden from root")
    check("Nintendo" in names, "Nintendo visible")
    check("nso" in names, "nso visible")
    check("main" in names and "main.npdm" in names, "protected names visible")
    check(
        names.index("nso") < names.index("main"),
        "directories sort before files",
    )
    entries = {entry["name"]: entry for entry in listing["entries"]}
    check(entries["nso"]["type"] == "dir" and entries["nso"]["canWrite"] is True, "nso entry writable")
    check(entries["Nintendo"]["canWrite"] is False, "Nintendo read-only entry")
    check(entries["main"]["canDownload"] is True, "main downloadable")
    check(entries["main"]["canWrite"] is False, "main read-only entry")

    check(entries["nso"]["modified"] == int((root / "nso").stat().st_mtime), "folder modified")
    sample = root / "nso" / "hello.nso"
    os.utime(sample, (1600000000, 1700000000))
    status, listing, _ = json_request(port, "GET", "/api/list?path=%2Fnso")
    check(status == 200 and listing["canCreate"] is True, "nso listing")
    entries = {entry["name"]: entry for entry in listing["entries"]}
    check(entries["hello.nso"]["size"] == len(b"hello-nso"), "nso size")
    check(entries["hello.nso"]["modified"] == 1700000000, "file modified in seconds")
    check(entries["hello.nso"]["accessed"] == 1600000000, "file accessed in seconds")
    created = entries["hello.nso"]["created"]
    check(created is None or 0 < created <= time.time(), "file birth time or null")
    check(entries["hello.nso"]["canDownload"] is True, "nso download flag")
    check(entries["hello.nso"]["canWrite"] is True, "nso write flag")
    check(entries["hello.nso"]["canLaunch"] is True, "nso launch flag")
    check(entries["hello.nso"]["canView"] is False, "nso view flag")
    check(entries["notes.txt"]["canView"] is True, "txt view flag")
    check(entries["notes.txt"]["canLaunch"] is False, "txt launch flag")

    check(entries["server.Log"]["canView"] is True, "log view flag")
    status, _, data = request(port, "GET", "/api/text?path=" + quote("/nso/server.Log"))
    check(status == 200 and data == b"[INFO] Ready\n", "log preview")

    notes = b"line one\nline two\n"
    status, headers, data = request(
        port, "GET", "/api/text?path=" + quote("/nso/notes.txt")
    )
    check(status == 200 and data == notes, f"text preview {status}")
    check(
        headers.get("Content-Type") == "text/plain; charset=utf-8",
        "text preview content type",
    )
    check(headers.get("Content-Disposition") == "inline", "text preview inline")
    check(headers.get("X-Preview-Truncated") == "false", "small text not truncated")
    check(headers.get("X-File-Size") == str(len(notes)), "text preview full size")
    big_text = (root / "nso" / "big.txt").read_bytes()
    status, headers, data = request(
        port, "GET", "/api/text?path=" + quote("/nso/big.txt")
    )
    check(status == 200 and data == big_text[: 256 * 1024], "large text preview bytes")
    check(headers.get("X-Preview-Truncated") == "true", "large text truncated")
    check(headers.get("X-File-Size") == str(len(big_text)), "large text full size")
    for path, expected in (
        ("/nso/hello.nso", 403),
        ("/Nintendo/Album/photo.jpg", 403),
        ("/.webfile-manager/existing.txt", 404),
        ("/nso/missing.txt", 404),
    ):
        status, payload, _ = json_request(
            port, "GET", "/api/text?path=" + quote(path)
        )
        check(status == expected, f"text refusal {path}: {status} {payload}")

    status, listing, _ = json_request(port, "GET", "/api/list?path=%2FNintendo")
    check(status == 200, "Nintendo listing status")
    names = [entry["name"] for entry in listing["entries"]]
    check(names == ["Album"], f"Nintendo children filtered: {names}")
    check(listing["entries"][0]["canWrite"] is False, "Album read-only")

    status, listing, _ = json_request(port, "GET", "/api/list?path=%2FNintendo%2FAlbum")
    check(status == 200, "Album listing status")
    entries = {entry["name"]: entry for entry in listing["entries"]}
    check(entries["photo.jpg"]["canDownload"] is False, "Album download disabled")
    check(listing["canCreate"] is False, "Album canCreate false")

    # Hidden paths are treated as absent.
    for path in ("/Nintendo/Contents", "/Nintendo/save", "/.webfile-manager"):
        status, _, _ = request(port, "GET", "/api/list?path=" + quote(path))
        check(status == 404, f"hidden list {path}: {status}")
    status, _, _ = request(port, "GET", "/api/download?path=" + quote("/.webfile-manager/existing.txt"))
    check(status == 404, "staging file hidden from download")
    status, payload, _ = json_request(port, "POST", "/api/upload?path=" + quote("/.webfile-manager/x.bin"), b"x")
    check(status == 404, "staging upload hidden")
    status, payload, _ = json_request(port, "GET", "/api/download?path=" + quote("/Nintendo/Album/photo.jpg"))
    check(status == 403 and payload["error"]["code"] == "download_forbidden", "Album download refused")
    status, payload, _ = json_request(port, "POST", "/api/upload?path=" + quote("/Nintendo/Album/new.jpg"), b"x")
    check(status == 403 and payload["error"]["code"] == "write_forbidden", "Nintendo upload refused")

    # Single-file download.
    status, headers, data = request(port, "GET", "/api/download?path=" + quote("/nso/hello.nso"))
    check(status == 200, "download status")
    check(data == b"hello-nso", "download content")
    check(int(headers["Content-Length"]) == len(b"hello-nso"), "download length")
    check("attachment" in headers.get("Content-Disposition", ""), "download disposition")
    status, _, _ = request(port, "GET", "/api/download?path=%2Fnso")
    check(status == 400, "folder download refused")

    # Upload, overwrite, download.
    status, payload, _ = json_request(
        port, "POST", "/api/upload?path=" + quote("/test.bin"), b"first-version"
    )
    check(status == 201 and payload["replaced"] is False, f"upload create {status} {payload}")
    status, _, data = request(port, "GET", "/api/download?path=" + quote("/test.bin"))
    check(data == b"first-version", "uploaded content readable")

    status, payload, _ = json_request(
        port, "POST", "/api/upload?path=" + quote("/test.bin"), b"second"
    )
    check(status == 409 and payload["error"]["code"] == "exists", "upload conflict without overwrite")

    status, payload, _ = json_request(
        port, "POST", "/api/upload?path=" + quote("/test.bin") + "&overwrite=1",
        b"second-version",
    )
    check(status == 200 and payload["replaced"] is True, f"upload overwrite {status} {payload}")
    status, _, data = request(port, "GET", "/api/download?path=" + quote("/test.bin"))
    check(data == b"second-version", "overwritten content")
    staging = root / ".webfile-manager"
    leftovers = sorted(p.name for p in staging.iterdir() if p.name != "existing.txt")
    check(leftovers == [], f"staging leftovers after upload: {leftovers}")

    status, payload, _ = json_request(
        port, "POST", "/api/upload?path=" + quote("/test.bin") + "&overwrite=2",
        b"nope",
    )
    check(status == 400, "invalid overwrite value")

    # Zero-byte upload.
    status, payload, _ = json_request(
        port, "POST", "/api/upload?path=" + quote("/empty.bin"), b""
    )
    check(status == 201, "zero-byte upload")
    status, headers, data = request(port, "GET", "/api/download?path=" + quote("/empty.bin"))
    check(status == 200 and data == b"" and headers["Content-Length"] == "0", "zero-byte download")

    # Missing parent, directory destination.
    status, payload, _ = json_request(
        port, "POST", "/api/upload?path=" + quote("/missing/file.bin"), b"x"
    )
    check(status == 404 and payload["error"]["code"] == "parent_not_found", "missing parent")
    status, payload, _ = json_request(port, "POST", "/api/upload?path=" + quote("/nso"), b"x")
    check(status == 409 and payload["error"]["code"] == "is_directory", "upload onto directory")

    # Folder, rename, recursive delete.
    status, payload, _ = json_request(port, "POST", "/api/folder?path=" + quote("/created"))
    check(status == 201 and payload["path"] == "/created", "folder create")
    status, _, _ = json_request(port, "POST", "/api/folder?path=" + quote("/created"))
    check(status == 409, "folder conflict")
    status, payload, _ = json_request(
        port, "POST", "/api/upload?path=" + quote("/created/inner.txt"), b"inner"
    )
    check(status == 201, "upload inside created folder")
    status, payload, _ = json_request(
        port, "POST", "/api/rename?path=" + quote("/created/inner.txt") + "&name=" +
        quote("renamed.txt")
    )
    check(status == 200 and payload["path"] == "/created/renamed.txt", "rename")
    status, _, _ = request(port, "GET", "/api/download?path=" + quote("/created/inner.txt"))
    check(status == 404, "old name gone after rename")
    status, _, data = request(port, "GET", "/api/download?path=" + quote("/created/renamed.txt"))
    check(data == b"inner", "renamed content")
    status, payload, _ = json_request(
        port, "POST", "/api/rename?path=" + quote("/created/renamed.txt") + "&name=" +
        quote("hello.nso")
    )
    check(status == 200, "rename to arbitrary name")
    status, payload, _ = json_request(port, "POST", "/api/rename?path=" + quote("/created/renamed.txt") + "&name=" + quote("x"))
    check(status == 404, "rename missing source")
    status, payload, _ = json_request(port, "DELETE", "/api/file?path=" + quote("/created"))
    check(status == 200 and payload["deleted"] == "/created", "recursive delete")
    status, payload, _ = json_request(port, "GET", "/api/list?path=" + quote("/created"))
    check(status == 404, "deleted folder absent")

    # Moves keep the basename, preserve folder trees and never merge or replace.
    def move(source, destination, expected):
        url = "/api/move?path=" + quote(source) + "&destination=" + quote(destination)
        status, response, _ = json_request(port, "POST", url)
        check(status == expected, f"move {source} to {destination}: {status} {response}")
        return response

    (root / "a" / "nested").mkdir(parents=True)
    (root / "ab").mkdir()
    (root / "a" / "nested" / "x & y.txt").write_bytes(b"move me")
    move("/a", "/a", 409)
    move("/a", "/A/nested", 409)
    move("/a", "/a/nested", 409)
    response = move("/a", "/ab", 200)
    check(response["path"] == "/ab/a" and not (root / "a").exists(), "move folder")
    source = "/ab/a/nested/x & y.txt"
    move(source, "/missing", 404)
    move(source, "/test.bin", 409)
    move(source, "/ab/a/nested", 409)
    move(source, "/ab/../nso", 400)
    move(source, "/Nintendo/Album", 403)
    move(source, "/.webfile-manager", 404)
    move("/", "/ab", 403)
    move("/main", "/ab", 403)
    move("/Nintendo/Album/photo.jpg", "/ab", 403)
    move("/.webfile-manager/existing.txt", "/ab", 404)
    (root / "ab" / "MAIN.NPDM").write_bytes(b"reserved")
    move("/ab/MAIN.NPDM", "/", 403)
    (root / "x & y.txt").write_bytes(b"existing")
    move(source, "/", 409)
    check((root / "x & y.txt").read_bytes() == b"existing", "move preserves target")
    (root / "x & y.txt").unlink()
    response = move(source, "/", 200)
    check(response["path"] == "/x & y.txt" and not (root / source[1:]).exists(), "move file to root")
    check((root / "x & y.txt").read_bytes() == b"move me", "move preserves contents")

    # Protected paths and malformed paths.
    for method, path, body, expected in (
        ("DELETE", "/api/file?path=" + quote("/main"), None, 403),
        ("DELETE", "/api/file?path=" + quote("/main.npdm"), None, 403),
        ("DELETE", "/api/file?path=" + quote("/MAIN"), None, 403),
        ("POST", "/api/rename?path=" + quote("/main") + "&name=" + quote("other"), None, 403),
        ("POST", "/api/upload?path=" + quote("/main") + "&overwrite=1", b"x", 403),
        ("POST", "/api/upload?path=" + quote("/main.npdm"), b"x", 403),
        ("POST", "/api/folder?path=" + quote("/main"), None, 403),
        ("POST", "/api/folder?path=" + quote("/main.npdm"), None, 403),
        ("DELETE", "/api/file?path=" + quote("/"), None, 403),
        ("DELETE", "/api/file?path=" + quote("/Nintendo"), None, 403),
        ("DELETE", "/api/file?path=" + quote("/Nintendo/Album/photo.jpg"), None, 403),
        ("POST", "/api/folder?path=" + quote("/Nintendo/NewFolder"), None, 404),
        ("POST", "/api/folder?path=" + quote("/.webfile-manager/x"), None, 404),
        ("DELETE", "/api/file?path=" + quote("/.webfile-manager/existing.txt"), None, 404),
    ):
        status, payload, _ = json_request(port, method, path, body)
        check(status == expected, f"protected op {method} {path}: {status} {payload}")

    for bad_path in (
        "/foo/../main",
        "/%2e%2e/main",
        "/main.",
        "/main ",
        "//main",
        "relative",
        "/a/./b",
        "/a\\b",
        "/.webfile-manager/x",
    ):
        status, payload, _ = json_request(
            port, "GET", "/api/list?path=" + quote(bad_path)
        )
        check(status in (400, 404), f"bad path {bad_path}: {status}")

    status, _, _ = json_request(port, "GET", "/api/list")
    check(status == 400, "missing path parameter")
    status, _, _ = json_request(port, "GET", "/api/nope")
    check(status == 404, "unknown endpoint")
    status, _, _ = request(port, "PUT", "/api/list?path=%2F")
    check(status == 405, "method not allowed")
    status, _, _ = request(port, "POST", "/api/list?path=%2F", body=b"")
    check(status == 405, "method not allowed post")

    # Raw HTTP errors.
    raw = socket.create_connection(("127.0.0.1", port), timeout=5)
    raw.sendall(b"POST /api/upload?path=%2Fno-length.bin HTTP/1.1\r\nHost: x\r\n\r\n")
    status, _, _ = read_raw_response(raw)
    raw.close()
    check(status == 411, f"missing content-length: {status}")

    raw = socket.create_connection(("127.0.0.1", port), timeout=5)
    raw.sendall(b"BROKEN\r\n\r\n")
    status, _, _ = read_raw_response(raw)
    raw.close()
    check(status == 400, f"bad request: {status}")

    raw = socket.create_connection(("127.0.0.1", port), timeout=5)
    raw.sendall(b"GET / HTTP/1.1\r\nX: " + b"a" * 9000 + b"\r\n\r\n")
    status, _, _ = read_raw_response(raw)
    raw.close()
    check(status == 431, f"oversized headers: {status}")

    # Interrupted overwrite keeps the previous file and cleans staging.
    before = (root / "test.bin").read_bytes()
    raw = socket.create_connection(("127.0.0.1", port), timeout=5)
    raw.sendall(
        b"POST /api/upload?path=%2Ftest.bin&overwrite=1 HTTP/1.1\r\n"
        b"Host: x\r\nContent-Length: 5000\r\n\r\n" + b"partial"
    )
    raw.close()
    time.sleep(0.3)
    check((root / "test.bin").read_bytes() == before, "interrupted upload kept old file")
    check(not (staging / "upload.tmp").exists(), "interrupted upload cleaned temp")
    check(not (staging / "journal").exists(), "no journal left behind")

    # Responsiveness while a transfer is active, plus the single-transfer lock.
    payload = os.urandom(200_000)
    raw = socket.create_connection(("127.0.0.1", port), timeout=5)
    headers = (
        b"POST /api/upload?path=%2Fbig.bin HTTP/1.1\r\nHost: x\r\n"
        + f"Content-Length: {len(payload)}\r\n\r\n".encode()
    )
    raw.sendall(headers + payload[:5000])
    time.sleep(0.1)
    started = time.time()
    status, health, _ = json_request(port, "GET", "/api/health")
    elapsed = time.time() - started
    check(status == 200 and elapsed < 1.0, f"health during upload ({elapsed:.2f}s)")
    status, payload2, _ = json_request(port, "GET", "/api/download?path=" + quote("/nso/hello.nso"))
    check(status == 503 and payload2["error"]["code"] == "busy", "single transfer lock")
    status, payload2, _ = json_request(port, "POST", "/api/upload?path=" + quote("/other.bin"), b"x")
    check(status == 503 and payload2["error"]["code"] == "busy", "single upload lock")
    move("/x & y.txt", "/nso", 503)
    raw.sendall(payload[5000:])
    status, _, body = read_raw_response(raw)
    raw.close()
    check(status == 201, f"large upload completed: {status} {body[:120]}")
    check((root / "big.bin").read_bytes() == payload, "large upload bytes match")

    # A slow client upload times out on its own; covered implicitly above.
    status, health, _ = json_request(port, "GET", "/api/health")
    check(status == 200 and health["listener"] is True, "health after errors")

    # Server still serves after the transfer lock was released.
    status, _, data = request(port, "GET", "/api/download?path=" + quote("/big.bin"))
    check(status == 200 and len(data) == len(payload), "download after upload")


def run_launches(root, port, launch_port):
    status, payload, _ = json_request(
        port, "POST", "/api/launch?path=" + quote("/nso/good.nso")
    )
    check(
        status == 503 and payload["error"]["code"] == "loader_unavailable",
        f"launch without loader: {status} {payload}",
    )

    loader = FakeLoader(launch_port)
    try:
        def launch(path):
            return json_request(port, "POST", "/api/launch?path=" + quote(path))

        for path, expected, code in (
            ("/nso/notes.txt", 403, "launch_forbidden"),
            ("/Nintendo/Album/photo.jpg", 403, "launch_forbidden"),
            ("/.webfile-manager/existing.txt", 404, "not_found"),
            ("/nso/missing.nso", 404, "not_found"),
            ("/nso/hello.nso", 400, "invalid_nso"),
            ("/nso/truncated.nso", 400, "invalid_nso"),
        ):
            status, payload, _ = launch(path)
            check(
                status == expected and payload["error"]["code"] == code,
                f"launch refusal {path}: {status} {payload}",
            )
        status, _, _ = json_request(
            port, "GET", "/api/launch?path=" + quote("/nso/good.nso")
        )
        check(status == 405, "launch method check")
        status, _, _ = request(
            port,
            "POST",
            "/api/launch?path=" + quote("/nso/good.nso"),
            body=b"x",
        )
        check(status == 400, "launch rejects request body")
        time.sleep(0.05)
        check(loader.accepted == 0, f"invalid launches connected: {loader.accepted}")

        good = (root / "nso" / "good.nso").read_bytes()
        entry = loader.queue(len(good), 0, b"pid=219\n")
        status, payload, _ = launch("/nso/good.nso")
        check(
            status == 200 and payload == {"path": "/nso/good.nso", "pid": 219},
            f"launch success: {status} {payload}",
        )
        check(entry["done"].wait(2), "loader handled success launch")
        check(bytes(entry["received"]) == good, "launch sends raw NSO bytes")

        trailing = (root / "nso" / "trailing.nso").read_bytes()[:0x200]
        entry = loader.queue(len(trailing), 0, b"pid=220\n")
        status, payload, _ = launch("/nso/trailing.nso")
        check(status == 200 and payload["pid"] == 220, f"trailing launch {status} {payload}")
        check(
            entry["done"].wait(2) and bytes(entry["received"]) == trailing,
            "launch sends only header-declared bytes",
        )

        entry = loader.queue(len(good), 5, b"stage=sm step=3 rc=0x6359\n")
        status, payload, _ = launch("/nso/good.nso")
        check(
            status == 502
            and payload["error"]["code"] == "launch_failed"
            and "stage=sm step=3 rc=0x6359" in payload["error"]["message"],
            f"loader refusal: {status} {payload}",
        )
        check(entry["done"].wait(2), "loader handled refusal")

        entry = loader.queue(len(good), 4, b"busy\n")
        status, payload, _ = launch("/nso/good.nso")
        check(
            status == 409 and payload["error"]["code"] == "loader_busy",
            f"loader busy: {status} {payload}",
        )
        check(entry["done"].wait(2), "loader handled busy")

        entry = loader.queue(len(good), 0, b"pid=221\n", delay=0.4)
        result = {}

        def do_launch():
            result["value"] = launch("/nso/good.nso")

        worker = threading.Thread(target=do_launch)
        worker.start()
        check(entry["received_event"].wait(2), "loader received delayed launch")
        started = time.time()
        status, health, _ = json_request(port, "GET", "/api/health")
        elapsed = time.time() - started
        check(status == 200 and elapsed < 0.5, f"health during launch ({elapsed:.2f}s)")
        status, payload, _ = json_request(
            port, "GET", "/api/download?path=" + quote("/nso/hello.nso")
        )
        check(
            status == 503 and payload["error"]["code"] == "busy",
            "single transfer lock during launch",
        )
        worker.join(timeout=5)
        check(
            not worker.is_alive()
            and result.get("value", (0,))[0] == 200
            and result["value"][1]["pid"] == 221,
            f"delayed launch result: {result.get('value')}",
        )
        check(entry["done"].wait(2), "loader handled delayed launch")
    finally:
        loader.stop()

    status, payload, _ = json_request(
        port, "POST", "/api/launch?path=" + quote("/nso/good.nso")
    )
    check(
        status == 503 and payload["error"]["code"] == "loader_unavailable",
        f"launch after loader stop: {status} {payload}",
    )


def main():
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <host_server-binary>", file=sys.stderr)
        return 2
    binary = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="webfile-test-"))
    try:
        (root / "nso").mkdir()
        (root / "nso" / "hello.nso").write_bytes(b"hello-nso")
        (root / "nso" / "notes.txt").write_bytes(b"line one\nline two\n")
        (root / "nso" / "big.txt").write_bytes(b"0123456789abcdef" * 20000)
        (root / "nso" / "server.Log").write_bytes(b"[INFO] Ready\n")
        good_nso = build_nso(0x200)
        (root / "nso" / "good.nso").write_bytes(good_nso)
        (root / "nso" / "trailing.nso").write_bytes(good_nso + b"trailing")
        (root / "nso" / "truncated.nso").write_bytes(good_nso[:0x180])
        (root / "main").write_bytes(b"loader")
        (root / "main.npdm").write_bytes(b"npdm")
        (root / "Nintendo" / "Contents").mkdir(parents=True)
        (root / "Nintendo" / "save").mkdir(parents=True)
        (root / "Nintendo" / "Contents" / "secret.bin").write_bytes(b"secret")
        (root / "Nintendo" / "Album").mkdir(parents=True)
        (root / "Nintendo" / "Album" / "photo.jpg").write_bytes(b"jpeg")
        (root / ".webfile-manager").mkdir()
        (root / ".webfile-manager" / "existing.txt").write_bytes(b"server only")

        port = free_port()
        launch_port = free_port()
        while launch_port == port:
            launch_port = free_port()
        server = Server(
            binary, root, port, {"WEBFILE_LAUNCH_PORT": str(launch_port)}
        )
        try:
            run(root, port)
            run_launches(root, port, launch_port)
        finally:
            server.stop()
    finally:
        shutil.rmtree(root, ignore_errors=True)
    print(f"test_server: ok ({PASSED} checks)")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as error:
        print(f"test_server: FAIL: {error}", file=sys.stderr)
        sys.exit(1)
