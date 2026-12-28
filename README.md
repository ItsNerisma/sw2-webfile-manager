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
- **Launch** (requires CivSwitchNativeLoader): start compatible `.nso` files from the SD card

## How it works

```
 Browser  ── HTTP :7777 ──▶  sw2-webfile-manager  ──▶  SD card and game saves
                                     │
                                     └── 127.0.0.1:6767 ──▶  CivSwitchNativeLoader
                                                             (launches .nso files)
```

kaiHEN starts the manager as a background plugin. The NSO embeds the web page.
Only the optional launch feature uses CivSwitchNativeLoader.

## Quick start

You need devkitA64, libounce, Git and a `sw2-log-lib` checkout next to this
one. The first build fetches [kaiHEN main](https://github.com/ouncebrew/kaihen/tree/main)
and builds its plugin runtime locally. `make update-kaihen` refreshes that
checkout and rebuilds the plugin.

1. Run `make` and copy the `build/kaihen/plugins/sw2-webfile-manager/` folder
   into `/kaihen/plugins/` on the SD card.
2. Start kaiHEN on a trusted network. The server starts automatically, without
   a password. Check `/kaihen/plugin-status.txt` for startup errors.
3. Open `http://<console-ip>:7777`.

To update, replace the file offline and restart kaiHEN. To disable the server,
create an empty `flags/manual.flag` in the plugin folder before the next start. Do not autostart the old loader copy too.

To open the same interface from the console's HOME Menu, run
`make launcher` and copy `build/sw2-webfile-manager.nro` to `/switch/webfile/`.
Opening the WebFile Manager title starts the system Web Applet on the
running manager; see [Reference](docs/REFERENCE.md#optional-home-menu-launcher).

If the page does not load, try `http://<console-ip>:7777/api/health`. If port
7777 is already taken, the server uses the next free one, up to 7780.

`make test` runs the tests on your computer, without a console.

## Before you use it

- **Use a trusted network only.** There is no password or encryption: anyone who
  can reach the server can read, change and delete the files it exposes.
- **Close the game before opening its save.** Save editing has only been tested
  on a computer so far, so try it on a save you can afford to lose.
- **Some files are protected.** `/kaihen`, `/main` and `/main.npdm` are read-only. In
  `/Nintendo`, only the album is listed, and its files cannot be downloaded.

## Learn more

- [Reference](docs/REFERENCE.md): HTTP API, safety rules, logs, updating a
  running manager, optional HOME Menu launcher
- [Specification](SPECIFICATIONS.md): goals for V1, including features not built yet
- [Design](DESIGN.md): technical choices

## License

GPL-2.0-only
