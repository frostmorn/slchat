# slchat - Command-Line Minimal Client for Second Life

`slchat` is a lightweight, minimal C++ command-line client for the Second Life network, featuring ncurses UI, XML-RPC login, UDP packet handling, LLSD parsing, and event queue management.

---

## Architecture & Project Structure

The code is in four layers under `src/`, each only including its own layer and those before it in this list (`make check` enforces it):

- **`src/base/`**: no project dependencies. `util` (time, strings, `~/.slchat` path), `uuid`, `codec` (MD5, base64), `wire` (`Buf`/`Rd` little-endian buffers, zerocode decoding), `xml`, `llsd` (`Val`, LLSD and XML-RPC parsers, LLSD writer), `json`, `output` (`say_line`, `vlog`, the capture and tee hooks).
- **`src/proto/`**: the protocol. `message_template.h` (generated, `MSG_*`), `protocol` (flags, chat/IM/asset enums, `asset_type_name`), `circuit` (UDP circuit; `circuit_recv` returns decoded `Message`s), `http` (`curl_multi` requests with a per-request completion callback), `ipc` (companion FIFOs and Unix socket; transport only).
- **`src/session/`**: one session. `client.h` (`Client` and records), `login`, `send`, `recv` (message handlers), `caps` (seed, event queue, friends, names), `teleport`, `parcel`, `people`, `landmarks`, `inv`, `events` (structured events through the `Client::on_event` hook).
- **`src/app/`**: `cmd` (command table, help, completion), `invcmd` (`/inv`), `aliases`, `scripts`, `pipes`, `ipc` (companion channels), `core` (connect/tick/logout), `ui` (ncurses), `main`.
- **`tests/unit/`**: unit tests with a small harness (`TEST`, `CHECK`, `TEST_XFAIL`) and a fake simulator (`sim.h`) that drives `client_recv()` over loopback UDP. **`tests/e2e/`**: the real binary against a Python fake grid.
- **`tools/`**: `message_template.msg` with its converter, `coverage.py`, `check_layers.py`.

---

## Build & Test Workflows

```sh
make            # build ./slchat (needs libcurl and ncurses)
make tests      # unit tests + end-to-end tests
make unit       # unit tests only; build/unit-tests [-v] [name-substring] runs a subset
make e2e        # end-to-end tests against the fake grid
make IPC=1      # build with companion channels (-DSL_ENABLE_IPC)
make ipc-test   # end-to-end test of the channels (tools/ipc_test.py)
make check      # layer dependency check
make coverage   # line coverage of src/
make clean
```

Run the client with `./slchat "Firstname Lastname"`.

When you change behavior, add or adjust a test next to the code's area (`tests/unit/test_<area>.cpp`); a fix for a known bug turns its `TEST_XFAIL` into a `TEST`.

---

## RAG Usage & Accessing `rag/viewer`

The directory `rag/viewer` contains the source code of the official Second Life client (Viewer), serving as our reference Retrieval-Augmented Generation (RAG) corpus.

### Correct Way to Access and Query `rag/viewer`:
1. **Scope Search & Grep**: Always scope `grep_search` or `glob` queries specifically to `rag/viewer/...` when investigating official Linden Lab protocol specifications, packet structures, message templates, capability endpoints, or state machines.
2. **Protocol Cross-Referencing**:
   - For message definitions and packet flags, cross-reference against message template definitions (`message_template.msg` or viewer message system source files in `rag/viewer`).
   - For login sequence, XML-RPC authentication parameters, and event queue bootstrap, consult the viewer's login and capabilities modules in `rag/viewer`.
   - For UDP connection management, packet ACK handling, reliable packets, and zerocoding algorithms, inspect the viewer's network message system implementation in `rag/viewer`.
3. **Citation**: When implementing or debugging protocol features in `slchat`, cite relevant source files and paths within `rag/viewer` to justify architectural and packet layout decisions.

---

## Coding Conventions & Design Patterns

### Mapping and Enumeration Pattern
For protocol identifiers, asset types, or similar numeric-to-string/string-to-numeric mappings, follow this established pattern:
1. **Enum Definition**: Define symbolic constants in `src/proto/protocol.h` (e.g., `enum AssetType { AT_TEXTURE = 0, AT_OBJECT = 6, ... }`).
2. **Global Static Array**: Declare a global static mapping array in `protocol.cpp` (e.g., `G_ASSET_TYPES`) pairing enum values with their string representations.
3. **Dispatcher Routine**: Implement a small dispatcher/lookup function that iterates over the mapping array to resolve values cleanly without bulky `switch` statements.

### Command Table & Dispatcher Pattern
For user slash-commands (e.g., `/inv`, `/tp`, `/fr`), follow this pattern:
1. **Command Structure**: Define a `CommandDef` struct pairing command names with usage and help strings, function pointer handlers, a completer and (for compound commands) a sub-command table; a `help` of NULL marks an older spelling that still works but is neither listed nor completed (`void (*handler)(Client* cl, const std::string& arg)`).
2. **Static Command Table**: Declare a global static command table (`G_COMMANDS`) mapping all slash commands and their aliases to their respective handler functions.
3. **Tiny Dispatcher**: Implement a lightweight dispatcher (`client_command`) that parses the command verb and dispatches directly via the command table without large `if-else` chains.

### Subcommand Table & Dispatcher Pattern
For commands with subcommands (e.g., `/mark add`, `/fr add`, `/inv rez`), follow the same structural convention recursively:
1. **Subcommand Structure**: Define a `SubCommandDef` struct pairing subcommand names/aliases with usage and help strings, handlers and argument completers (`void (*handler)(Client* cl, const std::string& arg)`).
2. **Static Subcommand Table**: Declare a static subcommand table (e.g., `G_MARK_SUBCOMMANDS`, `G_FR_SUBCOMMANDS`, `G_INV_SUBCOMMANDS`) for each compound command.
3. **Subcommand Dispatcher**: Dispatch with `dispatch_subcommands` (or `run_subcommand`) via the subcommand table to avoid nested `if-else` statements. `/help` and `/help COMMAND` are generated from these tables.

### Command-Dependent Autocompletion & Callback Pattern
For tab-completion of command arguments tailored to each command:
1. **Completion Callback Type**: Define `typedef std::vector<std::string> (*CompleteFn)(Client* cl, const std::string& arg_prefix);`.
2. **CommandDef Extension**: Include `CompleteFn complete` in `CommandDef` to attach command-specific candidate generators (e.g., `complete_landmark`, `complete_friend`, `complete_inventory_item`).
3. **Completion Dispatcher**: Implement `client_complete` in `src/app/cmd.cpp` which completes command verbs when before the first space, and dispatches to the matched command's `.complete` callback (or, for a compound command, `complete_with_subcommands`) when completing arguments. A callback's candidates each complete the *whole* of `arg_prefix`; `client_complete` cuts them to the word being typed.

Command names and sub-commands follow `docs/command-specification.md`: short top-level names, Unix verbs (`ls`, `rm`, `add`, `go`, `req`, `mv`) for sub-commands, and `/inv` (what you own, including `rez` and `attach`) kept apart from `/obj` (what is already in the world). `docs/commands.md` says what is implemented.
