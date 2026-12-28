# sw2-webfile-manager: V1 architecture and design

This document describes the V1 design agreed before implementation. The
functional contract stays in [SPECIFICATIONS.md](SPECIFICATIONS.md). The explorer has a virtual root for the SD card and game saves. See [README.md](README.md) for exact status and limits.

Delivery is staged. The first implementation covers the **SD card volume, a
read-only view of the internal USER partition, and the virtual game-saves
provider**. Other internal partitions and the dedicated internal Album view
remain out of scope. Gate G5 qualifies the saves write/commit path, G9 qualifies
the read-only USER mount, and G6 and the internal-Album acceptance work are
deferred with the Album provider. SPECIFICATIONS.md remains the full V1 target.

Statements are separated by kind:

- **Observed** facts come from recorded console or SDK checks.
- **Inferred** statements follow from source or static analysis and still need
  a runtime check.
- **Decision** items are design choices made for V1.
- **Gate** items are measurements required before relying on the design on a
  real console.

No console interaction was performed while writing this design.

## 1. Evidence and qualification gates

### Observed or inferred constraints

- **Observed:** the loader launches detached children under the `migration`
  NPDM and patches the child PID's FS policy entry with bit 63 before
  `StartProcess`. A probe child opened the SD card on its own `fsp-srv` session
  after this patch. This proves the launch path, not our manager NSO.
- **Observed:** the loader initialized `bsd:s` with an explicit small socket
  configuration; the SDK default configuration needed 0x234000 bytes of
  transfer memory and failed inside a 2 MiB heap. The loader's listener died
  when the wireless interface changed and had to be rebuilt.
- **Observed:** a child probe uses `AppletType_None`, an explicit 2 MiB heap and
  its own startup hooks. The current manager build uses weak SDK startup
  symbols and has no runtime check yet.
- **Observed:** the installed SDK offers 64-bit file offsets, read-only save
  mounts, and requires an explicit `fsFsCommit` after save writes. Classic
  MiniZip 1.3.1 is unsuitable for forward-only ZIP output because it seeks back;
  a miniz 3.0.2 callback writer emitted a valid ZIP64 sequentially on Linux,
  including a synthetic entry over 4 GiB. The target console was not tested.
- **Observed (SD and internal layout, public documentation):**
  - `sd:/Nintendo/` is console-managed: `Album` (NAX1 container on Switch 2),
    `Contents` (`placehld`, `registered`, `private`, `private1`), and `save`
    (system-only savedata `8000000000000000` and `8000000000000124`).
  - Switch 2 internal storage has four UFS LUNs. `SDTB` holds the signed
    DeviceTreeBlob; `System` and `User` keep the Switch 1 layout and are
    encrypted. The raw partition set also includes boot partitions, package2,
    calibration (`PRODINFO`, `PRODINFOF`), safe mode, boot configuration and
    raw user data.
  - `USER` holds `Album`, `Contents`, `save`, `saveMeta`, `temp` and
    `PRF2SAFE.RCV`; `SYSTEM` holds system contents and saves. The `temp`
    directory is save-creation scratch, not a general temporary filesystem.
  - A save filesystem can be mounted by only one process/session at a time.
- **Observed (SDK):** `fsOpenBisFileSystem` accepts `FsBisPartitionId_User`
  (30) and returns a full `FsFileSystem`; the SDK exposes no read-only BIS mount
  variant. `fsFsGetFreeSpace` and `fsFsGetTotalSpace` are available on the
  mounted filesystem. Other BIS ids cover boot, package2, calibration, safe
  mode, SYSTEM and raw user-data partitions.
- **Inferred (static analysis, local notes):** the bit 63 patched by the loader
  satisfies all observed FS permission gates, both per command and per storage
  selector. This is not a runtime measurement of our child, but the design must
  assume **FS permissions are not a safety barrier**. Policy enforcement lives
  in the manager. The read-only filesystem volumes — USER (BIS 30), System
  (BIS 31) and the System/User content storages — are each opened through a
  dedicated read-only provider that owns the handle and defines no write call.
  Reading them is measured-safe (loader research FSDUMP-01/03/05: opened,
  listed and read on a clean `fsp-srv` session with no NAND write). Raw block
  storage (`fsOpenBisStorage`), System0, calibration, boot and package2
  partitions, RomFS, game-card and host mounts are never opened.
