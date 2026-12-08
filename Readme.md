# slchat

**slchat** is a small, terminal-based Second Life client written in C++. It connects directly to the Second Life grid and provides local chat, instant messages, teleporting, friend and landmark management, and basic inventory operations through a compact `ncurses` interface.

The project aims to keep the client lightweight and self-contained rather than reproduce the full Second Life Viewer.

## Features

- Second Life login over XML-RPC, including MFA challenges and Terms of Service acknowledgement.
- LLUDP circuit setup, packet encoding/decoding, acknowledgements, retransmission, and zerocoding.
- HTTP capability requests and LLSD event-queue processing.
- Local chat, whisper, shout, instant messages, and quick replies.
- Teleport to regions, coordinates, landmarks, home, or avatars; accept incoming teleport offers and send teleport requests.
- Nearby-avatar and avatar-density-cluster listings.
- Friend list management and online/offline notifications.
- Inventory browsing, item lookup, object attach/detach, and landmark discovery.
- Parcel media URL lookup.
- Command and argument tab completion, input history, and scrollback.
- File-based input/output pipes for external scripts and tools.

## Requirements

- Linux or another POSIX-like environment.
- A C++ compiler (the code uses C++11 features; `g++` is used by the supplied build script).
- `libcurl` development files.
- `ncurses` development files.

On Arch Linux, the required packages are typically:

```sh
sudo pacman -S gcc curl ncurses
```

## Build

From the project directory:

```sh
./make.sh
```

This produces the `slchat` executable in the current directory. The build script compiles the client from `main.cpp`, `core.cpp`, `net.cpp`, `inv.cpp`, `cmd.cpp`, and `util.cpp`, and links against `libcurl` and `ncurses`.

## Run

```sh
./slchat "First Last"
```

The account password is read from `SL_PASSWORD` if that environment variable is set. Otherwise, the client prompts for it without echoing the input. Avoid putting passwords directly on the command line.

```sh
SL_PASSWORD='your-password' ./slchat "First Last"
```

The environment-variable form may expose the value to processes or diagnostic tools that can inspect the environment. The interactive prompt is preferable for normal use.

### Options

| Option | Description |
|---|---|
| `--login-uri URL` | Use a custom login endpoint. |
| `--aditi` | Use the Aditi beta-grid login endpoint. |
| `--start S` | Starting location: `last`, `home`, or `uri:Region&x&y&z`. Default: `last`. |
| `--agree-tos` | Acknowledge the current Terms of Service or critical login message after reading it. |
| `--mfa-hash H` | Reuse an MFA hash issued by an earlier login, when accepted by the server. |
| `-v` | Enable verbose protocol and diagnostic logging. |
| `-h`, `--help` | Print command-line help. |

Example:

```sh
./slchat "First Last" --start home -v
```

If the login server requests an MFA token, the client prompts for it. If the server requires acceptance of updated terms or a critical message, read the message and restart with `--agree-tos`.

## Using the client

After login, the terminal displays the chat history and an input line. Type a message and press Enter to send it to local chat. Commands begin with `/`.

Useful keyboard controls:

| Key | Action |
|---|---|
| `Enter` | Send the current message or execute the command. |
| `Up` / `Down` | Browse input history. |
| `Left` / `Right` | Move the input cursor. |
| `Tab` | Complete a command or supported argument. |
| `Page Up` / `Page Down` | Scroll chat history. |
| `Ctrl+C` | Begin logout; a second interrupt exits immediately. |

Use `/help` inside the client for the built-in command summary.

### Chat and IM

| Command | Description |
|---|---|
| `message` | Send a normal local-chat message. |
| `/say TEXT` (`/s`) | Send normal local chat. |
| `/whisper TEXT` | Send whisper chat. |
| `/shout TEXT` | Send shout chat. |
| `/im WHO TEXT` | Send an instant message. `WHO` can be a UUID, a quoted name, or a name already seen in chat/IM. |
| `/r TEXT` | Reply to the most recent IM sender. |

Prefix a command with `//` to send its output to local chat instead of displaying it only in the terminal. For example, `//who`.

### Teleport and people

| Command | Description |
|---|---|
| `/tp REGION [X Y Z]` | Teleport to a region and optional coordinates. `Region/x/y/z` is also accepted. A saved landmark name can be used instead. |
| `/home` | Teleport home. |
| `/tpto WHO` | Teleport to an avatar's current region/location. |
| `/tprequest WHO` | Send an avatar a teleport request. |
| `/accept` | Accept the most recent teleport offer. |
| `/who` | List avatars seen by the client. |
| `/nearby [DIST]` | List avatars in the current region; default distance is 30 m, and `0` lists all known in-region avatars. |
| `/tpcrowd` | Teleport to the largest detected avatar-density cluster. |
| `/tpcrowdnext` | Teleport to the next detected cluster. |
| `/lscrowds` | List detected clusters and their members. |

