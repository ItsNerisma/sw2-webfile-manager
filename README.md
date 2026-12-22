<p align="center">
  <img src="launcher/icon.jpg" width="128" alt="WebFile Manager icon">
</p>

<h1 align="center">sw2-webfile-manager</h1>

<p align="center">Manage your Nintendo Switch 2 files from any browser on your network.</p>

The console runs a small web server. Open its address on a phone or computer to
browse the SD card and game saves. There is nothing to install on that device,
and no Internet access is needed.

## Features

- **Transfer**: drop files or whole folders onto the page, download files one by one
- **Organize**: create folders, rename, move and delete, with multiple selection
- **Preview**: read text files and logs in the browser
- **Edit game saves**: browse saves by game and profile, then replace their files
- **Launch**: click an `.nso` on the SD card to start it on the console

## How it works

```
 Browser  ── HTTP :7777 ──▶  sw2-webfile-manager  ──▶  SD card and game saves
                                     │
                                     └── 127.0.0.1:6767 ──▶  CivSwitchNativeLoader
                                                             (launches .nso files)
```

The manager is a single NSO with the web page embedded in it.
[CivSwitchNativeLoader](https://github.com/ItsNerisma/CivSwitchNativeLoader)
starts it in the background, so nothing appears on the console screen.

## Quick start

You need devkitPro with devkitA64 and libounce, plus a `sw2-log-lib` checkout
next to this one.

1. Build `build/homebrew.nso`:

   ```sh
   make
   ```

2. With the loader running on the console, send the NSO from a
   CivSwitchNativeLoader checkout:

   ```sh
   npm run send-nso -- <path-to>/homebrew.nso <console-ip>
   ```

3. Open `http://<console-ip>:7777`.

If the page does not load, try `http://<console-ip>:7777/api/health`. If port
7777 is already taken, the server uses the next free one, up to 7780.

`make test` runs the tests on your computer, without a console.

## Before you use it

- **Use a trusted network only.** There is no password or encryption: anyone who
  can reach the server can read, change and delete the files it exposes.
- **Close the game before opening its save.** Save editing has only been tested
  on a computer so far, so try it on a save you can afford to lose.
- **Some files are protected.** `/main` and `/main.npdm` are read-only. In
  `/Nintendo`, only the album is listed, and its files cannot be downloaded.

## Learn more

- [Reference](docs/REFERENCE.md): HTTP API, safety rules, logs, updating a
  running manager, optional HOME Menu launcher
- [Specification](SPECIFICATIONS.md): goals for V1, including features not built yet
- [Design](DESIGN.md): technical choices

## License

GPL-2.0-only