- **Inferred/unknown:** local static reports disagree on whether the FS backend
  processes requests strictly sequentially or with several workers. The design
  does not rely on either behavior; all FS work is bounded in small chunks.

### Gates

| ID | Question | Evidence required |
| --- | --- | --- |
| G1 | Does our NSO start under the loader, keep the loader alive, serve HTTP on 7777 and fit the heap budget? | Console run with explicit startup hooks, health response and memory reading. |
| G2 | Can the child initialize `bsd:s` and perform bounded non-blocking sends/receives with `poll` and `MSG_DONTWAIT`? | Console measurement; a failed check reopens the single-thread design. |
| G3 | Can our child open the SD card, report capacity, and distinguish absent media from denied access? | Read-only console check with recorded result codes. |
| G4 | What does rename-over-existing do on the SD filesystem, and does the transaction journal recover after interruption? | Disposable SD fixture and injected failures. |
| G5 | Does save open/read/write/commit work for an Account save, and does a failed commit report safely? | Disposable test save and explicit write permission. |
| G6 | (Deferred with the Album provider) Can a dedicated read-only Album view be built from the image directory API on Switch 2 NAX1 data? | Read-only console check; otherwise Album stays hidden. |
| G7 | Does the miniz callback writer work on target under memory limits, slow clients and incompressible input? | Target run or documented target bench; host tests alone are insufficient. |
| G8 | Can the manager rebuild its listener after an interface change without another thread? | Console interruption test. |
| G9 | Can the manager open `FsBisPartitionId_User` read-only, list/read files and capacity, and confirm that no write, create, delete, rename, flush or commit path is reachable from the internal provider? | Read-only console check with recorded result codes and code-path audit. |

## 2. Decisions

- Serve the embedded English UI over plain HTTP on port 7777, only on a trusted
  LAN, with no pairing, sign-in, or CSRF token/origin check. The network is the
  trust boundary. Direct HTTP clients are not rejected.
- Use one cooperative event-loop thread for HTTP, storage jobs and transfers.
  If G2 fails, stop and revisit before implementing a threaded fallback.
- Upload files as bounded HTTP chunks carrying an explicit offset and CRC32.
- Build multi-file downloads as forward-only ZIP64 streams, store-only at
  first, using a pinned callback-based miniz release. No temporary archive on
  storage.
- Expose `sd:/main` and `sd:/main.npdm` as visible read-only entries; reserve
  both root names whether absent or present.
- Keep `sd:/Nintendo/` read-only. Only `Nintendo/Album` is visible; hide
  `Nintendo/Contents`, `Nintendo/save` and any other child. Album download is
  enabled only after its Switch 2 container behavior is reviewed.
- Keep the SD card ordinary homebrew files editable. Reserve the protected
  names, the `Nintendo` read-only view and one opaque staging directory.
- The build registers the SD card volume, a dedicated virtual `save` volume
  with writable entries inside each save, and a family of read-only filesystem
  volumes: `internal` (USER, BIS 30), `system` (System, BIS 31), `content-sys`
  (`OpenContentStorageFileSystem(System)`) and `content-user`
  (`OpenContentStorageFileSystem(User)`). It opens no raw block storage, no
  System0, calibration, boot or package2 partition, no RomFS, game-card or host
  mount, and no dedicated internal Album view.
- The read-only filesystem provider is shared: one private `FsFileSystem` handle
  per volume, exposing only browse, download, stat and capacity. It defines no
  write, create, delete, rename, flush or commit call, and every mutation,
  folder creation, upload, rename, deletion and copy destination is refused at
  the volume capability boundary before any filesystem call. Each handle stays
  private to the provider. Reading these volumes is measured-safe (FSDUMP
  research), and browsing and downloading from them through this NSO was confirmed
  on console. Gate G9 still requires recorded result codes.