### Friends

| Command | Description |
|---|---|
| `/friendlist` | List friends. |
| `/friend add WHO` | Add a friend. |
| `/friend remove WHO` | Remove a friend. |

`/friend`, `/friends`, and `/friendlist` are accepted as friend-list command names. Friend names and UUIDs are also used for tab completion where available.

### Landmarks and inventory

| Command | Description |
|---|---|
| `/lmark list` | List saved landmarks. |
| `/lmark add NAME [REGION/X/Y/Z]` | Save a landmark. If no location is supplied, the current location is used. |
| `/lmark remove NAME` | Remove a saved landmark. |
| `/lmark info NAME` | Show landmark details. |
| `/lmark fetch` | Fetch landmarks from inventory. |
| `/ls [PATH]` (`/lsinv`) | List inventory folder contents. |
| `/cd [PATH]` | Change the current inventory path. |
| `/objseek NAME` | Search inventory items and show their full paths. |
| `/attach NAME` | Attach an inventory object by name or full path. |
| `/detach NAME` | Detach an object by name or full path. |

### Region information and session

| Command | Description |
|---|---|
| `/where` | Show the current region and position. |
| `/parcelmedia` (`/media`) | Request the current parcel's media/music URL. |
| `/quit` (`/exit`) | Log out and exit. |

## External scripting interface

While connected, the client creates two per-avatar files in `/tmp` (spaces and dots in the avatar name are replaced with underscores):

- `/tmp/slpipein_First_Last` — input drop file. Write newline-terminated chat messages or slash-commands to this file; the client consumes the contents and empties it.
- `/tmp/slpipeout_First_Last` — output log. Lines displayed by the client are appended here, including chat and command output.

For example:

```sh
printf '%s\n' 'Hello from a script' '/where' > /tmp/slpipein_First_Last
```

Consecutive plain-text input lines are grouped into a multi-line chat message. Lines beginning with `/` are processed as commands. Input is checked during the normal client loop and is deferred while a teleport is in progress. An unfinished line is flushed after a short idle period, so writers may send data in chunks.

The pipe files are created with owner-only permissions where supported by the filesystem. Treat the output file as private: it can contain incoming IMs and other chat content. The input file is a drop box, not a durable queue; data is consumed and the file is truncated. External writers should serialize access and avoid writing while the client is consuming it.

## Local data

The client stores its friend list and saved landmarks under `~/.slchat/`:

- `slchat_friends.txt`
- `slchat_landmarks.txt`

These files are loaded at startup and updated as friend/landmark data changes. They are plain-text files and can be backed up or edited manually.

## Tests

`tests.cpp` exercises protocol and utility code without connecting to a grid. Build and run it with:

```sh
g++ -std=c++11 tests.cpp core.cpp net.cpp inv.cpp cmd.cpp util.cpp -I. -lcurl -o tests
./tests
```

A successful run prints:

```text
all tests passed
```

The test executable does not need the `ncurses` library because it does not include the terminal UI entry point in `main.cpp`.

## Project layout

| File | Responsibility |
|---|---|
| `main.cpp` | CLI options, password/MFA prompts, `ncurses` interface, keyboard input, and main loop. |
| `core.cpp`, `core.h` | Login, client lifecycle, timers, logout, output handling, and external pipe interface. |
| `net.cpp`, `net.h` | LLUDP circuits and packets, HTTP capability requests, event queue, chat/IM transport, and teleport networking. |
| `inv.cpp`, `inv.h` | Inventory capability crawling and landmark extraction. |
| `cmd.cpp`, `cmd.h` | Slash-command handlers, friend/landmark persistence, inventory commands, and tab completion. |
| `util.cpp`, `sl.h` | Shared types, protocol buffers, UUID and encoding helpers, LLSD/XML-RPC parsing, and common declarations. |
| `message_template.h` | Message IDs and names used by the Second Life message protocol. |
| `tests.cpp` | Offline tests for protocol helpers and parsers. |
| `fake_grid_test.py` | Python mock-grid test/support script. |
| `useful/` | Message-template reference data and conversion helper. |
| `make.sh` | Build command for the client. |

## Scope and limitations

`slchat` is a minimal client, not a replacement for the official Viewer. Its available features are limited to the protocol messages, capabilities, and viewer-side behaviors implemented in this codebase. It does not provide 3D rendering, a graphical world interface, or the full range of Second Life features. Grid behavior and server-side requirements may change over time.

Contributions and bug reports are welcome. When reporting a protocol issue, include the grid (Agni/Aditi/custom), the relevant command or action, and output from `-v` with credentials and private chat content removed.
