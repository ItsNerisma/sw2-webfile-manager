#!/usr/bin/env python3
"""Integration checks for the host build of the SD file manager server."""

import http.client
import io
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.parse
import zipfile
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


SAVE_DIAGNOSTIC = "/api/saves/diagnostic"
SAVE_APP = "0100000000000001"
SAVE_UID_ONE = "fedcba98765432100000000000000000"
SAVE_UID_TWO = "00000000000000000000000000000001"


def run_save_diagnostic(binary, root):
    def probe(scenario):
        server = Server(binary, root, free_port(), {"WEBFILE_SAVE_FIXTURE": scenario})
        try:
            status, data, _ = json_request(server.port, "GET", SAVE_DIAGNOSTIC)
            check(status == 200 and data is not None, f"save diagnostic: {scenario}")
            check(data["count"] == len(data["entries"]), "save count matches response")
            return data
        finally:
            server.stop()

    mixed = probe("mixed")
    check(mixed["scanned"] == 5 and mixed["count"] == 2 and mixed["complete"],
          "exclude unrelated records, zero application ID and unset UID")
    check(mixed["entries"][0] == {
        "applicationId": "0100000000000001", "saveDataId": "abcdef0000000000",
        "uid": ["fedcba9876543210", "0000000000000000"], "index": 0,
        "imageBytes": 8192,
    }, "preserve 64-bit identifiers and raw image size")
    check(mixed["entries"][1]["uid"] == ["0000000000000000", "0000000000000001"],
          "either UID word can identify the user")

    denied = probe("open-error")
    check(denied["openResult"] == "0x123402" and denied["readResult"] is None
          and not denied["complete"] and not denied["entries"],
          "failed open is not an empty successful enumeration")
    partial = probe("read-error")
    check(partial["openResult"] == "0x0" and partial["readResult"] == "0x567802"
          and not partial["complete"] and partial["count"] == 1,
          "report a failed read after a short nonempty batch")
    exact = probe("exact")
    check(exact["count"] == 64 and exact["complete"] and not exact["truncated"],
          "exactly 64 records fit")
    many = probe("many")
    check(many["count"] == many["scanned"] == 64 and many["truncated"]
          and not many["complete"], "bound save enumeration across batches")


def fetch_zip(port, path, volume="sd"):
    url = f"/api/archive?path={quote(path)}&volume={volume}"
    status, plan, _ = json_request(port, "GET", url + "&check=1")
    check(status == 200, f"archive check {volume}:{path}: {status} {plan}")
    status, headers, data = request(port, "GET", url)
    check(status == 200 and headers.get("Content-Type") == "application/zip",
          f"archive {volume}:{path}: {status} {data[:200]!r}")
    check(int(headers["Content-Length"]) == len(data) == plan["bytes"],
          f"announced ZIP size {volume}:{path}: {plan} {len(data)}")
    archive = zipfile.ZipFile(io.BytesIO(data))
    check(archive.testzip() is None, f"ZIP checksums {volume}:{path}")
    contents = {name: archive.read(name) for name in archive.namelist()}
    check(len(contents) == len(archive.namelist()), "no duplicate ZIP names")
    return contents, headers, archive