- The `save` provider exposes game saves in `User` space (and, after
  qualification, `SdUser`). Account saves are read-write: allow export and write
  as soon as the read-write open succeeds and ownership checks pass. Replacement
  must use a temporary file and a required commit; a failed commit is a failed
  operation. The per-application BCAT, Device and Cache saves are also listed,
  but read-only: they are reached through fixed container names (`bcat`,
  `device`, `cache-<index>`) beside the Account profile ids, opened with
  `fsOpenReadOnlySaveDataFileSystem`, and every write is refused because only a
  32-hex Account profile container is writable. System and temporary saves stay
  excluded. Writes to game save contents go through `save`, never through raw
  `internal:/save`. A dedicated read-only Album view is deferred and added only
  if G6 succeeds.
- Embed all HTML, CSS, JavaScript and icons in the NSO. The UI must not depend
  on HTTPS-only browser APIs.

## 3. Backend architecture

```text
main.c
  startup + explicit heap + health/diagnostics
        |
        v
http/  ------------------------------------------------ net/
incremental HTTP parser, router                      bsd:s listener, poll loop,
static assets, JSON responses                        listener recovery
        |
        v
jobs/  ------------------------------------------------ policy/
state machines, scheduler, limits                    volume registry, path rules
        |
        +-----------------+-------------------+-------------------+
        v                 v                   v                   v
storage/sd        storage/internal     storage/saves       storage/album (deferred)
        |         (USER, read-only)         |                   |
        +-----------------+-------------------+-------------------+
                          v
                    fs/ backend adapter (libounce FS calls)
```

### Modules

| Module | Responsibility |
| --- | --- |
| `src/main.c` | Explicit runtime hooks, startup order, controlled shutdown, error reporting. |
| `src/http/` | Bounded HTTP/1.1 parsing, response writer, static asset serving, request routing. |
| `src/net/` | Socket initialization, listener creation/recovery, non-blocking connection reads/writes. |
| `src/policy/` | Volume descriptors, capability calculation, path validation and revalidation. |
| `src/fs/` | Filesystem operations over mounted volumes; host adapter and console adapter. |
| `src/storage/` | SD provider, read-only USER provider, virtual saves provider, optional Album provider. |
| `src/jobs/` | Upload, copy, delete, ZIP and replacement state machines; per-tick work budget. |
| `src/zip/` | Forward-only ZIP64 writer wrapper around the vendored miniz. |
| `src/web/` | Source HTML/CSS/JS copied from `web/` and embedded with `bin2s`. |
| `tests/` | Host unit/integration tests and fakes; not linked into the NSO. |

The core logic compiles on the host with a small platform interface for
filesystem calls, clock and network readiness. The console implementation uses
libounce; the host implementation uses temporary directories and a simulated
clock. The interface exists for tests and portability of the core, not as a
generic plugin system.

### Startup and memory

- Define explicit libounce startup state similar to the loader child probe:
  no applet, no implicit service pre-initialization, and a deliberate service
  initialization order.
- Start the network and HTTP server before opening storage. A missing or denied
  SD card must still leave the UI and health endpoint reachable.
- Cold start still depends on the loader's SD files (`/main`, `/main.npdm`);
  the manager cannot serve before launch without them. This is a loader
  constraint, not a manager HTTP failure.
- Target the same 2 MiB heap budget as the loader child probe. Static UI assets
  live in read-only sections, not on the heap. Socket transfer memory is sized
  from an explicit fixed `BsdInitConfig`; the default configuration is never
  used. The budget accounts for socket transfer memory, HTTP/connection state,
  one shared 64 KiB I/O buffer, ZIP central-directory metadata and job records.
  Raising the heap requires a measured reason and a new gate.
- Do not assume stdout is visible. Expose a compact `/api/health` response with
  initialization states, result codes, volume state and a small in-memory
  diagnostic event ring. Do not include file contents or secrets.

### Cooperative event loop

- One thread owns all sockets, jobs and filesystem calls. `poll` waits for socket
  readiness with a short finite timeout; timers drive retries, expiry and
  periodic work.
- Every ready connection and job gets at most one bounded unit of work per turn:
  one socket transfer bounded by the socket buffer, one 64 KiB file read/write,
  one directory batch, or one ZIP output block. No job may loop until complete
  inside one turn.
