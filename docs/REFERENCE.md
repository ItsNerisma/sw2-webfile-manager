# sw2-webfile-manager: reference

Detailed behavior, HTTP API and update procedure. Start with the
[README](../README.md) for an overview.

Manage console files from a browser: an HTTP server on the console serves a
small static page on port 7777 where you can browse folders and push/pull files
on the SD card and edit files inside game saves, in the spirit of the PS5
webfile manager.

## Status

The home page lists mounted volumes as a regular directory listing. Open `sd:/` to manage SD files, `save:/` to browse and edit game saves, or one of the **read-only** console volumes to browse and download raw data. Select **Volumes** or go up from a volume root to switch locations. Existing SD bookmarks still work.

The read-only volumes are `internal:/` (the USER partition, `FsBisPartitionId_User`), `system:/` (the System partition, `FsBisPartitionId_System`), `content-sys:/` (`OpenContentStorageFileSystem(System)`) and `content-user:/` (`OpenContentStorageFileSystem(User)`). On all of them, browse, preview, download and the free/total capacity work, while every write — upload, folder creation, rename, move, delete and copy into them — is refused at the volume boundary, and NSO launch is never offered. These partitions hold raw or encrypted containers (`Contents`/`registered` NCA data, raw save images, NAX1 `Album`, system data), so a download is a byte-for-byte copy, useful for a dump or backup rather than direct reading. Reading them is a measured-safe, read-only operation that writes nothing to NAND; the only caveat is that this exposes system data over the same unauthenticated LAN HTTP as the rest. To edit a game save, use `save:/`, which mounts the save through the save filesystem; never write raw bytes into `internal:/save`. None of the read-only volumes is ever a copy destination.

Under `save:/`, choose a game by application ID, then a container. A game's Account saves appear as a profile per user ID (32-hex) and are read-write. The same game may also list `bcat`, `device` and `cache-<index>` containers — its BCAT, Device and Cache saves — which are **read-only**: browse, preview and download work, but upload, folder creation, rename and delete are refused, because only a 32-hex Account profile is writable. Close the game first. Each operation mounts the save only for the request. Listing, preview and download use a read-only mount. In an Account profile, upload, folder creation, rename, move within the same save, and delete use a read-write mount and call `fsFsCommit` before reporting success. The application and container folders cannot themselves be renamed or deleted; inside a writable profile, files, folders and a folder's own name can be changed. NSO launch is never available from a save. A game may be unable to use that save until an operation ends. Save operations time out after five minutes, or after 30 seconds without progress.

- embedded web interface served entirely by the NSO (no Internet access needed)
- SD card capacity, directory listing, single-file download
- Drop files or folders onto the page to send them to the current folder, or select **Upload** to choose files. A dropped folder keeps its subfolders and merges into an existing folder of the same name. The browser asks before replacing existing files.
- Copy the path of the current folder, or of any listed file or folder, such as `sd:/switch/app.nro`.
- SD file upload in 64 KiB chunks with 64 MiB kept free, staged before replacement
  and an interrupted upload leaves the previous file intact
- save file upload in 64 KiB chunks directly into a temporary entry inside the save, then swap and commit; an interrupted upload leaves the previous file intact and removes its temporary entry
- new folder, rename, move and delete. Select multiple writable files or folders with the checkboxes, or hold Shift to select a range. Deleting a folder removes its contents after confirmation.
- Click a UTF-8 text file to preview up to 256 KiB, including `.ini` files, unfamiliar extensions and files without an extension. Known binaries such as `.bin` and `.nro` open their details instead. Download always returns the full file.
- clicking a readable `.nso` file opens a launch confirmation, then streams the image to CivSwitchNativeLoader on the console's loopback port 6767.
- `/api/health` for startup diagnostics when stdout is not visible
- kaiHEN supplies the SM proxy and FS root. `smStage` and `smResult` are zero because only the legacy build performs the loader handshake. Plugin readiness does not imply a working network; check `/api/health` separately.

