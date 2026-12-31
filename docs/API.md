# HTTP API

Everything the web page does goes through this API, so you can do the same from a script. It listens on port 7777, without a password: use it only on a network you trust.

The examples use `192.168.1.20` as the console's address.

## Try it

List a folder:

```sh
curl 'http://192.168.1.20:7777/api/list?path=/switch'
```

```json
{
  "volumeId": "sd",
  "path": "/switch",
  "canCreate": true,
  "canWrite": true,
  "entries": [
    {
      "name": "notes.txt",
      "type": "file",
      "size": 3,
      "canWrite": true,
      "canDownload": true,
      "canView": true,
      "created": 1798460115,
      "modified": 1798460115,
      "accessed": 1798460115
    }
  ],
  "truncated": false
}
```

Send a file, replacing it if it already exists:

```sh
curl --data-binary @notes.txt 'http://192.168.1.20:7777/api/upload?path=/switch/notes.txt&overwrite=1'
```

Download a file:

```sh
curl -o notes.txt 'http://192.168.1.20:7777/api/download?path=/switch/notes.txt'
```

Download a folder as a ZIP:

```sh
curl -o switch.zip 'http://192.168.1.20:7777/api/archive?path=/switch'
```

Delete a file, or a folder and everything in it, without confirmation:

```sh
curl -X DELETE 'http://192.168.1.20:7777/api/file?path=/switch/notes.txt'
```

## Endpoints

| Request | Parameters | What it does |
| --- | --- | --- |
| `GET /api/health` | | Shows the server's state, version and port |
| `GET /api/volumes` | | Lists the locations, with their free space when known |
| `GET /api/list` | `path` | Lists a folder |
| `GET /api/download` | `path` | Downloads a file |
| `GET /api/text` | `path` | Returns the first 256 KiB of a UTF-8 text file |
| `GET /api/archive` | `path`, `check=1` to only check | Downloads a folder as a ZIP. With `check=1`, returns `{"bytes": …}`, the size of the ZIP |
| `POST /api/upload` | `path`, `overwrite=1` to replace | Writes the request body to a file |
| `POST /api/folder` | `path` | Creates a folder |
| `POST /api/rename` | `path`, `name` | Renames an entry within its folder |
| `POST /api/move` | `path`, `destination` | Moves an entry to an existing folder of the same location, without replacing anything |
| `DELETE /api/file` | `path` | Deletes a file, or a folder and its contents |
| `GET /api/saves/diagnostic` | | Lists the saves the console reports. See [Save access and diagnostics](REFERENCE.md#save-access-and-diagnostics) |

- **Paths** start with `/`. URL-encode special characters: a space becomes `%20`.
- **Uploads** need a `Content-Length` header, which curl adds for you. The destination folder must exist.
- **Times** are Unix timestamps in seconds, or `null` when unknown.
- **`truncated`** is `true` when a listing is incomplete. A listing holds up to 512 entries.
- **Folder ZIPs** store files without compression and hold up to 4096 files and folders, with 256 KiB of paths. They leave out what `/api/download` refuses. If a folder cannot be listed, nothing is sent. If a file cannot be read after the download has started, the response stops short of its `Content-Length`.

## Choose a location

Add `volume` to any request that takes a `path`. Without it, the request uses the SD card.

| `volume` | Location | Access |
| --- | --- | --- |
| `sd` | SD card | Read and write, except [protected files](REFERENCE.md#safety-rules-enforced-by-the-server) |
| `save` | Game saves | Read and write inside a profile |
| `internal`, `system`, `content-sys`, `content-user` | Internal storage | Read-only |

Save paths start with the game's application ID, then the profile ID. List `/` first, then use the names you get back. Each game has a `title` field with its name, left out when it is unknown. Listings inside a game have the same field next to `path`. Paths always use the ID:

```sh
curl 'http://192.168.1.20:7777/api/list?volume=save&path=/'
```

## Errors

An error comes with an HTTP status and a JSON body:

```json
{"error": {"code": "exists", "message": "The destination file already exists."}}
```

A `result` field is added when the console itself returned an error code.

| Status | Common cause |
| --- | --- |
| `400` | Invalid path or location |
| `403` | Read-only or protected location, or `/api/text` on a file that is not text |
| `404` | No such file, or the destination folder does not exist |
| `409` | The destination already exists |
| `413` | The folder is too large for one ZIP |
| `503` | Location unavailable, or another transfer is running: try again later |
| `507` | Not enough free space |

Only one file transfer runs at a time. Listings and other short requests on the SD card still work during a transfer.
