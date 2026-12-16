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
- Command aliases and an onload file of commands to run after login.
- Optional companion channels (`make IPC=1`): a Unix socket and named pipes for every script launch.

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

`make IPC=1` builds with the [companion channels](#companion-channels-ipc1). Switching `IPC` or the flags rebuilds everything, so give it on every `make` invocation that should keep it.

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

Use `/help` inside the client for the command summary, and `/help COMMAND` (for example `/help inv`) for a command's sub-commands. Commands have short names, and those that do several things take a Unix-style sub-command (`ls`, `rm`, `add`, `go`, `req`). The design and the older spellings that still work are in [docs/commands.md](docs/commands.md).

### Chat and IM

| Command | Description |
|---|---|
| `message` | Send a normal local-chat message. |
| `/chat say TEXT` | Send normal local chat. |
| `/chat whisper TEXT` | Send whisper chat. |
| `/chat shout TEXT` | Send shout chat. |
| `/im WHO TEXT` | Send an instant message. `WHO` can be a UUID, a quoted name, or a name already seen in chat/IM. |
| `/re TEXT` | Reply to the most recent IM sender. |

Prefix a command with `//` to send its output to local chat instead of displaying it only in the terminal. For example, `//who`.

### Teleport and people

| Command | Description |
|---|---|
| `/tp REGION [X Y Z]` | Teleport to a region and optional coordinates. `Region/x/y/z` is also accepted. A saved landmark name can be used instead. |
| `/tp region REGION [X Y Z]` | The same, for a region whose name starts like one of the sub-commands below. |
| `/tp to WHO` | Teleport to an avatar's current location in this region. |
| `/tp req WHO` | Send an avatar a teleport request. |
| `/tp accept` | Accept the most recent teleport offer. |
| `/tp home` | Teleport home. |
| `/who` | List avatars seen by the client. |
| `/near [DIST]` | List avatars in the current region; default distance is 30 m, and `0` lists all known in-region avatars. |
| `/crowd ls` | List detected avatar-density clusters and their members. |
| `/crowd go [INDEX]` | Teleport to cluster `INDEX` of that list; without one, to the largest. |
| `/crowd next` | Teleport to the next cluster. |

### Friends

| Command | Description |
|---|---|
| `/fr ls` | List friends and who is online (also a bare `/fr`). |
| `/fr add WHO` | Add a friend. |
| `/fr rm WHO` | Remove a friend. |

Friend names and UUIDs are also used for tab completion where available.

### Landmarks

| Command | Description |
|---|---|
| `/mark ls` | List saved landmarks (also a bare `/mark`). |
| `/mark add NAME [REGION/X/Y/Z]` | Save a landmark. If no location is supplied, the current location is used. |
| `/mark rm NAME` | Remove a saved landmark. |
| `/mark go NAME` | Teleport to a landmark. |
| `/mark info NAME` | Show landmark details. |
| `/mark fetch` | Fetch landmarks from inventory. |

### Inventory

`/inv` is about what you own, including the actions that put an item into the world. An `ITEM` is a name or a path (`/Objects/Red Cube`, or relative to the current folder); a name that several items share is refused, with their paths listed.

| Command | Description |
|---|---|
| `/inv ls [PATH]` | List inventory folder contents. |
| `/inv cd PATH` | Change the current inventory path. |
| `/inv find NAME` | Search inventory items and show their full paths. |
| `/inv rez ITEM [POSITION]` | Rez an inventory object at `POSITION` (`x y z` in the region; default 2 m ahead of you). |
| `/inv rez prim [SHAPE] [scale=S\|X,Y,Z] [material=NAME] [POSITION]` | Make a new prim: `box` (default), `cylinder`, `prism`, `sphere`, `torus`, `tube`, `ring`; 0.5 m wood unless told otherwise. |
| `/inv attach ITEM [POINT]` | Attach an inventory object. `POINT` is `chest`, `skull`, `left_hand`, ... or 1-55; by default where it was made for. |
| `/inv detach ITEM` | Detach an object. |
| `/inv give WHO ITEM` | Offer an item to an avatar. |
| `/inv rm ITEM` | Move an item to the Trash; an item already there is deleted for good. |

`/obj` (`ls`, `info`, `touch`, `sit`, `mv`, `take`, `rm`) is reserved for the objects already in the world and is not implemented yet. When the sim refuses a rez, it says so with an `[alert]` line.

### Aliases and onload

| Command | Description |
|---|---|
| `/alias` | List aliases. |
| `/alias NAME` | Show one. |
| `/alias NAME EXPANSION` | Define `/NAME`. The expansion is a command or a chat line; what follows `/NAME` is appended to it. |
| `/unalias NAME` | Remove one. |

Built-in commands cannot be redefined (the older spellings count). Aliases may use other aliases, up to eight deep.

`~/.slchat/onload` (or `onload.txt` if there is none) holds commands and chat lines, one per line, which run once after you arrive in the world. Blank lines and lines starting with `#` are skipped. A teleport in the file holds the following lines back until it is over. The file does not wait for the inventory to load, so `/inv attach` in it may not find its item yet.

### Region information and session

| Command | Description |
|---|---|
| `/loc` | Show the current region and position. |
| `/land media` | Request the current parcel's media/music URL. |
| `/scr NAME [ARGS]` | Run `~/.slchat/scripts/NAME` as a background job (see below). Bare `/scr` lists what could be run. |
| `/scr ls` / `/scr kill PID` / `/scr scan` | List the running scripts; stop one (a second kill is SIGKILL); look in the directory again. |
| `/help [COMMAND]` | The command summary, or one command's sub-commands. |
| `/quit` | Log out and exit. |

## External scripting interface

While connected, the client creates two per-avatar files in `/tmp` (spaces and dots in the avatar name are replaced with underscores):

- `/tmp/slpipein_First_Last` — input drop file. Write newline-terminated chat messages or slash-commands to this file; the client consumes the contents and empties it.
- `/tmp/slpipeout_First_Last` — output log. Lines displayed by the client are appended here, including chat and command output.

For example:

```sh
printf '%s\n' 'Hello from a script' '/loc' > /tmp/slpipein_First_Last
```

Consecutive plain-text input lines are grouped into a multi-line chat message. Lines beginning with `/` are processed as commands. Input is checked during the normal client loop and is deferred while a teleport is in progress, including the lines that follow a `/tp` in the same write. An unfinished line is flushed after a short idle period, so writers may send data in chunks.

The pipe files are created with owner-only permissions, and a file at either path that belongs to another user is refused. Treat the output file as private: it can contain incoming IMs and other chat content. The input file is a drop box, not a durable queue; data is consumed and the file is truncated. External writers should serialize access and avoid writing while the client is consuming it.

These two files are shared by everything that uses them. For channels that do not interfere, see below.

## Companion channels (`IPC=1`)

A channel is two named pipes and a Unix domain socket:

| Path | Direction |
|---|---|
| `/tmp/slpipein_[Script_]Avatar_<random>` | FIFO, companion to client: chat lines and slash-commands. |
| `/tmp/slpipeout_[Script_]Avatar_<random>` | FIFO, client to companion: displayed lines. |
| `/tmp/slsocket_[Script_]Avatar_<random>` | Socket, both directions, one JSON object per line. |

**Every `/scr` launch gets a channel of its own**, also when the same script runs twice. There is also one general channel (without `Script_`) for programs you start yourself; its paths are printed at login and listed by `/ipc`.

- Each channel has its own input queue, current inventory folder (`/inv cd`) and crowd list (`/crowd next`). The avatar itself, `/re` and teleports are shared by all.
- The output of a command goes to the channel that issued it, to the screen and to `slpipeout_First_Last`. Output of commands you type goes to no channel. Everything else (chat, IMs, notices) goes to all channels.
- A channel is removed when its script's main process exits. What the script sent just before is still run.
- Everything is owner-only (0600) and removed on `/quit`, Ctrl+C, SIGTERM and SIGHUP. A second Ctrl+C or a crash leaves the files in `/tmp`.
- On Linux a script gets SIGTERM if the client dies unexpectedly.

Scripts find their channel in `SL_PIPE_IN`, `SL_PIPE_OUT` and `SL_SOCKET`; they also get `SL_AVATAR_NAME`, `SL_AGENT_ID`, `SL_SESSION_ID` and `SL_CAPABILITIES_URI` (the region at launch; `state` frames carry the current one).

`SL_PIPE_OUT` is a pipe here, not a log file. Read it as a stream (`cat`, `while read -r line`); `tail -f` shows nothing and it cannot be re-read. Use one reader. If nobody reads, the oldest queued lines are dropped.

```bash
#!/usr/bin/env bash
# ~/.slchat/scripts/pong: answer IMs that say "ping"
while read -r line; do
    case "$line" in
        "[IM] "*": ping") echo "/re pong" > "$SL_PIPE_IN" ;;
    esac
done < "$SL_PIPE_OUT"
```

### Socket protocol

The client sends:

| `type` | Fields |
|---|---|
| `hello` | `protocol` (1), `avatar`, `agent_id`, `channel`. Sent on connect, followed by `state` and `avatars`. |
| `state` | `region`, `pos`, `in_world`, `teleport` (`idle`, `lookup`, `requested`, `arriving`), `capabilities_uri`, `capabilities`, `origin` (the region's corner in grid metres, `[x, y]`), `parcel` (the one you stand on: `local_id`, `voice`, `estate_voice`; absent until the sim has told). Sent on change. |
| `avatars` | `avatars`: `id`, `name`, `pos` of the others in the region. Sent on change. |
| `chat` | `from`, `from_id`, `source`, `volume`, `text`. |
| `im` | `from`, `from_id`, `kind` (`message`, `teleport_offer`, `teleport_request`, `object`, `notice`, `friend_request`, `group`), `text`. |
| `friend` | `id`, `name`, `online`. |
| `output` | `text`: the same lines as on `SL_PIPE_OUT`. |
| `done` | `id` of a `command` that has run. |
| `cap_result` | `id`, `cap`, `status`, and `body` (or `raw`, or `error`). |
| `command` | `text` typed by the user with `/ipc send <pid\|general> <text>`. Its meaning is up to the companion. |
| `shutdown` | `reason`: the client is leaving. |
| `error`, `dropped` | A frame was not understood; `count` frames were discarded because you read too slowly. |

The companion sends:

| `type` | Fields |
|---|---|
| `command` | `text` (as if typed), optional `id`. |
| `status` | `state`, `text`. Shown when it changes. |
| `peers` | `peers`: objects with `id`, `name`, `state`. The full list each time; shown by `/ipc`. |
| `cap` | `cap`, `id`, and `body` (JSON, sent as LLSD) or `llsd` (a raw LLSD document). |

`cap` requests are limited to `ParcelVoiceInfoRequest`, `ProvisionVoiceAccountRequest` and `VoiceSignalingRequest`. The client only relays the signalling; it does no voice or audio itself.

A process connected to a socket can do anything you can type, so treat access to these paths like access to your session.

## Local data

The client keeps its data under `~/.slchat/` (owner-only):

- `slchat_friends.txt`
- `slchat_landmarks.txt`
- `slchat_aliases.txt`
- `onload` / `onload.txt` (written by you)

These files are loaded at startup, and the first three are updated as their data changes. They are plain-text files and can be backed up or edited manually.

## Tests

| Command | What it runs |
|---|---|
| `make tests` | Everything below except `check` and `coverage`. |
| `make unit` | The unit tests (`tests/unit/`). They need no network and no `ncurses`. Most drive the real client code through a fake simulator: a loopback UDP socket that feeds packets to the client and decodes what it sends back. `build/unit-tests [-v] [name]` runs them directly, or only those whose name contains `name`. |
| `make e2e` | The end-to-end tests (`tests/e2e/`): the real `slchat` binary against a fake grid written in Python (login, circuits, capabilities, teleports, chat, scripts). |
| `make ipc-test` | Builds with `IPC=1` and runs `tools/ipc_test.py`: the companion channels against a minimal fake grid. It does not need `tests/`. |
| `make check` | Checks that the source layers only depend downwards (see below). |
| `make coverage` | Line coverage of `src/` by all the tests. |

A test for a known bug is declared with `TEST_XFAIL` in place of `TEST`: it is reported but does not fail the run, and it fails once the bug is fixed, as a reminder to change it to `TEST`.

The fake grid is written from the protocol description and the viewer sources: it shows that the client agrees with that reading, not that a real grid does. A run against OpenSim or Aditi is still needed after protocol changes.

## Project layout

The sources are in four layers under `src/`, listed here from the bottom up. A file may include headers of its own layer and of layers earlier in the table, never of later ones (`make check` enforces it).

| Layer | File | Responsibility |
|---|---|---|
| `base/` | `util` | Time and string helpers, line splitting, the `~/.slchat` path. |
| | `uuid`, `codec`, `wire` | UUIDs, md5 and base64, little-endian message bodies and zerocoding. |
| | `xml`, `llsd`, `json` | A small XML parser; LLSD and XML-RPC values and parsers, the LLSD writer; JSON. |
| | `output` | `say_line()`: everything the client says goes through it (screen, `//` capture, pipe log). |
| `proto/` | `message_template.h` | Message IDs and names (generated by `tools/msg_template_to_header.py`). |
| | `protocol` | Packet flags, chat types, IM dialogs, asset types, permission bits, attachment points, prim shapes and materials. |
| | `circuit` | One UDP circuit: sequence numbers, acknowledgements, resends, packet framing. It does not know what a message means. |
| | `http` | Asynchronous requests on one `curl_multi` with a completion callback per request; the blocking login POST. |
| | `ipc` | One companion channel: FIFOs, Unix socket, line framing, bounded queues (`IPC=1`). |
| `session/` | `client.h` | The state of a session (`Client`) and its record types. |
| | `login` | XML-RPC login. |
| | `send`, `recv` | Messages to the sim; reading a circuit and acting on each message. |
| | `rez` | `/inv rez`: rez an inventory object (`RezObject`) or make a prim (`ObjectAdd`). |
| | `events` | Chat, IMs and friend presence as structured data (`IPC=1`). |
| | `caps` | Seed capability, event queue, friends, display-name and voice capabilities. |
| | `teleport`, `parcel` | The teleport state machine; `/land media`. |
| | `people`, `landmarks`, `inv` | Known names, friends, region avatars and crowds; saved landmarks; the inventory crawl and path lookup. |
| `app/` | `cmd`, `invcmd` | Slash commands (the command and sub-command tables, `/help`, tab completion); `/inv`. |
| | `scripts`, `pipes` | `/scr` background jobs; the `slpipein`/`slpipeout` drop boxes. |
| | `aliases` | `/alias`. |
| | `ipc` | Companion channels: routing, the socket protocol, `/ipc` (`IPC=1`). |
| | `core` | Session lifecycle: connect, tick, logout, shutdown. |
| | `ui`, `main` | The `ncurses` interface; options, login, and the main loop. |

Other directories: `tests/unit/`, `tests/e2e/`, and `tools/` (the message template and its converter, `coverage.py`, `check_layers.py`, `ipc_test.py`, `cmd_test.py`, `complete_test.cpp`).

## Scope and limitations

`slchat` is a minimal client, not a replacement for the official Viewer. Its available features are limited to the protocol messages, capabilities, and viewer-side behaviors implemented in this codebase. It does not provide 3D rendering, a graphical world interface, or the full range of Second Life features. Grid behavior and server-side requirements may change over time.

Contributions and bug reports are welcome. When reporting a protocol issue, include the grid (Agni/Aditi/custom), the relevant command or action, and output from `-v` with credentials and private chat content removed.
