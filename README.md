# Hack Juke

![HackJuke Banner](hackjuke-banner.jpeg)

A lightweight, zero-dependency C11/POSIX web server and web UI for controlling an [MPD (Music Player Daemon)](https://www.musicpd.org/) as a hackerspace jukebox.

All frontend assets (`index.html`, `style.css`, `app.js`, and `hackjuke-banner.jpeg`) are compiled directly into the `hackjuke` binary at build time so it can be deployed as a single self-contained executable.

## Features

- **Zero external libraries**: Built purely on standard C11 and POSIX sockets/pthreads.
- **Direct MPD protocol client**: Persistent thread-safe connection over TCP or Unix domain socket, optional password auth, and automatic reconnect on stale sockets.
- **Kiosk & mobile friendly UI**:
  - Live Now Playing status with smooth progress bar and clickable seek
  - Transport controls (Prev, Play/Pause, Stop, Next), volume slider, and Repeat / Random / Consume / Single toggles
  - Interactive playback queue (jump to track, reorder, remove, shuffle, clear, save as playlist)
  - Directory browser with breadcrumbs, folder queuing, live library search, and stored MPD playlists tab
  - MPD database rescan trigger
  - Custom color themes via built-in presets, live color picker (`localStorage`), or server-side `-c <file>` stylesheet (`/theme.css`)
  - Optional LAN-only control (`-L <cidr>`, `-X <proxy_cidr>`) with automatic read-only Spectator Mode for outside visitors

## Build

Requires `gcc` (or `clang`) and `make` on Linux/POSIX:

```sh
make
```

This produces a single `./hackjuke` binary. To install the binary and man page (`hackjuke.1`):

```sh
sudo make install
```

You can also view the man page directly from the repository:

```sh
man ./hackjuke.1
```

## Usage

```sh
./hackjuke [options]
```

Options:
- `-b <host>`: HTTP bind address (default: `0.0.0.0`)
- `-p <port>`: HTTP port (default: `8080`)
- `-H <host>`: MPD host or Unix socket path (default: `127.0.0.1` or `$MPD_HOST`)
- `-P <port>`: MPD port (default: `6600` or `$MPD_PORT`)
- `-a <pass>`: MPD password (also supports `password@host` in `$MPD_HOST`)
- `-c <file>`: Custom CSS theme file served at `/theme.css` (e.g. overriding `:root` CSS variables `--bg`, `--panel`, `--text`, `--accent`, `--danger`)
- `-L <cidr>`: Allow playback/queue control only from matching CIDR (repeatable; clients outside enter read-only Spectator Mode and receive `403` on `POST /api/*`)
- `-X <cidr>`: Trust `X-Forwarded-For` / `X-Real-IP` from matching reverse proxy CIDR (repeatable; fails closed if headers are missing, malformed, trusted-only, or disagree)
- `-A <host>`: Allow only matching HTTP `Host` headers (repeatable; defends against DNS rebinding)
- `-t <threads>`: HTTP worker thread count, `1..64` (default: `8`)
- `-h`: Show help

Example:

```sh
./hackjuke -b 0.0.0.0 -p 8080 -H 127.0.0.1 -P 6600
```

Example with LAN-only control behind a local reverse proxy (`jukebox.hackrva.org`):

```sh
./hackjuke -b 127.0.0.1 -p 8080 -L 192.168.1.0/24 -X 127.0.0.1
```

Then open `http://localhost:8080` in your browser.

## HTTP API

Read endpoints (`GET`, `Cache-Control: no-store`):
- `GET /api/status` — MPD connection state, `can_control` boolean, playback status, and current track
- `GET /api/queue` — Current playback queue
- `GET /api/browse?path=<dir>` — Subdirectories and files in MPD directory
- `GET /api/search?q=<query>` — Case-insensitive tag/file search returning matching albums/folders (`directories`) and tracks (`files`)
- `GET /api/playlists` — Saved MPD playlists
- `GET /api/playlists/tracks?name=<name>` — Tracks in a saved playlist

Control endpoints (`POST`, `application/x-www-form-urlencoded` or query params; requires a non-empty `X-Requested-With` header and enforces `Sec-Fetch-Site` / `Origin` CSRF checks):
- `POST /api/play` (`id=<songid>` optional)
- `POST /api/pause` (`state=0|1` optional, toggles if omitted)
- `POST /api/stop`
- `POST /api/next`
- `POST /api/prev`
- `POST /api/seek` (`time=<seconds>`)
- `POST /api/volume` (`vol=<0..100>`)
- `POST /api/mode` (`mode=repeat|random|consume|single&state=0|1`)
- `POST /api/queue/add` (`uri=<path>`, optional `play=1`)
- `POST /api/queue/delete` (`id=<songid>`)
- `POST /api/queue/move` (`id=<songid>&to=<pos>`)
- `POST /api/queue/clear`
- `POST /api/queue/shuffle`
- `POST /api/update`
- `POST /api/playlists/load` (`name=<name>`, optional `replace=1`)
- `POST /api/playlists/save` (`name=<name>`, optional `overwrite=1`)
- `POST /api/playlists/delete` (`name=<name>`)
- `POST /api/playlists/delete_track` (`name=<name>&pos=<index>`)

## Testing

Run unit tests and end-to-end integration tests (uses local `mpd`, `curl`, and `python3`):

```sh
make test
```

Run unit tests under AddressSanitizer + UndefinedBehaviorSanitizer:

```sh
make asan
```