- Sends use non-blocking behavior (`MSG_DONTWAIT` on the socket calls) and never
  block on a slow client. Partial sends stay queued in bounded per-connection
  buffers. A connection that makes no progress for its timeout is closed.
- FS calls are synchronous IPC. Directory listings are read in bounded batches
  and pages; file operations move at most 64 KiB per step. A slow or stalled
  filesystem call blocks the loop until IPC returns; this is accepted for V1
  and checked during G1/G3.
- The listener is rebuilt after a network transition. Prefer the loader's
  measured `nifm` event plus a low-rate address check; poll the event from the
  same loop rather than blocking a dedicated thread. If the `nifm` path is
  unavailable to the child, fall back to `Accept` error detection and bounded
  periodic rebind attempts. Each attempt uses `SO_REUSEADDR`.

### Resource limits

These are initial constants, tuned by host tests and target measurements:

| Limit | Initial value |
| --- | --- |
| Concurrent client connections | 8 |
| Concurrent active transfers | 2 |
| Shared I/O chunk | 64 KiB |
| Upload request chunk | up to 1 MiB, streamed through the 64 KiB buffer |
| HTTP request line / header block | 1 KiB / 8 KiB |
| Request body | `Content-Length` required; chunked request bodies rejected |
| Idle connection timeout | 10 s between requests, 30 s without progress during a transfer |
| Listing page | 200 entries with continuation cursor |
| ZIP entries / total path bytes | 1024 / 256 KiB, checked before response headers |
| Upload expiry | 24 h after last confirmed activity |
| Staging reserve | keep 64 MiB free; reject chunks when remaining free space would fall below it |

## 4. Storage model and policy

Each volume is a registered descriptor with an ID, a label, a provider, and
ordinary capabilities. Path rules add or remove capabilities for a resolved
path. Unknown volumes and paths are denied by default. Capabilities are computed
on the server for listings and rechecked before every mutation.

### SD card volume (`sd`)

| Path | Browse/download | Write operations |
| --- | --- | --- |
| `main`, `main.npdm` at root, whether file, directory or absent | Yes, read-only | Never; descendants and renames into these names are also denied. |
| `Nintendo/Album` | Read-only; download enabled only after G6 review | Never. |
| `Nintendo/Contents`, `Nintendo/save` and all other `Nintendo` children | No; hidden from listings and denied on direct access | Never. |
| Opaque staging directory (`.webfile-manager/`) | No; hidden and denied to user operations | Server only. |
| `nso/` | Yes | Yes, ordinary homebrew rules; warn before replacing `.nso` files. |
| Other paths | Yes | Browse, download, upload, new folder, copy, replace, delete. |

Other SD directories are treated as personal or homebrew files as required by
the specification. The manager does not guess at Switch 1 CFW layouts. The
read-only `Album` view still has to be reviewed for Switch 2 NAX1 containers;
until then the UI marks it read-only and does not offer a misleading raw
download.

### Virtual saves volume (`save`)

The browser builds its virtual root from `GET /api/volumes`. The `save` volume supports listing, preview, single-file download and edits to entries inside a save (upload, folder creation, rename, move within the same save, delete). The diagnostic and explorer share the filtered metadata reader for primary Account saves in User space. Host tests cover the write path, and save edits were confirmed on console. G5 still requires a failed-commit check with disposable data.

- The root lists `Account` saves grouped as `/title-id/profile-id/`. The title
  ID and profile UID identify the game and user; friendly names are added only
  from a verified metadata source later.
- Only `FsSaveDataType_Account` saves with a nonzero `application_id` and
  nonzero `AccountUid` are considered. Allowed spaces are
  `FsSaveDataSpaceId_User` and, after qualification, `SdUser`.
- Excluded: `System`, `SdSystem`, `ProperSystem`, `SafeMode`, `Temporary`,
  `Bcat`, `SystemBcat`, `Device` and `Cache` saves. Raw
  `sd:/Nintendo/save` files are never treated as user saves.
