# `slchat` Feature Implementation, Fix & Roadmap Specification

This document provides a comprehensive roadmap of features to be implemented, fixed, or verified in `slchat`, structured into clear implementation phases and architectural tiers in accordance with `Readme.md`.

---

## Roadmap Phasing & Architectural Tiers

- **Phase 1 (Core Foundation & Protocol - Sections 1-3)**: Establishes XML-RPC authentication, secure credential handling, LLUDP circuit setup, packet codecs, zerocoding, acknowledgments, HTTP capabilities, and event queue polling.
- **Phase 2 (Core Client Features & Scripting - Sections 4-8)**: Encompasses local chat, IMs, quick replies, teleportation, regional navigation, friend management, inventory/landmark operations, and file-based external scripting (`/tmp/slpipein_*`). *Sections 1 through 8 form the main core application of `slchat`.*
- **Phase 3 (Advanced IPC & Companion Architecture - Section 9)**: Provides Unix Domain Sockets (`AF_UNIX`), NDJSON framing, and process supervision. **This section is strictly optional and guarded by compile-time feature flags (e.g., `#ifdef SL_ENABLE_IPC`) and platform checks.**

---

## 1. Authentication & XML-RPC Login (`core.cpp`, `main.cpp`)

### Features & Requirements
- **XML-RPC Authentication**: Connect to Second Life login endpoints (`https://login.agni.lindenlab.com/cgi-bin/login.cgi` by default).
- **Custom Endpoints & Grids**: Support custom login URIs (`--login-uri URL`) and the Aditi beta-grid (`--aditi`).
- **Secure Password Handling**: Read passwords securely from the `SL_PASSWORD` environment variable or prompt interactively without echoing input.
- **MFA Challenges**: Prompt the user for multi-factor authentication (MFA) tokens when requested by the login server; support reusing MFA hashes (`--mfa-hash H`).
- **Terms of Service (ToS)**: Detect critical login messages or updated ToS requirements and handle them via the `--agree-tos` flag.

### Implementation & Fix Guidelines (`core.cpp`, `main.cpp`)
- **HTTP Request**: Construct XML-RPC request payloads using `libcurl`, serializing agent name, password (MD5 hashed per SL protocol), and start location options (`--start last|home|uri:...`).
- **Error Parsing**: Parse XML-RPC response XML using `util.cpp`'s `xmlrpc_parse_response` helper. Catch authentication failures, MFA prompts, and ToS error codes cleanly.
- **Credential Safety**: Ensure passwords are never logged to output logs, verbose streams, or environment diagnostic dumps.

---

## 2. LLUDP Circuit & Packet Management (`net.cpp`, `util.cpp`)

### Features & Requirements
- **Circuit Code Establishment**: Secure UDP circuit handshake with the region simulator using agent ID, session ID, and circuit code from login.
- **Packet Codec & Zerocoding**: Encode and decode LLUDP packets, applying zerocoding (`zero_encode`/`zero_decode`) to compress sparse byte sequences.
- **Acknowledgments & Retransmissions**: Track packet sequence numbers (`Sequence`), send explicit packet ACKs, and retransmit unacknowledged reliable packets (`HeaderFlags::RELIABLE`).

### Implementation & Fix Guidelines (`net.cpp`, `util.cpp`)
- **Buffer Primitives**: Utilize `Buf` and `Rd` buffer reading/writing helpers in `util.cpp` with correct endianness handling.
- **Message Templates**: Reference `message_template.h` for message IDs, names, and field layouts.
- **Reliability Loop**: Implement a periodic timer in the main client event loop (`core.cpp`) to resend unacknowledged reliable packets and prune stale ACK history.

---

## 3. HTTP Capabilities & Event Queue (`net.cpp`, `inv.cpp`)

### Features & Requirements
- **Capability Bootstrap**: Extract capability URLs from login response capabilities map (`EventSeed`, `InventoryAPI`, `ParcelVoiceInfoRequest`, `ProvisionVoiceAccountRequest`, `VoiceSignalingRequest`, etc.).
- **LLSD Event Queue Polling**: Long-poll the `EventSeed` capabilities endpoint using HTTP GET requests and parse responses using the LLSD XML parser (`llsd_parse`).
- **Event Dispatching**: Route incoming events (chat, IM, teleports, friend updates, inventory notifications) to appropriate handlers.

