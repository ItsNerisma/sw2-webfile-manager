<div align="center">

<img src="launcher/icon.jpg" width="112" alt="WebFile Manager icon">

# sw2-webfile-manager

**Manage your Switch 2 files from any browser on your network**

[Install](#install) · [HOME Menu](#open-it-from-the-home-menu) · [Everyday use](#everyday-use) · [What you can open](#what-you-can-open) · [Troubleshooting](#troubleshooting) · [Build](#build-from-source)

</div>

Open your console's address on a phone or computer to browse the SD card, send and download files, and edit game saves. The page comes from the console itself: there is nothing to install on the other device, and no Internet access is needed.

![The switch folder of an SD card, with its folders and files, and buttons to create a folder and upload](docs/screenshot.png)

## Install

You need a recent [kaiHEN](https://github.com/ouncebrew/kaihen) on the console. The plugin was tested with the `main` branch from 19 December 2026, not with the older `20261201.1` release.

> [!WARNING]
> There is no password and no encryption. Anyone on your network can read, change and delete your files, so only use it on a network you trust.

The release has two files, and they go in different folders:

| File | Where to put it on the SD card |
| --- | --- |
| `sw2-webfile-manager.nso`, the plugin | `/kaihen/plugins/sw2-webfile-manager/` |
| `sw2-webfile-manager.nro`, the HOME Menu app (optional) | `/switch/sw2-webfile-manager/` |

1. Download `sw2-webfile-manager.nso` from the [latest release](https://github.com/ItsNerisma/sw2-webfile-manager/releases/latest) and put it in `/kaihen/plugins/sw2-webfile-manager/` on the SD card.

2. Put the SD card back and start kaiHEN. The plugin starts with it.

3. On a device connected to the same network, open this address with your console's IP:

   ```text
   http://192.168.1.20:7777
   ```

   When the plugin starts, a notification on the console shows the address. You can also find the IP address in the console's Internet settings.

## Open it from the HOME Menu

Optional: `sw2-webfile-manager.nro` lets you use the file manager on the console itself, without a phone or computer. It opens the same page on the console's screen.

1. Install the plugin first. The NRO only opens the page, so the plugin must be running on port 7777.
2. Download `sw2-webfile-manager.nro` from the [latest release](https://github.com/ItsNerisma/sw2-webfile-manager/releases/latest) and put it in `/switch/sw2-webfile-manager/` on the SD card.
3. Add it to the HOME Menu with a tool that turns NRO files into titles, then open **WebFile Manager**.

Close the page to return to the HOME Menu.

## Everyday use

### Find a file or folder

Type in **Search this folder**, next to the refresh button, to show only the matching files and folders. It searches the open folder, not its subfolders. On the console, selecting the field opens the on-screen keyboard.

### Use the dark mode

The page follows the light or dark setting of your device. The button at the top right switches between the two, and the browser remembers your choice.

### Send files

Open the destination folder, then drop files or whole folders onto the page. You can also choose files with **Upload**. The page asks before replacing a file, and if the transfer is cut, the previous file stays in place.

### Download and read files

Use the download button on a file's or folder's row, including in the read-only locations. A folder arrives as one ZIP that keeps its subfolders. Only one download runs at a time.

One ZIP holds up to 4096 files and folders. For a larger folder, download its subfolders separately. The files are not compressed, so the ZIP is about as large as the folder.

Click a text file or a log to read it in the browser. The preview shows the first 256 KiB.

### Organize

**New folder** creates a folder. The **···** menu on each row renames, moves or deletes an entry. To move or delete several at once, tick their boxes, or hold Shift to select a range.

Deleting a folder also deletes everything in it, after a confirmation.

### Edit a game save

1. Close the game, and keep a copy of the files you are about to change.
2. Open `save:/`, then the game's application ID, then the profile.
3. Upload, rename, move or delete files as on the SD card.

Each change is written to the save before the page reports success.

## What you can open

| Location | Contents | Access |
| --- | --- | --- |
| `sd:/` | SD card | Read and write, except the files below |
| `save:/` | Game saves, by game and profile | Read and write for profiles, read-only for the game's other saves |
| `internal:/` | Internal storage, user partition | Read-only |
| `system:/` | Internal storage, system partition | Read-only |
| `content-sys:/`, `content-user:/` | Installed content | Read-only |

The internal locations hold raw data, often encrypted. They are useful for a backup, not for reading files directly.

On the SD card, `/kaihen`, `/main` and `/main.npdm` are read-only. In `/Nintendo`, only the album is listed, and its files cannot be downloaded. A ZIP of the whole card leaves `/Nintendo` out.

## Update or remove the plugin

`/kaihen` is read-only in the page, so the plugin cannot replace itself. Copy the new NSO to the SD card from your PC, or send it with [khtools](https://github.com/ItsNerisma/kaihen-remote-devtools):

```sh
khtools upload sw2-webfile-manager.nso /kaihen/plugins/sw2-webfile-manager/ --overwrite
```

```sh
khtools restart sw2-webfile-manager
```

To keep the plugin installed without starting it, create an empty file named `manual.flag` in `/kaihen/plugins/sw2-webfile-manager/flags/`. To remove it, delete its folder.

## Troubleshooting

**The page does not load.** Check that both devices are on the same network and that the address starts with `http://`, not `https://`. If port 7777 was already taken, the plugin uses the next free one, up to 7780.

**It still does not load.** Look for `sw2-webfile-manager` in `/kaihen/plugin-status.txt` on the SD card: kaiHEN writes there whether each plugin started.

**The page loads, but something fails.** Open `/api/health` at the same address, and look at the plugin's log in `/switch/sw2-webfile-manager/logs/`.

**A save does not open.** Close the game and try again.

## Build from source

You need devkitPro with devkitA64, libounce, `elf2nso` and `bin2s`, plus Git. The notifications also need libkaihen from kaiHEN's `main` branch, installed in devkitPro. Clone the shared logger and the notification library next to this repository:

```sh
git clone https://github.com/ItsNerisma/sw2-log-lib.git ../sw2-log-lib
git clone https://github.com/ItsNerisma/sw2-notify-lib.git ../sw2-notify-lib
```

Then build the plugin. The first build also downloads kaiHEN's `main` branch:

```sh
make
```

The result is in `build/kaihen/plugins/sw2-webfile-manager/`. Copy that folder to `/kaihen/plugins/` on the SD card.

To build the HOME Menu NRO:

```sh
make launcher
```

The result is `build/sw2-webfile-manager.nro`. Copy it to `/switch/sw2-webfile-manager/` on the SD card, not to the plugins folder.

To test the server on your PC, with a C compiler and Python 3:

```sh
make test
```

## Documentation

| Document | What it covers |
| --- | --- |
| [HTTP API](docs/API.md) | Endpoints and `curl` examples, to use the file manager from a script |
| [Reference](docs/REFERENCE.md) | Safety rules, save access, network recovery, logs |
| [Specification](SPECIFICATIONS.md) | Goals for V1, including features that do not exist yet |
| [Design](DESIGN.md) | Technical choices and what remains to be checked |

## License

[GPL-2.0-only](LICENSE). The notifications come from [sw2-notify-lib](https://github.com/ItsNerisma/sw2-notify-lib), under the MIT license, with its own [third-party licenses](https://github.com/ItsNerisma/sw2-notify-lib/blob/master/THIRD_PARTY_LICENSES.md).
