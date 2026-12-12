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
- `make` and a C++11 compiler (the Makefile uses `g++ -std=c++11`).
- `libcurl` development files.
- `ncurses` development files.
- Python 3, only to run the end-to-end tests.

On Arch Linux, the required packages are typically:

```sh
sudo pacman -S gcc curl ncurses
```

## Build

From the project directory:

```sh
make
```

This produces the `slchat` executable in the current directory (objects go to `build/`) and links against `libcurl` and `ncurses`. `make help` lists the other targets; `make clean` removes everything that was built. The compiler flags can be overridden, for example `make CXXFLAGS='-O0 -g'`.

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

| Command | What it runs |
|---|---|
| `make tests` | Everything below except `check` and `coverage`. |
| `make unit` | The unit tests (`tests/unit/`). They need no network and no `ncurses`. Most drive the real client code through a fake simulator: a loopback UDP socket that feeds packets to the client and decodes what it sends back. `build/unit-tests [-v] [name]` runs them directly, or only those whose name contains `name`. |
| `make e2e` | The end-to-end tests (`tests/e2e/`): the real `slchat` binary against a fake grid written in Python (login, circuits, capabilities, teleports, chat, scripts). |
| `make check` | Checks that the source layers only depend downwards (see below). |
| `make coverage` | Line coverage of `src/` by all the tests. |

A test for a known bug is declared with `TEST_XFAIL` in place of `TEST`: it is reported but does not fail the run, and it fails once the bug is fixed, as a reminder to change it to `TEST`.

The fake grid is written from the protocol description and the viewer sources: it shows that the client agrees with that reading, not that a real grid does. A run against OpenSim or Aditi is still needed after protocol changes.

## Project layout

The sources are in four layers under `src/`, listed here from the bottom up. A file may include headers of its own layer and of layers earlier in the table, never of later ones (`make check` enforces it).

| Layer | File | Responsibility |
|---|---|---|
| `base/` | `util` | Time and string helpers, the `~/.slchat` path. |
| | `uuid`, `codec`, `wire` | UUIDs, md5 and base64, little-endian message bodies and zerocoding. |
| | `xml`, `llsd` | A small XML parser; LLSD and XML-RPC values and parsers. |
| | `output` | `say_line()`: everything the client says goes through it (screen, `//` capture, pipe log). |
| `proto/` | `message_template.h` | Message IDs and names (generated by `tools/msg_template_to_header.py`). |
| | `protocol` | Packet flags, chat types, IM dialogs, asset types. |
| | `circuit` | One UDP circuit: sequence numbers, acknowledgements, resends, packet framing. It does not know what a message means. |
| | `http` | Asynchronous requests on one `curl_multi` with a completion callback per request; the blocking login POST. |
| `session/` | `client.h` | The state of a session (`Client`) and its record types. |
| | `login` | XML-RPC login. |
| | `send`, `recv` | Messages to the sim; reading a circuit and acting on each message. |
| | `caps` | Seed capability, event queue, friends and display-name capabilities. |
| | `teleport`, `parcel` | The teleport state machine; `/parcelmedia`. |
| | `people`, `landmarks`, `inv` | Known names, friends, region avatars and crowds; saved landmarks; the inventory crawl and path lookup. |
| `app/` | `cmd` | Slash commands, argument parsing, tab completion. |
| | `scripts`, `pipes` | `/script` background jobs; the `slpipein`/`slpipeout` drop boxes. |
| | `core` | Session lifecycle: connect, tick, logout, shutdown. |
| | `ui`, `main` | The `ncurses` interface; options, login, and the main loop. |

Other directories: `tests/unit/`, `tests/e2e/`, and `tools/` (the message template and its converter, `coverage.py`, `check_layers.py`).

## Scope and limitations

`slchat` is a minimal client, not a replacement for the official Viewer. Its available features are limited to the protocol messages, capabilities, and viewer-side behaviors implemented in this codebase. It does not provide 3D rendering, a graphical world interface, or the full range of Second Life features. Grid behavior and server-side requirements may change over time.

Contributions and bug reports are welcome. When reporting a protocol issue, include the grid (Agni/Aditi/custom), the relevant command or action, and output from `-v` with credentials and private chat content removed.
