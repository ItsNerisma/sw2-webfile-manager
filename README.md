# sw2-webfile-manager

Manage console files from a browser: an HTTP server on the console serves a
small static page on port 7777 where you can browse folders and push/pull files
on the SD card, in the spirit of the PS5 webfile manager.

## Status

Implemented as an SD-card-only MVP for development and debugging:

- embedded web interface served entirely by the NSO (no Internet access needed)
- SD card capacity, directory listing, single-file download
- file upload in 64 KiB chunks with 64 MiB kept free, staged before replacement
  and an interrupted upload leaves the previous file intact
- new folder, rename, move and delete. Select multiple writable files or folders with the checkboxes, or hold Shift to select a range. Deleting a folder removes its contents after confirmation.
- `.txt` files open in a browser preview limited to the first 256 KiB; the rest stays available through Download.
- clicking a readable `.nso` file opens a launch confirmation, then streams the image to CivSwitchNativeLoader on the console's loopback port 6767.
- `/api/health` for startup diagnostics when stdout is not visible
- child SM handshake expected by CivSwitchNativeLoader; the loader answers `pid=...` and the result is reported as `smProxy`/`smStage`/`smResult`

Not implemented yet: multi-file ZIP downloads, resumable uploads, the read-only
internal `USER` volume, the virtual game-saves volume, and the dedicated Album
view. Only one upload or download runs at a time; browsing and small API
requests remain responsive during a transfer.

Host tests cover path policy, HTTP parsing and the full request flow. **No
console run has been performed yet**: startup under CivSwitchNativeLoader,
`bsd:s` socket access, SD permissions and the 2 MiB heap budget still need to
be checked on hardware. A successful build does not prove launch or visible
output.

## Safety rules enforced by the server

- `sd:/main` and `sd:/main.npdm` are visible and readable but never writable,
  whether they exist or not (case-insensitive, trailing dot or space aliases
  rejected).
- `sd:/Nintendo/` is read-only; only `Nintendo/Album` is listed. Other children
  (`Contents`, `save`, …) are hidden and refused, and Album files cannot be
  downloaded in this build.
- `.webfile-manager/` is the opaque staging directory: hidden and refused for
  every client operation.
- Paths reject `.`/`..`, empty components, backslashes, control characters and
  trailing dots or spaces. There is no authentication: run this only on a
  trusted LAN.

## Prerequisites

- devkitPro with devkitA64
- libounce (installed under `$DEVKITPRO/libounce`)
- elf2nso and bin2s (installed under `$DEVKITPRO/tools/bin`)
- `cc` and `python3` for the host tests

## Build

```
make
```

Output: `build/homebrew.nso` (first four bytes `NSO0`).

```
make check      # C syntax check of the NSO sources
make test       # host unit and integration tests (Python 3 required)
make clean      # removes build/
```

## HTTP API

| Method and path | Purpose |
|---|---|
| `GET /` | Embedded explorer page |
| `GET /api/health` | Startup results, listener state, requests, uptime |
| `GET /api/volumes` | SD card state and free/total capacity |
| `GET /api/list?path=/dir` | Directory listing with per-entry capabilities |
| `GET /api/download?path=/file` | Download one file |
| `GET /api/text?path=/file.txt` | Preview a readable `.txt` file inline (first 256 KiB) |
| `POST /api/upload?path=/file&overwrite=0\|1` | Upload raw body (`Content-Length` required) |
| `POST /api/folder?path=/dir` | Create one folder |
| `POST /api/rename?path=/old&name=new` | Rename within the same folder |
| `POST /api/move?path=/old/file&destination=/new` | Move a file or folder to an existing SD directory without replacing anything |
| `DELETE /api/file?path=/entry` | Delete a file or a folder tree |
| `POST /api/launch?path=/file.nso` | Send a readable `.nso` to the console loader on port 6767 |

The browser sends one request per selected entry. A failed move or deletion does not undo earlier successes. The browser lists failed entries and their errors.

Errors use `{"error":{"code":"...","message":"...","result":"0x..."}}`; the
`result` field is present when the console filesystem returned a raw code.

## Running on console

Build, then launch `build/homebrew.nso` through
[CivSwitchNativeLoader](https://github.com/ItsNerisma/CivSwitchNativeLoader) on
a trusted LAN. Open `http://<console-ip>:7777` from a phone or computer; start
with `/api/health` if the page does not load. When a previous loader child still
holds 7777, the server tries the next three ports (up to 7780) and reports the
chosen port in `/api/health`; a reboot reclaims 7777.

The loader launches detached NSOs under a real title's NPDM, so filesystem and
network permissions depend on that donor title. The server starts its HTTP
listener even when the SD card cannot be opened and reports the failing result
code in `/api/health` and `/api/volumes`.

Launching an NSO sends its raw image to CivSwitchNativeLoader over loopback
`127.0.0.1:6767`; the browser never speaks that protocol directly. The loader
replaces `sd:/main` and starts the NSO under the donor NPDM, so the image must
answer the loader's child SM handshake. A loader busy or failure reply is
reported in the launch dialog.

## License

GPL-2.0-only