### Implementation & Fix Guidelines (`net.cpp`, `inv.cpp`)
- **Non-Blocking Polling**: Execute capability requests and event queue polls asynchronously or via non-blocking timers so the `ncurses` UI remains responsive.
- **LLSD Parsing**: Ensure robust parsing of LLSD maps, arrays, strings, UUIDs, and binary blobs in `util.cpp`.

---

## 4. Chat, IM & Quick Replies (`cmd.cpp`, `net.cpp`, `core.cpp`)

### Features & Requirements
- **Chat Modes**: Support normal chat (`message`, `/say`, `/s`), whispers (`/whisper`), and shouts (`/shout`) across appropriate LLUDP channels (`CHAT_CHANNEL_NORMAL` or object/region channels).
- **Instant Messages (`/im`)**: Send and receive instant messages (`WHO TEXT`). Resolve `WHO` via UUID, quoted name, or names recently seen in chat/IM.
- **Quick Reply (`/r`)**: Instantly reply to the most recent IM sender.
- **Output Redirection (`//`)**: Prefix any command with `//` to route its output into local chat rather than terminal-only logs.

### Implementation & Fix Guidelines (`cmd.cpp`, `net.cpp`)
- **Command Dispatcher**: Implement slash-command parsing using the static command table pattern (`CommandDef` / `G_COMMANDS`).
- **IM State Tracking**: Maintain a session tracker in `Client` state (`core.h`) recording the last active IM sender UUID for `/r` replies.

---

## 5. Teleportation & Region Navigation (`cmd.cpp`, `net.cpp`)

### Features & Requirements
- **Teleport Commands**: Teleport to regions, coordinates, landmarks, or home (`/tp REGION [X Y Z]`, `/home`, `/tpto WHO`).
- **Teleport Offers**: Send teleport requests (`/tprequest WHO`) and accept incoming teleport offers (`/accept`).
- **Density & Crowd Listing**: List nearby avatars (`/nearby [DIST]`), list avatar density clusters (`/lscrowds`), and teleport to clusters (`/tpcrowd`, `/tpcrowdnext`).

### Implementation & Fix Guidelines (`cmd.cpp`, `net.cpp`)
- **Grid Location Parsing**: Parse region names and coordinates (`Region/x/y/z` or landmark names) into region request parameters.
- **Teleport Lock**: Defer external pipe inputs and UI background actions while a teleport sequence is actively in progress.

---

## 6. Friend Management & Notifications (`cmd.cpp`, `core.cpp`)

### Features & Requirements
- **Friend List Commands**: List friends (`/friendlist` / `/friend` / `/friends`), add friends (`/friend add WHO`), and remove friends (`/friend remove WHO`).
- **Persistence**: Store and load friend records directly on a server.
- **Presence Notifications**: Receive and display online/offline status notifications for friends.

### Implementation & Fix Guidelines (`cmd.cpp`)
- **Plain-Text Persistence**: Read and write `slchat_friends.txt` as simple newline-separated records at startup and upon mutation.
- **Name Resolution**: Support tab completion of friend names and UUIDs.

---

## 7. Inventory & Landmark Operations (`inv.cpp`, `cmd.cpp`, `util.cpp`)

### Features & Requirements
- **Inventory Browsing**: List folder contents (`/inv ls`), navigate folders (`/inv cd`), and search item paths (`/inv find NAME`).
- **Object Control**: Attach and detach inventory objects (`/attach NAME`, `/detach NAME`) by name or full path.
- **Landmark Management**: Save landmarks (`/lmark add NAME [REGION/X/Y/Z]`), list saved landmarks (`/lmark list`), remove landmarks (`/lmark remove`), show details (`/lmark info`), and fetch inventory landmarks (`/lmark fetch`).
- **Landmark Persistence**: Store landmarks directly on a server.