- Each operation opens the save filesystem for its own duration and closes it
  before returning. No mount is held across requests or while idle, because
  another process cannot mount the same save until it is closed. The UI reports
  "in use" when the open fails for that reason.
- Export and download use `fsOpenReadOnlySaveDataFileSystem`. When a write
  operation is attempted, the provider opens the save read-write, verifies the
  save type, space, application ID and owner, and refuses the operation if any
  check fails. Writes use a temporary entry inside the save and an explicit
  `fsFsCommit`; the operation is successful only after the commit returns
  success. Closing a save never commits implicitly.
- The save container itself cannot be deleted, renamed or recreated. Only files
  and folders inside a writable save participate in ordinary explorer actions,
  including new folder, rename, move within the same save and delete.
- For a single-file replacement, stream the request into a temporary file inside the verified save, without an SD copy. Keep the original until the entire declared body has arrived and the temporary file has been flushed and closed. Refuse replacement if the save lacks space for the temporary copy or the save cannot be opened read-write. Never fall back to truncating the original.
- Direct upload keeps the save mounted exclusively for the transfer. Bound the transfer time and close the file, delete the temporary entry and release the mount on cancellation, timeout or error. Do not commit an incomplete transfer. Host tests cover interruption; quota exhaustion, commit failure and power loss still need testing on a disposable save on console, then reopening it to check the original and look for temporary entries.
- **Save management flow.** Save management uses the ordinary explorer, without
  a separate restore wizard. Selecting a save folder and choosing download
  produces one ZIP of its files with the normal streaming ZIP64 writer; the
  save stays mounted read-only only while that download runs, and the UI warns
  that the game cannot mount it until the transfer ends. A single-file upload replaces an existing file in the selected game and profile. Multi-file restore requires a separate batch transfer that validates all files before one commit. Independent HTTP uploads cannot guarantee a consistent multi-file restore.

### Internal USER volume (`internal`, read-only)

- The volume opens `FsBisPartitionId_User` (30) with `fsOpenBisFileSystem` and
  exposes the whole partition tree, including `Album`, `Contents`, `save`,
  `saveMeta`, `temp` and `PRF2SAFE.RCV`, as existing files. There is one USER
  partition per console; profiles are data inside it, not separate partitions.
- Browsing, stat, download and free/total capacity are allowed. The volume has
  no write capabilities: upload, folder creation, copy destination, replace,
  rename and delete are rejected before any backend call. ZIP entries and
  file copies may read from `internal` and write to SD; the reverse is denied.
- The provider's read-only interface exposes only list/stat/open-read/read and
  capacity calls. It never exposes `Write`, `Create`, `Delete`, `Rename`,
  `SetSize`, `Flush` or `Commit`. The `FsFileSystem` handle stays private to the
  provider.
- Raw USER files may be opaque or encrypted: `save` holds raw saveimages,
  `Contents` holds encrypted game content, and Switch 2 `Album` uses NAX1.
  Their raw download is still read-only; restoring a game save goes through the
  `saves` volume, never through raw `internal:/save`.
- Raw writes to USER are denied even though the mounted handle permits them.
  Writing a raw saveimage bypasses the save filesystem, metadata, journal and
  commit path; editing `Contents`, `saveMeta` or `temp` directly bypasses the
  content and save managers that own those trees. The save API already gives
  scoped write access to the files inside one game save, which is the intended
  way to manage save data without granting general internal storage writes.
- The System partition (BIS 31) and the System/User content storages are opened
  the same way, read-only, as sibling volumes (`system`, `content-sys`,
  `content-user`). `SAFE`, boot, package2, calibration (`PRODINFO`/`PRODINFOF`)
  and System0 are never opened. `fsOpenBisStorage` (raw block storage), RomFS
  mounts, game-card filesystems and host mounts are not used.
- Opening the USER handle for reading does not write by itself, but
  `fsOpenBisFileSystem` has no read-only variant. G9 checks the mount, capacity
  and read path, and the code audit checks that no mutation call is reachable
  through the internal provider.
- The dedicated internal Album provider is deferred. If G6 succeeds, it uses
  the narrow image directory API instead of raw USER; until then Album remains
  readable as raw files through `internal` only.