def run_archives(binary):
    root = Path(tempfile.mkdtemp(prefix="webfile-zip-"))
    try:
        (root / "music" / "live" / "empty").mkdir(parents=True)
        big = os.urandom(300 * 1024 + 7)
        (root / "music" / "big.bin").write_bytes(big)
        (root / "music" / "zero").write_bytes(b"")
        (root / "music" / "live" / "été 音.txt").write_bytes(b"live\n")
        os.utime(root / "music" / "big.bin", (1700000000, 1700000000))
        (root / "main").write_bytes(b"loader")
        (root / "Nintendo" / "Album").mkdir(parents=True)
        (root / "Nintendo" / "Album" / "photo.jpg").write_bytes(b"jpeg")
        (root / ".webfile-manager").mkdir()
        (root / ".webfile-manager" / "secret").write_bytes(b"server only")
        (root / "crowd").mkdir()

        server = Server(binary, root, free_port())
        try:
            port = server.port
            expected = {
                "music/": b"", "music/big.bin": big, "music/zero": b"",
                "music/live/": b"", "music/live/empty/": b"",
                "music/live/été 音.txt": b"live\n",
            }
            contents, headers, archive = fetch_zip(port, "/music")
            check(contents == expected, f"folder ZIP contents: {sorted(contents)}")
            check('filename="music.zip"' in headers["Content-Disposition"], "ZIP name")
            check(archive.getinfo("music/big.bin").date_time == (2023, 11, 14, 22, 13, 20),
                  "SD modification time in UTC")

            contents, headers, _ = fetch_zip(port, "/")
            check(contents == {**expected, "main": b"loader", "crowd/": b""},
                  f"SD root ZIP leaves out staging and Nintendo: {sorted(contents)}")
            check('filename="sd.zip"' in headers["Content-Disposition"], "root ZIP name")

            status, listing, _ = json_request(port, "GET", "/api/list?path=/")
            entries = {e["name"]: e for e in listing["entries"]}
            check(entries["music"]["canDownload"] is True
                  and entries["music"]["canView"] is False, "folder downloadable")
            check(entries["Nintendo"]["canDownload"] is False, "Nintendo folder not downloadable")

            for path, expected_status, code in (
                ("/Nintendo", 403, "download_forbidden"),
                ("/Nintendo/Album", 403, "download_forbidden"),
                ("/.webfile-manager", 404, "not_found"),
                ("/missing", 404, "not_found"),
                ("/main", 400, "not_directory"),
                ("/../x", 400, "invalid_path"),
            ):
                for extra in ("", "&check=1"):
                    status, payload, _ = json_request(
                        port, "GET", "/api/archive?path=" + quote(path) + extra)
                    check(status == expected_status and payload["error"]["code"] == code,
                          f"archive refusal {path}: {status} {payload}")

            # A download in progress owns the transfer buffer.
            with open(root / "slow.bin", "wb") as handle:
                handle.truncate(64 * 1024 * 1024)
            sock = socket.create_connection(("127.0.0.1", port), timeout=5)
            sock.sendall(b"GET /api/archive?path=/ HTTP/1.1\r\nHost: x\r\n\r\n")
            check(sock.recv(1024).startswith(b"HTTP/1.1 200"), "slow ZIP started")
            status, payload, _ = json_request(port, "GET", "/api/archive?path=/music")
            check(status == 503 and payload["error"]["code"] == "busy", "one transfer at a time")
            sock.close()

            # A file that shrinks mid-download cuts the response short.
            sock = socket.create_connection(("127.0.0.1", port), timeout=5)
            for _ in range(100):
                status, payload, _ = json_request(port, "GET", "/api/archive?path=/music&check=1")
                if status == 200:
                    break
                time.sleep(0.05)
            sock.sendall(b"GET /api/archive?path=/ HTTP/1.1\r\nHost: x\r\n\r\n")
            raw = sock.recv(1024)
            os.truncate(root / "slow.bin", 0)
            while chunk := sock.recv(65536):
                raw += chunk
            head, _, body = raw.partition(b"\r\n\r\n")
            announced = int(head.split(b"Content-Length: ")[1].split(b"\r\n")[0])
            check(len(body) < announced, f"shrunk file truncates the ZIP: {len(body)} {announced}")
            sock.close()
            (root / "slow.bin").unlink()

            for index in range(4096):
                (root / "crowd" / f"{index:04d}").touch()
            status, payload, _ = json_request(port, "GET", "/api/archive?path=/crowd&check=1")
            check(status == 413 and payload["error"]["code"] == "too_large",
                  f"entry limit: {status} {payload}")
            (root / "crowd" / "4095").unlink()
            contents, _, _ = fetch_zip(port, "/crowd")
            check(len(contents) == 4096, "largest folder downloads in full")
        finally:
            server.stop()
    finally:
        shutil.rmtree(root, ignore_errors=True)