Not implemented yet: multi-file ZIP downloads, resumable uploads, and the
dedicated Album view. The read-only internal `USER` volume is implemented and
host-tested; its behavior on console is still pending qualification (gate G9 in
`DESIGN.md`). Only one transfer runs at a time; browsing SD and small API
requests remain responsive during a transfer.
Save writes have been checked on the host backend only; their first console
check should use a disposable save.

Host tests cover path policy, HTTP parsing and the full request flow. On
console, the manager has been verified through CivSwitchNativeLoader: the SM
handshake succeeds, HTTP serves on 7777, and SD listing, download and
overwrite upload work. A successful build alone does not prove launch or
visible output.

## Safety rules enforced by the server

- `sd:/kaihen/` is read-only. Plugins cannot be launched through the loader from this directory.
- `sd:/main` and `sd:/main.npdm` are visible and readable but never writable,
  whether they exist or not (case-insensitive, trailing dot or space aliases
  rejected).
- `sd:/Nintendo/` is read-only; only `Nintendo/Album` is listed. Other children
  (`Contents`, `save`, …) are hidden and refused, and Album files cannot be
  downloaded in this build.
- `.webfile-manager/` is the SD staging directory: hidden and refused for
  every client operation. Save uploads use reserved temporary names inside the
  selected save instead.
- In `save:/`, the virtual application and profile directories are read-only.
  File and folder changes are allowed only below `/<applicationId>/<profileId>`.
  Moving between two different saves is refused. Each write is committed with
  `fsFsCommit`; a failed commit is reported as an error.
- An upload to `save:/` streams directly into the save with no SD copy. If the
destination exists, the previous file is moved aside, the temporary file is
  installed, then the replacement is committed. A leftover backup from an
  interrupted replacement blocks new uploads to that save until inspected.
- Anyone who can reach the server can download readable save files and see profile identifiers. Use a private, trusted network.
- Paths reject `.`/`..`, empty components, backslashes, control characters and
  trailing dots or spaces. There is no authentication: run this only on a
  trusted LAN.

## Prerequisites

- devkitPro with devkitA64, plus Git to fetch the official kaiHEN `main` branch
- libounce (installed under `$DEVKITPRO/libounce`)
- elf2nso and bin2s (installed under `$DEVKITPRO/tools/bin`)
- a `sw2-log-lib` checkout next to this one, or its path in `make SW2LOG=<path>`
- `cc` and `python3` for the host tests

## Build

```
make
```