### Path rules and revalidation

- A request carries a volume ID and a path separately. URLs are decoded once.
  Components are split before validation; NUL, control characters, backslashes,
  empty segments, `.` and `..` are rejected. Lengths are bounded before calling
  the filesystem.
- Protected names are compared case-insensitively with ASCII folding and with
  trailing dot/space variants rejected. Rules protect root `main` and
  `main.npdm` even when absent, and protect descendants if either becomes a
  directory.
- Every mutation checks both source and destination. Recursive copy, delete,
  conflict naming, upload completion and cleanup go through the same policy
  function. A plan rechecks affected paths immediately before the first
  mutation and again when each item is applied.
- All-or-nothing protection is enforced before deletion: if any selected item
  is protected, the whole selection is rejected before the first removal.

## 5. Transfers, jobs and HTTP API

### HTTP behavior

- HTTP/1.1 with a bounded parser. Requests with a body must provide
  `Content-Length`; chunked request bodies are rejected in V1. JSON responses
  are small and buffered. Single-file downloads send `Content-Length`; multi-file
  ZIP downloads use `Connection: close` and end the response by closing the
  connection, avoiding a temporary archive and response-size precomputation.
- Errors use HTTP status codes plus a stable JSON shape:
  `{"error":{"code":"...","message":"..."}}`.
- Static assets are served from embedded byte arrays with explicit content
  types and a build version ETag. Nothing is loaded from the Internet.
- `/api/health` reports service state and recent initialization failures only.

### API summary

| Method and path | Purpose |
| --- | --- |
| `GET /api/health` | Service state, init results, volume availability. |
| `GET /api/volumes` | Volume list, capabilities, capacity status (free/total/absent/denied/unavailable). |
| `GET /api/list?volume=&path=&cursor=` | Bounded directory listing with entry capabilities. |
| `POST /api/plans` | Preflight delete, copy or upload selection: protected checks, recursive summary, conflicts. |
| `POST /api/plans/{id}/execute` | Apply conflict choices (`replace`, `keep_both`, `skip`, `apply_to_remaining`) and start the job/upload. |
| `GET /api/jobs` / `GET /api/jobs/{id}` | Progress, active file, batch position, per-item result or error. |
| `POST /api/upload-sessions/{id}/chunks` | Append one chunk at an explicit offset with CRC32. |
| `GET /api/upload-sessions/{id}` | Confirmed offset, expiry, resume challenge. |
| `POST /api/upload-sessions/{id}/complete` | Verify final size and finalize replacement. |
| `DELETE /api/upload-sessions/{id}` | Cancel and release staged data. |
| `POST /api/downloads` | Create a download job for one file or a multi-file ZIP; returns URL and job ID. |
| `GET /api/downloads/{id}/content` | Stream raw file or ZIP64 archive. |
| `POST /api/folders` | Create one folder in a writable SD location. |

Exact URL query encoding and error codes are frozen when the API layer is
implemented; the frontend and host integration tests use the same contract.

### Upload sessions

- A plan resolves destination conflicts before a session starts. `Keep both`
  chooses an unused name with a bounded search and checks the filesystem, not
  just the client's list.
- The server stores staged bytes in the opaque staging directory on the same
  volume as the destination (SD). Session metadata records destination, final
  size, client identity (`name`, `size`, `lastModified`), confirmed offset and
  expiry; it is persisted atomically so a service restart can clean up or
  resume the session.
- The client sends chunks of up to 1 MiB at the confirmed offset. The body is
  streamed to the staging file in 64 KiB writes while CRC32 is computed. The
  server confirms a new offset only after the whole chunk is written; a failed
  or partial chunk leaves the previous confirmed offset. A retry rewrites from
  the confirmed offset, so a lost response does not duplicate bytes.
- On resume, the server checks identity fields and issues a challenge: the
  offset and CRC32 of a small suffix of the confirmed prefix (64 KiB, or the
  whole prefix if shorter). The client computes it from the selected file and
  sends it with the next chunk or resume request. A mismatch rejects the resume
  and asks for the file to be selected again; bytes are never appended to a
  different file. This is a file-identity check, not a cryptographic proof.