def run(root, port, pid):
    status, data, _ = json_request(port, "GET", SAVE_DIAGNOSTIC)
    check(status == 200 and data == {
        "space": "User", "type": "Account", "rank": "Primary",
        "openResult": "0x0", "readResult": "0x0", "entries": [],
        "scanned": 0, "count": 0, "complete": True, "truncated": False,
    }, "empty Account save enumeration")
    status, _, _ = request(port, "POST", SAVE_DIAGNOSTIC)
    check(status == 405, "save diagnostic is GET only")

    # Health and static assets load without storage.
    status, health, data = json_request(port, "GET", "/api/health")
    check(status == 200, f"health status {status}")
    check(health["status"] == "ok", "health status field")
    check(health["fsInitResult"] == "0x0", f"fsInitResult {health}")
    check(health["netReady"] is True, "netReady")
    check(health["networkWatch"] == "off", "host has no NIFM monitor")
    check(health["networkRefreshes"] == 0, "no network change at startup")
    check(health["listener"] is True, "listener up")
    check(health["port"] == port, "health port")
    check(health["pid"] == pid, "health identifies the running manager")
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
    check(entries["main"]["canView"] is False, "loader image is not text")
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
    check(entries["hello.nso"]["canView"] is False, "nso view flag")
    check(entries["notes.txt"]["canView"] is True, "txt view flag")

    check(entries["game.nro"]["canView"] is False, "nro view flag")
    for name in ("settings.ini", "unknown.format", ".config", "empty"):
        check(entries[name]["canView"] is True, f"preview candidate: {name}")
        status, _, data = request(port, "GET", "/api/text?path=" + quote("/nso/" + name))
        check(status == 200 and data == (root / "nso" / name).read_bytes(), f"text preview: {name}")

    check(entries["README"]["canView"] is True, "extensionless view flag")
    status, _, data = request(port, "GET", "/api/text?path=" + quote("/nso/README"))
    check(status == 200 and data == b"SD notes\n", "extensionless preview")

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
    status, headers, data = request(port, "GET", "/api/text?path=/nso/split.utf8")
    check(status == 200 and data == b"x" * (256 * 1024 - 2)
          and headers.get("X-Preview-Truncated") == "true", "preview ends before split UTF-8 character")
    for body in (b"abc\x00def", b"\x7fELF", b"a" * 70000 + b"\x01", b"\xff", b"\xc0\xaf",
                 b"\xed\xa0\x80", b"\xf4\x90\x80\x80", b"incomplete\xe2\x82"):
        (root / "nso" / "not-text.txt").write_bytes(body)
        status, payload, _ = json_request(port, "GET", "/api/text?path=/nso/not-text.txt")
        check(status == 403 and payload["error"]["code"] == "not_text", f"binary refused: {body[-8:]!r}")
    status, _, data = request(port, "GET", "/api/download?path=/nso/not-text.txt")
    check(status == 200 and data == body, "download remains available after preview refusal")
    for path, expected in (
        ("/main", 403),
        ("/nso/game.nro", 403),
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


def run_save_titles(binary, root):
    listed, installed, unknown = "0100000000010000", SAVE_APP, "01000000000fffff"
    save_root = Path(tempfile.mkdtemp(prefix="webfile-titles-"))
    (save_root / "abcdef0000000001").mkdir()

    def titles(console_title):
        env = {"WEBFILE_SAVE_FIXTURE": "titles", "WEBFILE_SAVE_ROOT": str(save_root),
               "WEBFILE_CONSOLE_TITLE": console_title}
        server = Server(binary, root, free_port(), env)
        try:
            def listing(path):
                status, data, _ = json_request(
                    server.port, "GET", f"/api/list?volume=save&path={quote(path)}")
                check(status == 200, f"save titles {path}: {status} {data}")
                return data
            index = listing("/")
            check("title" not in index, "save root has no title")
            names = {e["name"]: e.get("title") for e in index["entries"]}
            check(set(names) == {listed, installed, unknown}, f"save titles keep IDs: {names}")
            for path in (f"/{installed}", f"/{installed}/{SAVE_UID_ONE}"):
                inside = listing(path)
                check(inside.get("title") == names[installed], f"title inside a game: {inside}")
                check(all("title" not in e for e in inside["entries"]), "only games have titles")
            return names
        finally:
            server.stop()

    try:
        names = titles(f'{installed}=Pok\u00e9mon "Test"')
        check(names == {listed: "Super Mario Odyssey", installed: 'Pok\u00e9mon "Test"', unknown: None},
              f"console and built-in titles: {names}")
        names = titles(f"{listed}=Console name")
        check(names[listed] == "Console name", f"console title comes first: {names}")
    finally:
        shutil.rmtree(save_root, ignore_errors=True)


def run_save_volume(binary, root):
    save_root = Path(tempfile.mkdtemp(prefix="webfile-save-"))
    try:
        nso_bytes = b"NSO0" + bytes(0x1fc)
        save_one = save_root / "abcdef0000000000"
        save_two = save_root / "abcdef0000000004"
        for folder in (save_one, save_two):
            folder.mkdir()
        (save_one / "data.bin").write_bytes(b"save-one")
        (save_one / "readme.txt").write_bytes(b"save one note\n")
        (save_one / "settings").write_bytes(b"music=on\n")
        (save_one / "options.ini").write_bytes(b"[audio]\nvolume=42\n")
        (save_one / "game.nso").write_bytes(nso_bytes)
        (save_one / "nested").mkdir()
        (save_one / "nested" / "inner.dat").write_bytes(b"inner")
        (save_two / "data.bin").write_bytes(b"save-two")
        path_one = f"/{SAVE_APP}/{SAVE_UID_ONE}"
        path_two = f"/{SAVE_APP}/{SAVE_UID_TWO}"
        unknown_profile = f"/{SAVE_APP}/{'f' * 32}"
        sd_same = root / SAVE_APP / SAVE_UID_ONE
        sd_same.mkdir(parents=True)
        (sd_same / "data.bin").write_bytes(b"sd-same-path")
        (sd_same / "readme.txt").write_bytes(b"sd same note\n")
        (sd_same / "sd-only.txt").write_bytes(b"sd only")

        def api(endpoint, path, volume="save", extra=""):
            query = f"path={quote(path)}" + (f"&volume={volume}" if volume else "") + extra
            return f"/api/{endpoint}?{query}"

        def expect(port, method, url, status, body=None, *, label):
            got, payload, _ = json_request(port, method, url, body)
            ok = not (200 <= got < 300) if status is None else got == status
            check(ok, f"{label}: {method} {url}: {got} {payload}")

        def expect_bytes(port, url, expected, label):
            status, _, data = request(port, "GET", url)
            check(status == 200 and data == expected, f"{label}: {status} {data!r}")

        def check_read_only(entry, label):
            check(entry["type"] == "dir" and entry["canDownload"] is True
                  and entry["canWrite"] is False and entry["canView"] is False,
                  f"{label}: {entry}")

        env = {"WEBFILE_SAVE_FIXTURE": "mixed", "WEBFILE_SAVE_ROOT": str(save_root)}
        server = Server(binary, root, free_port(), env)
        try:
            port = server.port

            def save_listing(path, expected, label, can_create=False, can_write=False):
                status, listing, _ = json_request(port, "GET", api("list", path))
                check(status == 200 and listing["volumeId"] == "save" and listing["path"] == path
                      and listing["canCreate"] is can_create and listing["canWrite"] is can_write
                      and sorted(e["name"] for e in listing["entries"]) == sorted(expected),
                      f"{label}: {status} {listing}")
                return {e["name"]: e for e in listing["entries"]}

            status, payload, _ = json_request(port, "GET", "/api/volumes")
            check(status == 200 and payload is not None, "save volumes status")
            volumes = {v["id"]: v for v in payload["volumes"]}
            sd, save = volumes["sd"], volumes["save"]
            read_only_ids = {"internal", "system", "content-sys", "content-user"}
            check(len(payload["volumes"]) == 6 and set(volumes) == {"sd", "save"} | read_only_ids,
                  f"volume ids: {payload['volumes']}")
            check(sd["label"] == "SD card" and sd["state"] == "ready" and sd["writable"]
                  and sd["totalBytes"] >= sd["freeBytes"], f"sd volume unchanged: {sd}")
            check(save == {"id": "save", "label": "Game saves", "state": "ready", "writable": True}, "save volume")
            # No read-only roots configured here: they list but report unavailable.
            for ro_id in read_only_ids:
                ro = volumes[ro_id]
                check(ro["writable"] is False and ro["state"] == "unavailable"
                      and "freeBytes" not in ro, f"{ro_id} volume unavailable: {ro}")
            check_read_only(save_listing("/", [SAVE_APP], "save root")[SAVE_APP], "save application read-only")
            profiles = save_listing(f"/{SAVE_APP}", [SAVE_UID_ONE, SAVE_UID_TWO], "save profiles")
            for name, entry in profiles.items():
                check_read_only(entry, f"save profile {name} read-only")
            entries = save_listing(path_one, {"data.bin", "readme.txt", "settings", "options.ini", "game.nso", "nested"},
                                   "save content", can_create=True)
            save_listing(path_two, {"data.bin"}, "second profile isolation", can_create=True)
            save_listing(path_one + "/nested", {"inner.dat"}, "save subfolder",
                         can_create=True, can_write=True)
            check(all(e["canWrite"] for e in entries.values()), "save content writable")
            for name, expected in (
                ("data.bin", {"type": "file", "size": len(b"save-one"), "canDownload": True, "canView": False}),
                ("readme.txt", {"canDownload": True, "canView": True}),
                ("settings", {"canDownload": True, "canView": True}),
                ("game.nso", {"canDownload": True, "canView": False}),
                ("nested", {"type": "dir", "canWrite": True, "canDownload": True, "canView": False}),
            ):
                check(all(entries[name].get(k) == v for k, v in expected.items()), f"save {name}: {entries[name]}")
            for path, expected in (
                (path_one + "/data.bin", b"save-one"), (path_two + "/data.bin", b"save-two"),
                (path_one + "/nested/inner.dat", b"inner"),
            ):
                expect_bytes(port, api("download", path), expected, f"save download {path}")
            status, headers, data = request(port, "GET", api("text", path_one + "/readme.txt"))
            check(status == 200 and data == b"save one note\n"
                  and headers.get("Content-Disposition") == "inline", f"save text preview: {status} {data!r}")
            expect_bytes(port, api("text", path_one + "/settings"), b"music=on\n", "extensionless save preview")
            expect_bytes(port, api("text", path_one + "/options.ini"), b"[audio]\nvolume=42\n", "save ini preview")
            (save_one / "options.ini").write_bytes(b"\x00\x01")
            expect(port, "GET", api("text", path_one + "/options.ini"), 403, label="binary save preview refused")
            expect_bytes(port, api("download", path_one + "/options.ini"), b"\x00\x01", "save reopened after refusal")
            expect(port, "GET", api("text", path_one + "/data.bin"), 403, label="save non-text preview refused")
            for endpoint, path, label in (
                ("download", path_one, "save folder download refused"),
                ("list", path_one + "/data.bin", "save file listing refused"),
            ):
                expect(port, "GET", api(endpoint, path), 400, label=label)
            for endpoint, path in (
                ("list", "/ffffffffffffffff"), ("list", unknown_profile),
                ("download", unknown_profile + "/data.bin"), ("text", unknown_profile + "/readme.txt"),
                ("list", path_one + "/missing"), ("download", path_one + "/missing.bin"),
                ("text", path_one + "/missing.txt"),
            ):
                expect(port, "GET", api(endpoint, path), None, label="save absence refused")
            for endpoint, suffix, expected in (
                ("download", "/data.bin", b"sd-same-path"), ("text", "/readme.txt", b"sd same note\n"),
            ):
                expect_bytes(port, api(endpoint, path_one + suffix, "sd"), expected, f"sd {endpoint}")
            status, listing, _ = json_request(port, "GET", api("list", path_one, "sd"))
            sd_names = {e["name"] for e in listing["entries"]}
            check(status == 200 and listing["volumeId"] == "sd"
                  and sd_names >= {"data.bin", "readme.txt", "sd-only.txt"}
                  and sd_names.isdisjoint({"nested", "game.nso"}), f"sd isolated: {listing}")
            for url, expected, label in (
                (api("download", path_one + "/data.bin", None), b"sd-same-path", "default volume is sd"),
                (api("text", "/nso/notes.txt", None), b"line one\nline two\n", "default sd text"),
                (api("download", "/nso/hello.nso", "sd"), b"hello-nso", "explicit sd volume"),
            ):
                expect_bytes(port, url, expected, label)

            # A paused download holds the save, but must not block SD browsing.
            with (save_two / "large.bin").open("wb") as stream:
                stream.truncate(32 * 1024 * 1024)
            with socket.create_connection(("127.0.0.1", port), timeout=5) as client:
                url = api("download", path_two + "/large.bin")
                client.sendall(f"GET {url} HTTP/1.1\r\nHost: localhost\r\n\r\n".encode())
                check(client.recv(256).startswith(b"HTTP/1.1 200"), "save transfer started")
                expect(port, "GET", api("list", path_two), 503, label="save transfer busy")
                expect(port, "GET", api("list", "/", "sd"), 200, label="SD still available")
            for _ in range(50):
                status, _, _ = request(port, "GET", api("list", path_two))
                if status != 503:
                    break
                time.sleep(0.02)
            check(status == 200, "save released after disconnect")

            invalid_bases = (
                ("GET", api("list", "/", None), None),
                ("GET", api("download", "/nso/hello.nso", None), None),
                ("GET", api("text", "/nso/notes.txt", None), None),
                ("POST", api("upload", "/invalid.bin", None), b"x"),
                ("POST", api("folder", path_one + "/newdir", None), None),
                ("POST", api("rename", path_one + "/data.bin", None) + "&name=" + quote("renamed.bin"), None),
                ("POST", api("move", path_one + "/data.bin", None) + "&destination=" + quote("/"), None),
                ("DELETE", api("file", path_one + "/data.bin", None), None),
            )
            for query in ("&volume=", "&volume=bogus", "&volume=sd&volume=save", "&volume=save&volume=sd", "&%76olume=save"):
                for method, base_url, body in invalid_bases:
                    expect(port, method, base_url + query, 400, body, label=f"invalid volume {query!r}")
            # Writes use the same request shapes as SD, without touching the SD copy.
            container_ops = (
                ("POST", api("upload", path_one, extra="&overwrite=1"), b"x"),
                ("POST", api("folder", f"/{SAVE_APP}/newprofile"), None),
                ("POST", api("rename", path_one) + "&name=" + quote("moved"), None),
                ("POST", api("move", path_one) + "&destination=" + quote("/"), None),
                ("DELETE", api("file", path_one), None),
                ("POST", api("upload", path_one + "/.webfile-manager.upload"), b"x"),
            )
            for method, url, body in container_ops:
                expect(port, method, url, 403, body, label="save container edit refused")
            status, created, _ = json_request(port, "POST", api("upload", path_one + "/new.bin"), b"new")
            check(status == 201 and created["size"] == 3 and created["replaced"] is False,
                  f"save upload created: {status} {created}")
            check((save_one / "new.bin").read_bytes() == b"new", "save upload written")
            expect_bytes(port, api("download", path_one + "/new.bin"), b"new", "save upload readback")
            expect(port, "POST", api("upload", path_one + "/new.bin"), 409, b"other",
                   label="save upload collision")
            check((save_one / "new.bin").read_bytes() == b"new", "collision left file unchanged")
            status, replaced, _ = json_request(
                port, "POST", api("upload", path_one + "/new.bin", extra="&overwrite=1"), b"replaced")
            check(status == 200 and replaced["size"] == 8 and replaced["replaced"] is True,
                  f"save overwrite replaced: {status} {replaced}")
            check((save_one / "new.bin").read_bytes() == b"replaced", "save overwrite content")
            expect(port, "POST", api("upload", path_one + "/missing/new.bin"), 404, b"x",
                   label="save upload missing parent")

            status, folder, _ = json_request(port, "POST", api("folder", path_one + "/newdir"), None)
            check(status == 201 and folder["path"] == path_one + "/newdir", f"save folder created: {status} {folder}")
            check((save_one / "newdir").is_dir(), "save folder exists on fixture")
            expect(port, "POST", api("folder", path_one + "/newdir"), 409, None,
                   label="save folder collision")
            status, _, data = request(
                port, "POST", api("upload", path_one + "/newdir/item.txt"), body=b"item")
            check(status == 201 and data and True, "save upload inside new folder")
            status, moved, _ = json_request(
                port, "POST", api("move", path_one + "/newdir/item.txt")
                + "&destination=" + quote(path_one), None)
            check(status == 200 and moved["path"] == path_one + "/item.txt", f"save move: {status} {moved}")
            status, renamed, _ = json_request(
                port, "POST", api("rename", path_one + "/item.txt") + "&name=" + quote("renamed.txt"), None)
            check(status == 200 and renamed["path"] == path_one + "/renamed.txt", f"save rename: {status} {renamed}")
            expect_bytes(port, api("text", path_one + "/renamed.txt"), b"item", "save renamed text")
            expect(port, "POST", api("move", path_one + "/new.bin") + "&destination=" + quote(path_two),
                   409, None, label="save cross-container move refused")
            check((save_one / "new.bin").read_bytes() == b"replaced" and
                  (save_two / "data.bin").read_bytes() == b"save-two",
                  "cross-container move changed nothing")
            status, deleted, _ = json_request(port, "DELETE", api("file", path_one + "/newdir"), None)
            check(status == 200 and deleted["deleted"] == path_one + "/newdir", f"save folder delete: {status} {deleted}")
            check(not (save_one / "newdir").exists(), "save folder removed")
            status, deleted, _ = json_request(port, "DELETE", api("file", path_one + "/renamed.txt"), None)
            check(status == 200 and not (save_one / "renamed.txt").exists(), "save file removed")
            check((save_one / "data.bin").read_bytes() == b"save-one", "untouched save file preserved")
            check((save_one / "game.nso").read_bytes() == nso_bytes, "save NSO unchanged")

            # An interrupted upload must leave the previous file and no temp entry.
            status, _, _ = request(port, "POST", api("upload", path_one + "/interrupt.bin"), body=b"original")
            check(status == 201, "save interrupt fixture created")
            with socket.create_connection(("127.0.0.1", port), timeout=5) as client:
                url = api("upload", path_one + "/interrupt.bin", extra="&overwrite=1")
                client.sendall((f"POST {url} HTTP/1.1\r\nHost: localhost\r\n"
                                f"Content-Length: 100\r\nConnection: close\r\n\r\npartial").encode())
                time.sleep(0.05)
            for _ in range(50):
                status, listing, _ = json_request(port, "GET", api("list", path_one))
                if status == 200:
                    break
                time.sleep(0.02)
            check(status == 200, "save released after interrupted upload")
            check((save_one / "interrupt.bin").read_bytes() == b"original",
                  "interrupted upload preserved previous file")
            check("interrupt.bin" in {e["name"] for e in listing["entries"]}
                  and not any(e["name"].startswith(".webfile-manager") for e in listing["entries"]),
                  "interrupted upload left no temp entry")

            status, _, _ = request(port, "POST", api("upload", path_one + "/x.bin"), body=b"\x00" * 256)
            check(status == 201, "save upload after interruption")
            expect_bytes(port, api("download", path_one + "/x.bin"), b"\x00" * 256,
                         "save binary upload readback")
            check((save_one / "data.bin").read_bytes() == b"save-one", "save data unchanged by failed ops")
            check((sd_same / "data.bin").read_bytes() == b"sd-same-path", "sd same path unchanged")
            check(not any((sd_same / n).exists() for n in ("newdir", "renamed.bin"))
                  and not (root / "data.bin").exists() and not (root / "invalid.bin").exists(),
                  "save mutations did not fall back to sd")
        finally:
            server.stop()

        for scenario in ("open-error", "read-error"):
            error_server = Server(binary, root, free_port(), {
                "WEBFILE_SAVE_FIXTURE": scenario, "WEBFILE_SAVE_ROOT": str(save_root)})
            try:
                for path in ("/", f"/{SAVE_APP}", path_one):
                    expect(error_server.port, "GET", api("list", path), 500,
                           label=f"save failure ({scenario}, {path})")
            finally:
                error_server.stop()
        missing_server = Server(binary, root, free_port(), {
            "WEBFILE_SAVE_FIXTURE": "mixed", "WEBFILE_SAVE_ROOT": ""})
        try:
            for endpoint, path in (
                ("list", path_one), ("download", path_one + "/data.bin"), ("text", path_one + "/readme.txt"),
            ):
                expect(missing_server.port, "GET", api(endpoint, path), 403, label="save mount refused")
        finally:
            missing_server.stop()
    finally:
        shutil.rmtree(save_root, ignore_errors=True)


def run_other_saves(binary, root):
    # One application exposing an Account save (read-write) plus the read-only
    # per-application types: BCAT, Device and Cache. The fixture keys each by
    # the saveDataId the "types" scenario assigns.
    save_root = Path(tempfile.mkdtemp(prefix="webfile-othersave-"))
    try:
        account = save_root / "abcdef0000000000"
        bcat = save_root / "abcdef0000000001"
        device = save_root / "abcdef0000000002"
        cache = save_root / "abcdef0000000003"
        for folder in (account, bcat, device, cache):
            folder.mkdir()
        (account / "readme.txt").write_bytes(b"account note\n")
        (bcat / "delivery.bin").write_bytes(b"bcat-data")
        (device / "device.sav").write_bytes(b"device-data")
        (cache / "cache.dat").write_bytes(b"cache-data")

        def api(endpoint, path, extra=""):
            return f"/api/{endpoint}?path={quote(path)}&volume=save{extra}"

        env = {"WEBFILE_SAVE_FIXTURE": "types", "WEBFILE_SAVE_ROOT": str(save_root)}
        server = Server(binary, root, free_port(), env)
        try:
            port = server.port

            # The application lists once even though it has four save containers.
            status, listing, _ = json_request(port, "GET", api("list", "/"))
            check(status == 200 and [e["name"] for e in listing["entries"]] == [SAVE_APP],
                  f"other-saves app index: {status} {listing}")

            status, listing, _ = json_request(port, "GET", api("list", f"/{SAVE_APP}"))
            names = sorted(e["name"] for e in listing["entries"])
            check(status == 200 and names == sorted([SAVE_UID_ONE, "bcat", "device", "cache-0"]),
                  f"other-saves containers: {status} {names}")

            # Downloading from the top walks every container of every game.
            contents, _, _ = fetch_zip(port, "/", "save")
            check(contents[f"{SAVE_APP}/bcat/delivery.bin"] == b"bcat-data"
                  and contents[f"{SAVE_APP}/cache-0/cache.dat"] == b"cache-data"
                  and f"{SAVE_APP}/{SAVE_UID_ONE}/" in contents,
                  f"save root ZIP: {sorted(contents)}")

            # The Account container stays read-write; the others are read-only.
            status, acc, _ = json_request(port, "GET", api("list", f"/{SAVE_APP}/{SAVE_UID_ONE}"))
            check(status == 200 and acc["canCreate"] is True,
                  f"account container writable: {acc}")

            for container, filename, payload in (
                ("bcat", "delivery.bin", b"bcat-data"),
                ("device", "device.sav", b"device-data"),
                ("cache-0", "cache.dat", b"cache-data"),
            ):
                base = f"/{SAVE_APP}/{container}"
                status, body, _ = json_request(port, "GET", api("list", base))
                entry = {e["name"]: e for e in body["entries"]}.get(filename)
                check(status == 200 and body["canCreate"] is False and body["canWrite"] is False
                      and entry and entry["canWrite"] is False and entry["canDownload"] is True,
                      f"{container} read-only listing: {status} {body}")
                got, _, data = request(port, "GET", api("download", f"{base}/{filename}"))
                check(got == 200 and data == payload, f"{container} download: {got} {data!r}")
                contents, headers, _ = fetch_zip(port, base, "save")
                stem = f"{SAVE_APP}-{container}"
                check(contents[f"{stem}/{filename}"] == payload,
                      f"{container} ZIP: {sorted(contents)}")
                check(f'filename="{stem}.zip"' in headers["Content-Disposition"],
                      f"{container} ZIP keeps the game ID")

                # Every write to a read-only container is refused.
                for method, endpoint, extra, reqbody in (
                    ("POST", "upload", "", b"x"),
                    ("POST", "folder", "", None),
                    ("DELETE", "file", "", None),
                    ("POST", "rename", f"&to={quote(base + '/renamed')}", None),
                ):
                    code, payload_json, _ = json_request(
                        port, method, api(endpoint, f"{base}/{filename}", extra), reqbody)
                    check(code == 403, f"{container} {endpoint} refused: {code} {payload_json}")
        finally:
            server.stop()
    finally:
        shutil.rmtree(save_root, ignore_errors=True)


def run_internal_volume(binary, root):
    internal_root = Path(tempfile.mkdtemp(prefix="webfile-internal-"))
    try:
        # Mimic the USER partition layout the console exposes read-only.
        (internal_root / "Contents" / "registered").mkdir(parents=True)
        (internal_root / "Contents" / "registered" / "0.nca").write_bytes(b"\x00raw-nca")
        (internal_root / "save").mkdir()
        (internal_root / "save" / "8000000000000000").write_bytes(b"\x01raw-save")
        (internal_root / "saveMeta").mkdir()
        (internal_root / "PRF2SAFE.RCV").write_bytes(b"recovery")
        (internal_root / "boot.bin").write_bytes(b"\x02\x03raw")
        (internal_root / "readme.txt").write_bytes(b"user note\n")
        # A directory named like an SD-hidden path proves no SD hiding applies.
        (internal_root / "Nintendo").mkdir()
        (internal_root / "Nintendo" / "inside.bin").write_bytes(b"still visible")

        def api(endpoint, path, extra=""):
            return f"/api/{endpoint}?path={quote(path)}&volume=internal{extra}"

        env = {"WEBFILE_INTERNAL_ROOT": str(internal_root)}
        server = Server(binary, root, free_port(), env)
        try:
            port = server.port

            status, payload, _ = json_request(port, "GET", "/api/volumes")
            internal = {v["id"]: v for v in payload["volumes"]}["internal"]
            check(status == 200 and internal["state"] == "ready"
                  and internal["writable"] is False
                  and internal["totalBytes"] >= internal["freeBytes"] > 0,
                  f"internal volume ready with capacity: {internal}")

            status, listing, _ = json_request(port, "GET", api("list", "/"))
            names = {e["name"]: e for e in listing["entries"]}
            check(status == 200 and listing["volumeId"] == "internal"
                  and listing["canCreate"] is False and listing["canWrite"] is False,
                  f"internal root read-only: {status} {listing}")
            check(set(names) == {"Contents", "save", "saveMeta", "PRF2SAFE.RCV",
                                 "boot.bin", "readme.txt", "Nintendo"},
                  f"internal root lists the whole tree: {sorted(names)}")
            for name, entry in names.items():
                check(entry["canWrite"] is False and entry["canDownload"] is True,
                      f"internal entry {name} read-only: {entry}")
            check(names["readme.txt"]["canView"] is True, "internal text preview offered")
            check(names["boot.bin"]["canView"] is False, "internal binary not previewable")

            # The whole tree is reachable, including a dir named like SD-hidden data.
            status, nested, _ = json_request(port, "GET", api("list", "/Nintendo"))
            check(status == 200 and [e["name"] for e in nested["entries"]] == ["inside.bin"],
                  f"internal exposes Nintendo children: {status} {nested}")

            status, _, data = request(port, "GET", api("download", "/Contents/registered/0.nca"))
            check(status == 200 and data == b"\x00raw-nca", f"internal download raw bytes: {status}")
            status, _, data = request(port, "GET", api("text", "/readme.txt"))
            check(status == 200 and data == b"user note\n", f"internal text preview: {status}")

            contents, headers, _ = fetch_zip(port, "/", "internal")
            check(contents["Contents/registered/0.nca"] == b"\x00raw-nca"
                  and contents["Nintendo/inside.bin"] == b"still visible"
                  and contents["saveMeta/"] == b"",
                  f"internal ZIP keeps the whole tree: {sorted(contents)}")
            check('filename="internal.zip"' in headers["Content-Disposition"],
                  "internal ZIP name")

            # Every mutating path is refused at the volume boundary.
            for method, endpoint, body in (
                ("POST", "upload", b"x"), ("POST", "folder", None),
                ("POST", "rename", None), ("POST", "move", None),
                ("DELETE", "file", None),
            ):
                got, payload, _ = json_request(port, method, api(endpoint, "/readme.txt"), body)
                check(got == 403 and payload and payload["error"]["code"] == "read_only",
                      f"internal {endpoint} refused: {got} {payload}")
        finally:
            server.stop()
    finally:
        shutil.rmtree(internal_root, ignore_errors=True)


def run_readonly_extras(binary, root):
    # The System (BIS 31) and the two content-storage volumes share the internal
    # volume's read-only code path; check each is listed, read-only and refuses
    # writes. Fixture layout mirrors what the console exposes.
    roots = {
        "system": (Path(tempfile.mkdtemp(prefix="webfile-system-")), "WEBFILE_SYSTEM_ROOT"),
        "content-sys": (Path(tempfile.mkdtemp(prefix="webfile-csys-")), "WEBFILE_CONTENT_SYS_ROOT"),
        "content-user": (Path(tempfile.mkdtemp(prefix="webfile-cuser-")), "WEBFILE_CONTENT_USER_ROOT"),
    }
    try:
        (roots["system"][0] / "Contents").mkdir()
        (roots["system"][0] / "Contents" / "ticket.bin").write_bytes(b"\x00system-raw")
        (roots["content-sys"][0] / "registered").mkdir()
        (roots["content-sys"][0] / "registered" / "a.nca").write_bytes(b"\x00csys-nca")
        (roots["content-user"][0] / "registered").mkdir()
        (roots["content-user"][0] / "registered" / "b.nca").write_bytes(b"\x00cuser-nca")

        env = {var: str(path) for path, var in roots.values()}
        server = Server(binary, root, free_port(), env)
        try:
            port = server.port
            status, payload, _ = json_request(port, "GET", "/api/volumes")
            vols = {v["id"]: v for v in payload["volumes"]}
            fixtures = {
                "system": ("/Contents/ticket.bin", b"\x00system-raw", "Contents"),
                "content-sys": ("/registered/a.nca", b"\x00csys-nca", "registered"),
                "content-user": ("/registered/b.nca", b"\x00cuser-nca", "registered"),
            }
            for vol_id, (file_path, payload_bytes, top) in fixtures.items():
                def api(endpoint, path, extra=""):
                    return f"/api/{endpoint}?path={quote(path)}&volume={vol_id}{extra}"

                check(vols[vol_id]["state"] == "ready" and vols[vol_id]["writable"] is False,
                      f"{vol_id} ready read-only: {vols[vol_id]}")
                st, listing, _ = json_request(port, "GET", api("list", "/"))
                check(st == 200 and listing["volumeId"] == vol_id
                      and listing["canCreate"] is False
                      and top in {e["name"] for e in listing["entries"]},
                      f"{vol_id} root listing: {st} {listing}")
                got, _, data = request(port, "GET", api("download", file_path))
                check(got == 200 and data == payload_bytes, f"{vol_id} download: {got} {data!r}")
                for method, endpoint, body in (
                    ("POST", "upload", b"x"), ("POST", "folder", None),
                    ("DELETE", "file", None),
                ):
                    code, perr, _ = json_request(port, method, api(endpoint, file_path), body)
                    check(code == 403 and perr["error"]["code"] == "read_only",
                          f"{vol_id} {endpoint} refused: {code} {perr}")
        finally:
            server.stop()
    finally:
        for path, _ in roots.values():
            shutil.rmtree(path, ignore_errors=True)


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
        (root / "nso" / "README").write_bytes(b"SD notes\n")
        (root / "nso" / "game.nro").write_bytes(b"not a text candidate")
        (root / "nso" / "settings.ini").write_bytes("[langue]\r\nnom=Français\r\n".encode())
        (root / "nso" / "unknown.format").write_bytes("\ufeff音楽\t🎵\n".encode())
        (root / "nso" / ".config").write_bytes(b"a=1\n")
        (root / "nso" / "empty").write_bytes(b"")
        (root / "nso" / "split.utf8").write_bytes(b"x" * (256 * 1024 - 2) + "€".encode())
        (root / "nso" / "big.txt").write_bytes(b"0123456789abcdef" * 20000)
        (root / "nso" / "server.Log").write_bytes(b"[INFO] Ready\n")
        (root / "main").write_bytes(b"loader")
        (root / "main.npdm").write_bytes(b"npdm")
        (root / "Nintendo" / "Contents").mkdir(parents=True)
        (root / "Nintendo" / "save").mkdir(parents=True)
        (root / "Nintendo" / "Contents" / "secret.bin").write_bytes(b"secret")
        (root / "Nintendo" / "Album").mkdir(parents=True)
        (root / "Nintendo" / "Album" / "photo.jpg").write_bytes(b"jpeg")
        (root / ".webfile-manager").mkdir()
        (root / ".webfile-manager" / "existing.txt").write_bytes(b"server only")

        run_save_diagnostic(binary, root)
        run_archives(binary)
        port = free_port()
        server = Server(binary, root, port)
        try:
            run(root, port, server.process.pid)
        finally:
            server.stop()
        run_save_titles(binary, root)
        run_save_volume(binary, root)
        run_other_saves(binary, root)
        run_internal_volume(binary, root)
        run_readonly_extras(binary, root)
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
