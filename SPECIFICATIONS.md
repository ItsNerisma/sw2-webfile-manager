# sw2-webfile-manager: V1 functional specification

A Switch 2 owner should be able to open a browser on a phone, tablet or computer, find a file on the console and transfer it without installing a client. The explorer should make it clear where the user can write and where they can only browse and download.

This document describes the V1 target. The current implementation covers SD file management, browsing and editing game save files (upload, folders, rename, move within a save, delete), single-file downloads, plus `/api/health`. Multi-file ZIP downloads, the raw internal volumes and batch save restore are not implemented yet. See the [README](README.md) for build instructions and current status.

When requirements conflict, protect the console first. Keep the explorer easy to use and preserve the agreed file operations before optimizing transfer speed.

---

### Connecting from a browser

[CivSwitchNativeLoader](https://github.com/ItsNerisma/CivSwitchNativeLoader) launches the NSO as a background service. The user enters `http://<console-ip>:7777` in a browser on the same local network. The first page is the file explorer, with no dashboard, sign-in or pairing step.

The NSO serves the entire interface, including scripts, styles and icons. Once launched, it must work without Internet access, a microSD Express card or an on-console interface. A companion NRO is outside V1.

**Use only on a trusted network.** HTTP does not encrypt transfers. Anyone who can reach the service can read exposed data and perform every permitted write, including permanent deletion. A confirmation dialog prevents mistakes in the interface. It does not identify the person using it.

---

### Exploring storage

Show available storage locations, the current path and the free and total space on the SD card and internal storage when the console reports them. Distinguish an absent card, an unavailable capacity and a full volume. With no card, open an available location. If none is accessible, explain why the explorer is empty.

Use a light, English-only interface with restrained Switch 2 styling. Keep the file list prominent on small screens. Distinguish folders, `.nso` files, `.nro` files and other files with four simple icons.

- Support touch and pointer input. Provide visible buttons for every action. No action should require a right-click, keyboard shortcut or long press.
- Let users select several entries and see the selection count. Make read-only locations obvious before the user starts a copy or upload.
- Use short notifications for completed actions. Keep progress, errors that need a decision and interrupted transfers accessible after the user changes folders.

---

### What the server may expose

A mount that the donor title can access is not automatically safe to share. Expose only locations whose contents and permissions have been reviewed. The server must enforce these rules even when a request bypasses the interface.

| Location | Browse and download | Write policy |
|---|---|---|
| Personal and homebrew files on SD | Yes | Allow file operations outside protected areas. Create folders on SD only. |
| `sd:/main` and `sd:/main.npdm` | Read-only if safe to share | Reserve both root names even when absent. Protect each entry whether it is a file or a directory, including any descendants. Never modify, replace, move or delete them. |
| `sd:/nso/` | Yes | Apply the ordinary homebrew file rules. The loader does not make this directory read-only. |
| Console-managed software on SD | Only reviewed, shareable content | No writes. |
| Internal storage and other identified mounts, including RomFS | Only reviewed, shareable content | No writes to raw partitions or system data. Game saves have a separate rule below. |
| User game saves | Allow export where access and ownership are clear. | Allow file replacement only within a verified writable game save. Never grant general internal storage writes to enable this. |
| Unknown or sensitive locations | Do not expose. | No writes. |

Check the resolved source and destination for every operation, including recursive copies, conflict resolution, resumed uploads and temporary file cleanup. An alternate spelling of a path or an operation on a parent directory must not bypass protection. If the server cannot establish that an operation is allowed, reject it before making changes.

**Game saves use the ordinary explorer.** A user downloads save files and later uploads them back to the same game and user. Show enough information to distinguish the target game and profile. A save may contain several files. The backend must complete any required filesystem commit before reporting success. If safe write access cannot be established, leave the save read-only. V1 does not provide a save editor, automatic backups or a separate restore wizard.

These rules limit the risk of damaging the console. They cannot guarantee that an uploaded file is valid for a game or that a user can recover overwritten progress.

---

### File operations

| Action | Expected result |
|---|---|
| Download | Return one selected file directly. Return multiple files as one ZIP, preserving folder structure and distinct files with the same name. |
| Upload | Let users choose files from the device and show the destination before sending. Accept files only where the server permits writes. |
| New folder | Create a folder in a writable SD directory. |
| Copy and paste | Keep the selection while the user navigates. Copy on the console without deleting the source. A readable file can be copied from a read-only location to a writable one. |
| Delete | Show a summary including nested files and folders. Explain that deletion is permanent and ask for confirmation. If any entry is protected, reject the whole selection before deleting anything. |

When a destination file already exists, offer **Replace**, **Keep both** and **Skip**, plus **Apply to remaining conflicts** for the current batch. Keep both must choose an unused name. No conflict choice overrides a storage restriction. Never overwrite silently.

If a batch fails after some operations succeed, report what changed, what failed and what was skipped. Do not report the entire batch as successful.

---

### Long transfers and interruptions

A large transfer must not prevent directory browsing. Show the active file, progress and position in the batch. Navigating away from the destination folder must not change where the file lands.

- Transfer data in bounded chunks. File size should depend on storage and platform limits, not on how much memory the NSO or browser can allocate at once.
- After a network interruption, resume an upload from the last position the server confirmed if the page still has access to the source file. If the browser lost access, ask the user to select it again. Verify that it matches before appending data.
- Keep incomplete uploads separate from finished files. A disconnected upload must not destroy the previous version of a file. Show when the partial upload expires and reclaim its space after inactivity.
- Explain insufficient space, lost access and interrupted transfers in the explorer. If a location disappears, do not redirect writes to another volume.

---

### V1 acceptance checks

Use disposable test data for write and failure cases. Check server enforcement directly as well as through the browser.

| Scenario | Pass condition |
|---|---|
| Open the service on a phone and a computer without Internet access | Both browsers open the explorer directly. All controls and icons load from the console. |
| Start without SD storage | Available console locations still work. Missing storage is not shown as zero free space. |
| Copy a readable internal file to SD, then try the reverse | The SD copy matches the source. The server rejects the write to the read-only location. |
| Try to overwrite the root file `sd:/main`, create a missing `sd:/main.npdm` or delete a selection containing a protected entry | The server rejects each operation before changing anything. An ordinary file under `sd:/nso/` remains writable. |
| Select a folder containing 300 files and two individual files for deletion | The summary includes the nested contents. Cancelling leaves all entries intact. Confirming removes only the permitted selection. |
| Download 20 files, including two with the same name in different folders | One ZIP arrives. Extracting it preserves all 20 files and their contents. |
| Interrupt an upload larger than 4 GiB on a volume that supports it | Browsing remains responsive. The old destination survives the interruption. Resuming produces a byte-for-byte match. An abandoned partial upload expires. |
| Export and replace a test game's save files | On a verified writable save, the game reads the restored data for the intended profile. Other profiles are unchanged. Without verified write access, the server refuses replacement. |

---

### Decisions that still need evidence

- **Runtime permissions:** verify network access, available mounts, capacity queries and game save permissions under the actual donor title. Linking SDK functions does not prove that the service can use them.
- **Storage policy:** identify the exact shareable and writable areas on each supported mount. Until reviewed, keep them inaccessible.
- **Large ZIP downloads:** verify that the server can produce a ZIP64 archive without buffering the whole download or requiring a temporary archive on SD.
- **Upload expiry:** 24 hours since the last activity is a proposed default. Decide how much space partial uploads may occupy and what survives a service restart.
- **Browser support:** test current mobile and desktop browsers over plain HTTP, including file selection after a tab closes. Do not require browser APIs restricted to HTTPS for core actions.