- Completed uploads are distinct from finished files. A staged upload never
  modifies the previous destination. Expired sessions are reclaimed after 24 h
  without confirmed activity; cleanup also runs at startup.
- Staging quota: a chunk is accepted only if the volume can keep 64 MiB free
  after writing it. The limit is configurable; abandoned sessions are reclaimed
  by expiry.

### Safe replacement and recovery

Replacing an existing SD destination uses a journal in the staging directory:

1. stage and verify the new file completely;
2. record the transaction (`target`, `temp`, `backup`) and persist the journal;
3. move the old target to the backup name;
4. move the staged file into place;
5. remove the backup and clear the journal.

On startup, recovery scans journals. An unfinished pre-swap transaction removes
the staged file and leaves the target; a backed-up transaction restores the
backup; a swapped transaction removes the backup. Whether rename-over-existing
is atomic is measured in G4; the journal does not assume it. A failure is
reported with the state actually recovered, not as batch success.

For writable saves, swap the completed temporary file into place inside the mounted save and call `fsFsCommit` before reporting success. On commit failure, report the error and treat the persisted state as unknown until verified on remount. The SD recovery journal does not apply to saves.

### Copy, delete and conflicts

- Copy is server-side and does not delete the source. Directories recurse with
  bounded depth and a preflight snapshot; copying a directory into its own
  descendant is rejected. A readable source can be copied to a writable
  destination.
- Delete preflight computes the recursive file/folder summary and checks every
  descendant for protection before any removal. Execution deletes items and
  reports changed, failed and skipped entries separately if a later error
  occurs.
- Conflicts offer only `Replace`, `Keep both` and `Skip`, plus
  `Apply to remaining conflicts` for the current batch. No decision bypasses
  write restrictions. Nothing is overwritten silently.
- A navigation action does not change a job's captured destination. Each job is
  bound to one volume ID; if that volume disappears, the job fails and never
  redirects writes to another volume.

### Multi-file ZIP downloads

- Use a pinned miniz release with the callback writer, `MZ_ZIP_FLAG_WRITE_ZIP64`
  and no header size patching. The feasibility sample used 3.0.2; vendor a
  maintained release only after reviewing its license and security history.
  The output sink rejects any write whose offset is not exactly the number of
  bytes already emitted.
- Start store-only (no compression): it minimizes CPU, memory and format risk
  while still preserving paths and distinct files with the same name. Deflate
  can be considered later.
- Preflight scans all selected entries, rejects missing entries, excessive
  entry/path counts and unsupported sizes before sending response headers, and
  records expected sizes. Entry paths preserve their folder structure; files
  with the same name from different folders keep distinct paths. Each entry is
  read in 64 KiB blocks; a read failure, size change or CRC error aborts the
  archive and closes the connection.
- No temporary archive is created. The client sees a truncated download if an
  error occurs after headers, so errors are also recorded in the download job.

## 6. Frontend

- `web/index.html`, `web/styles.css`, `web/app.js` and small modules are embedded
  at build time. Icons are an inline SVG sprite; there are no web fonts,
  frameworks, CDNs or network dependencies.
- The first page is the explorer itself, with no dashboard or setup screen.
  The initial build lists the SD card, the read-only internal USER volume and
  the virtual game-saves volume; absent SD storage is shown as an explanation,
  never as zero free space. Read-only internal contents carry a persistent
  badge. The interface is light, English-only and restrained. Touch and pointer input are
  equal: visible buttons for every action, no right-click, long press or
  keyboard-only path. Read-only volumes and folders carry persistent badges
  before any write action. Folders, `.nso` files, `.nro` files and other files
  use four simple icons.
- The file list is the primary view on small screens. Selection shows a count
  and actions appear in a clear action bar. Copy keeps its selection while the
  user navigates.
- A persistent transfer tray shows active uploads, server-side copies/deletes
  and downloads with the current file, bytes/items and position. Errors needing
  a decision, interrupted transfers and partial-upload expiry remain reachable
  after navigation.