Output: `build/kaihen/plugins/sw2-webfile-manager/sw2-webfile-manager.nso` (`NSO0`). See the [installation steps](../README.md#quick-start).

The first `make` or `make check` clones `ouncebrew/kaihen` into `build/deps/kaihen-main` and records the commit in `build/deps/kaihen.rev`. The plugin uses the headers and runtime from that checkout, not the installed portlib. `make update-kaihen` advances to `main` and rebuilds. After `make clean`, the next plugin build fetches `main` again. Host tests do not need Git or network access.

```
make legacy     # build/homebrew.nso for CivSwitchNativeLoader only
make check      # C syntax check of the NSO sources
make test       # host unit and integration tests (Python 3 required)
make clean      # removes build/
```

## Optional HOME Menu launcher

Run `make launcher` to build `build/sw2-webfile-manager.nro` with the
**WebFile Manager** title and [launcher icon](../launcher/icon.jpg). This target also needs
`elf2nro` and `nacptool` from `$DEVKITPRO/tools/bin`.

With the server NSO already running on port 7777, place the NRO in
`/switch/webfile/` on the SD card. Once `sw2-home-tiles` registers the title,
opening it starts the system Web Applet directly on `http://0.0.0.0:7777/`.
No menu or button press is needed; closing the applet returns to the HOME Menu.

The launcher uses `0.0.0.0` because the Switch 2 Web Applet refuses
`localhost`, `127.0.0.1` and the console's own LAN address. The manager listens
on all interfaces, so the request still reaches port 7777. The launcher sets
the Web Applet whitelist for that URL. It does not start the server or try
fallback ports (7778–7780), so start kaiHEN first.

Each launch appends the URL and result codes to
`sdmc:/switch/webfile/launcher.log`. If the applet cannot be created or
started, the launcher shows the result codes and waits for **B**.

## HTTP API

| Method and path | Purpose |
|---|---|
| `GET /` | Embedded explorer page |
| `GET /api/health` | Manager PID (`0` if unavailable), startup results, listener state, requests, uptime |
| `GET /api/volumes` | Storage locations and SD capacity. Individual save access is checked on demand. |
| `GET /api/saves/diagnostic` | Enumerate primary Account save metadata in the User space. No save files are opened or changed. |
| `GET /api/list?volume=sd\|save&path=/dir` | Directory listing with per-entry capabilities |
| `GET /api/download?volume=sd\|save&path=/file` | Download one file |
| `GET /api/text?volume=sd\|save&path=/file.txt` | Preview UTF-8 text inline (up to 256 KiB) |
| `POST /api/upload?volume=sd\|save&path=/file&overwrite=0\|1` | Upload raw body (`Content-Length` required) |
| `POST /api/folder?volume=sd\|save&path=/dir` | Create one folder |
| `POST /api/rename?volume=sd\|save&path=/old&name=new` | Rename within the same folder |
| `POST /api/move?volume=sd\|save&path=/old/file&destination=/new` | Move a file or folder to an existing directory in the same volume without replacing anything |
| `DELETE /api/file?volume=sd\|save&path=/entry` | Delete a file or a folder tree |
| `POST /api/launch?volume=sd&path=/file.nso` | Send a readable SD `.nso` to the console loader on port 6767 |

File operations and reads accept `volume=sd` (the default when omitted) or `volume=save`. Start with `GET /api/list?volume=save&path=/` and use the exact names returned at each level. The first two levels are virtual: 16 lowercase hex digits for the application ID, then 32 for the two profile UID words in SDK order. The server checks the current primary Account saves in User space before each open. It refuses ambiguous matches and will not open a save if enumeration exceeds 512 records. Save writes follow the same rules as SD writes, except that a move must stay inside the same save and `launch` is refused. The reserved names `.webfile-manager.upload` and `.webfile-manager.backup` cannot be written inside a save.

The save diagnostic runs only on request. It returns HTTP 200 even if Horizon refuses enumeration. Check `openResult` and `readResult` (`null` if the reader did not open). `complete` is false on failure or if more than 64 records were available. `scanned` includes records skipped for invalid identifiers or an unexpected type, space or rank. `count` is the number of returned entries.

Each entry contains the application ID, save data ID, both profile UID words in SDK order, index and raw image size in bytes. Anyone who can reach the server can see those identifiers. Redact `entries` before sharing diagnostics. Successful enumeration does not establish read or write access to save files.

`canView` means the filename allows a preview attempt. Listing a directory does not read file contents. On open, `/api/text` checks only the preview bytes and returns HTTP 403 (`not_text`) for invalid UTF-8 or binary control bytes. The browser then shows file details instead.

The browser sends one request per selected entry. A failed move or deletion does not undo earlier successes. The browser lists failed entries and their errors.

Errors use `{"error":{"code":"...","message":"...","result":"0x..."}}`; the
`result` field is present when the console filesystem returned a raw code.

## Running on console

For kaiHEN, follow the [quick start](../README.md#quick-start). For the legacy version only, run `make legacy`, then launch `build/homebrew.nso` through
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

### Network recovery

After waking the console, check `GET /api/health` at its current IP address. `netReady` reports BSD initialization, not Wi-Fi connectivity. `networkWatch` shows which signals the manager can use:

- `event+ip`: NIFM request events and the current IPv4 address. An event can reveal a disconnect even if the address stays the same.
- `ip`: address checks only.
- `off`: no NIFM access. HTTP can still run.

The server checks once a second and reopens the listening socket on a network change or when a socket poll lasts at least three seconds. It leaves accepted connections on their normal timeouts. `networkRefreshes` counts these refresh requests, not successful reconnects. The SD log records the reason. As a fallback, the server also renews an idle listener after 30 seconds with events or five seconds without them. These timers do not include the time the console takes to reconnect to Wi-Fi.

### Logs

The manager appends timestamped UTC lines to
`/logs/sw2-webfile-manager/YYYY-MM-DD.log`: one file per UTC day, appended
across launches and never deleted. Logging covers startup (`sm`/proxy/FS init),
SD and network transitions, listener state and launch results. A missing clock
or a failed SD write drops the line silently, so the HTTP server keeps running
when the SD card is unavailable. The log folder is an ordinary SD path and can
be browsed or downloaded through the web UI.

### Updating a running manager (CivSwitchNativeLoader only)

Do not use hot reload for a kaiHEN plugin. Replace the NSO offline and restart kaiHEN.

With Node.js 20+ and npm, run this from the manager checkout on a trusted LAN. No npm install is needed. The script imports the client tools from `~/dev/CivSwitchNativeLoader` by default. Set `CNL_DIR` if your checkout is elsewhere.

```sh
npm run hotreload -- <console-ip>
```

The script rebuilds and tests the project, checks the manager PID against the loader's live children, uploads the autostart copy and verifies its SHA-256 before stopping the manager. It waits for port 7777 to close, sends the same bytes to the loader on port 6767, then checks the new PID, SD access, SM handshake and `/main` hash.

**First update from an older build:** if `/api/health` has no `pid` field, confirm the running manager PID in the loader trace or the last `send-nso` response for this boot. Never pick a PID from the child list alone. Then run:

```sh
npm run hotreload -- <console-ip> --pid <confirmed-manager-pid>
```

If the restart fails after the manager stops, check the loader's live children and `/api/health` before retrying. If the manager is absent, use step 5 below to start it manually. Run `npm test` to exercise the update flow with a simulated loader, without contacting a console.

#### Manual update

The autostart entry `/switch/sw2-webfile-manager/sw2-webfile-manager.nso` is the copy to keep current;
the loader writes the launched image to `/main`. Since the manager cannot write
`/main`, an update uploads the SD copy through the running manager and uses
the loader's TCP control port (6767) to restart it.

1. Build and test the new image with `make test && make legacy`, then note the size
   and `sha256sum build/homebrew.nso`.
2. Upload it through the running manager, replacing the autostart copy:

   ```
   curl --fail-with-body -X POST \
       -H 'Content-Type: application/octet-stream' \
       --data-binary @build/homebrew.nso \
       'http://<console-ip>:7777/api/upload?path=/switch/sw2-webfile-manager/sw2-webfile-manager.nso&overwrite=1'
   ```

   Download `/switch/sw2-webfile-manager/sw2-webfile-manager.nso` back and compare its SHA-256 with
   the local build before killing anything.
3. Find the old manager PID. In a CivSwitchNativeLoader checkout,
   `npm run children -- <console-ip>` lists every live loader child, not only
   the manager; the loader trace names the autostart child
   (`INFO autostart launched path=/switch/sw2-webfile-manager/sw2-webfile-manager.nso pid=<N>`).
   Confirm the PID is still listed before killing it.
4. Kill that PID through the loader: `npm run kill -- <pid> <console-ip>`.
   Confirm `http://<console-ip>:7777/api/health` no longer answers.
5. Launch the same image through the loader:
   `npm run send-nso -- build/homebrew.nso <console-ip>`. The loader prints
   `NSO accepted, child pid=<new>` and writes `/main`. Wait for
   `http://<console-ip>:7777/api/health` to answer, then check that `port` is
   `7777` and `smProxy` is `true`, and that downloading `/main` matches the
   local SHA-256.

Upload before killing: the old manager is the HTTP path to the SD copy. Kill
before launching: while the old manager holds 7777, the new instance falls back
to 7778.

## License

GPL-2.0-only