### Implementation & Fix Guidelines (`inv.cpp`, `cmd.cpp`)
- **Capability Crawling**: Use inventory capabilities (`InventoryAPI`) to fetch folder contents and item metadata asynchronously.
- **Path Resolution**: Resolve hierarchical inventory paths (e.g., `/My Inventory/Landmarks/...`) cleanly during `/inv ls`, `/inv cd`, and `/inv find`.

---

## 8. External Scripting Interface & Automation (`core.cpp`, `cmd.cpp`)

### Features & Requirements
- **Per-Avatar File Pipes**: Create and monitor per-avatar files in `/tmp`:
  - Input drop file: `/tmp/slpipein_First_Last`
  - Output log stream: `/tmp/slpipeout_First_Last`
- **Command Aliases**: Persistent custom command shortcuts stored in `~/.slchat/slchat_aliases.txt` and managed via `/alias NAME EXPANSION`.
- **Onload Startup Hook**: Automatically execute newline-separated commands from `$HOME/.slchat/onload` (or `$HOME/.slchat/onload.txt`) upon successful login/session establishment.

### Implementation & Fix Guidelines (`core.cpp`, `cmd.cpp`)
- **File Polling**: Check `/tmp/slpipein_*` during the main client loop; parse lines into chat messages or slash-commands, then truncate the file.
- **Security & Umask**: Create pipe files and local data directories (`~/.slchat/`) with strict owner-only permissions (`0600` / `0700`) to protect private chat logs and IM content.
- **Onload Dispatcher**: Sequentially feed commands from `$HOME/.slchat/onload` into the command dispatcher upon entering the main session state.

---

## 9. Generalized IPC & Companion Architecture (Unix Domain Sockets, JSON Framing) — *Optional / Compile-Time Guarded*

> **Note**: This section is guarded by compile-time feature flags (e.g., `#ifdef SL_ENABLE_IPC`) and platform-specific checks (`#ifdef __linux__`) so that the core client remains lightweight and portable without requiring advanced IPC infrastructure by default.

### Features & Requirements
- **Generalized IPC Architecture**:
  - **Unix Domain Sockets (`AF_UNIX`)**: High-frequency bidirectional streaming for telemetry, updates, and real-time state synchronization (`/tmp/slsocket_<Avatar>_<random>`).
  - **General and Per-Script Named Pipes (FIFOs)**: Input drop files (`/tmp/slpipein_<Avatar>_<random>` and `/tmp/slpipein_<Script>_<Avatar>_<random>`) and output logs (`/tmp/slpipeout_*`) for multi-script and external automation.
- **Environment Variable Bootstrap**: Export session parameters upon login/spawn:
  - `SL_AVATAR_NAME`, `SL_AGENT_ID`, `SL_SESSION_ID`, `SL_CAPABILITIES_URI`, `SL_SOCKET`, `SL_PIPE_IN`, `SL_PIPE_OUT`.
- **Unix Domain Socket Wire Protocol**: Newline-delimited JSON (NDJSON) or length-prefixed JSON frames over `SL_SOCKET`:
  - *Client -> Subprocess*: Telemetry data, control commands and capability signaling payloads (`ParcelVoiceInfoRequest`, `ProvisionVoiceAccountRequest`, `VoiceSignalingRequest` executed via `libcurl`).
  - *Subprocess -> Client*: State/status updates, participant/peer updates.

### Implementation & Fix Guidelines (`cmd.cpp`, `core.cpp`)
- **Compile-Time Feature Flag Guard**: Enclose all Unix domain socket and process supervision routines within `#ifdef SL_ENABLE_IPC`.
- **Strict Umask & Permissions**: Enforce `umask(0077)` prior to `socket()` / `bind()` / `mkfifo()` and execute explicit `chmod()` / `fchmod()` to guarantee strict `0700` / `0600` owner-only permissions.
- **Process Supervision**: Spawn child processes with Linux `prctl(PR_SET_PDEATHSIG, SIGTERM)` (guarded by `#ifdef __linux__`) so companions terminate automatically if `slchat` exits unexpectedly.
- **Graceful Teardown**: On `/quit` or SIGINT, send teardown notices over `SL_SOCKET`, clean up connections, and unlink socket/FIFO paths.