- Upload uses sequential per-file chunk requests and shows the destination
  before sending. A resumed upload keeps the selected `File` while the page is
  open; after a reload the UI asks for the source file again and revalidates it
  before continuing. No Web Crypto, service worker, secure-context clipboard or
  File System Access API is required. CRC32 is implemented in JavaScript.
- Conflict dialogs implement Replace/Keep both/Skip and the batch application
  checkbox. Delete shows the recursive summary and permanent-deletion warning.
- The frontend never makes policy decisions; it displays server capabilities
  and handles a server refusal even when it thought an action was allowed.
- A staging/status area explains unavailable volumes: no SD card, denied
  access, unavailable internal USER, unavailable capacity.

## 7. Testing

### Host tests

G6/Album checks arrive with that deferred phase. The initial tests cover:

- Unit tests for path normalization, protected-name variants, read-only rules,
  hidden `Nintendo` children, capability calculation and plan revalidation.
- Upload state machine tests with fake storage: offsets, duplicate retries,
  CRC mismatch, identity challenge mismatch, expiry, restart recovery, free-space
  refusal and interrupted finalization.
- Transaction journal tests for crash injection at every state transition.
- HTTP parser tests for malformed requests, oversized headers, slow clients,
  partial reads/writes, keep-alive limits and error shapes.
- ZIP writer tests using a sink that rejects seeks: many small entries,
  >4 GiB synthetic entry, incompressible data, missing entry, size change and
  CRC failure. Verify archives with Python `zipfile`.
- Fake filesystem and clock tests for capacity, conflict naming, recursive
  delete summaries, protected-batch rejection before the first mutation,
  save-open-in-use and commit failure.
- Internal-volume tests: all reads and capacity work through the read-only
  interface; every mutation and copy destination on `internal` is rejected
  before a backend call; copy from `internal` to SD succeeds; no write, flush,
  commit, create, delete or rename symbol is reachable from the internal
  provider.
- Run host unit/integration binaries under ASan/UBSan. The build checks all C
  sources on the cross toolchain with the project warnings; host tests are a
  separate target and are not part of the NSO.

### Integration and browser tests

- Run the same core HTTP server on the host against temporary fixtures and
  exercise every V1 acceptance scenario in SPECIFICATIONS.md.
- Verify browsing stays responsive while a large upload/download is active by
  using two concurrent clients and a delayed sink.
- Test the UI in current desktop and mobile browsers over plain HTTP on a LAN
  address, including file selection, conflicts, selection persistence and
  interrupted uploads after navigation/tab reload.

### Console qualification

No console step runs without explicit permission, the exact target, the
installed loader version and the documented invocation. Perform gates in order:
read-only startup/health/UI on 7777; SD open and capacity; USER read-only open,
listing, capacity and no-mutation check (G9); disposable SD writes; save
read-only; save write/commit with disposable data; Album review only if pursued. Record observations and limits in the local research notes. A
failed permission or filesystem result stops the stage; do not widen privileges
to make it pass.

## 8. Implementation order

1. Host-testable core and fakes: path policy, HTTP parser, upload state machine,
   transaction journal, forward-only ZIP writer wrapper with vendored miniz.
2. NSO startup and embedded static UI with health endpoint and volume status;
   no writes yet. Check the cross build, NSO header and memory budget.
3. SD provider: read-only browse/download and capacity, then staging, uploads,
   folders, copy, rename/replace, delete and ZIP downloads. Validate the
   protected and hidden rules through both the API and direct HTTP requests.
4. Read-only internal USER provider: open the partition through the isolated
   read-only interface, list/read/capacity, copy-out to SD, refuse all
   mutations; qualify with G9.
5. Saves provider: enumerate Account saves, read-only browse/download, then the
   write flow with owner checks, temporary entry, swap and commit handling.
   Qualify it with G5 on disposable data.
6. Deferred after this delivery: the optional dedicated internal Album provider
   if its read-only API is qualified (G6).

Out of scope for the initial delivery: raw writes to internal storage, other
internal partitions, dedicated internal Album, TLS, user accounts, CSRF tokens,
a companion NRO, save editing, automatic backups, restore wizards, ROM/ISO
management, automatic deletion of console-managed data and background work
while the service is stopped.
