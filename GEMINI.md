# slchat - Command-Line Minimal Client for Second Life

`slchat` is a lightweight, minimal C++ command-line client for the Second Life network, featuring ncurses UI, XML-RPC login, UDP packet handling, LLSD parsing, and event queue management.

---

## Architecture & Project Structure

- **`main.cpp`**: Entry point, command-line argument parsing, ncurses UI initialization and main event loop.
- **`client.cpp`**: Core Second Life client logic, including XML-RPC login, UDP circuit code establishment, packet transmission/reception, ping/ack management, chat routing, and event queues.
- **`util.cpp`**: Protocol helpers and utility functions:
  - MD5 hashing (RFC 1321)
  - Base64 encoding/decoding
  - UUID parsing, formatting, and XOR operations
  - Buffer reading/writing primitives (`Buf`, `Rd`) with endianness handling
  - Zerocode compression and decompression (`zero_encode`, `zero_decode`)
  - LLSD (Linden Lab Structured Data) XML parser (`llsd_parse`)
  - XML-RPC response parser (`xmlrpc_parse_response`)
- **`sl.h`**: Shared type definitions and function declarations (`Buf`, `Rd`, `Uuid`, `Val`, etc.).
- **`tests.cpp`**: Comprehensive unit test suite covering protocol helpers, parsers, codecs, and cryptographic primitives without network dependencies.
- **`fake_grid_test.py`**: Python-based mock grid/server test script.
- **`make.sh`**: Build script (`g++ main.cpp client.cpp util.cpp -I. -lcurl -lncurses -o slchat`).
- **`useful/`**: Reference files including `message_template.msg` (protocol message definitions) and helper scripts like `msg_template_to header.py`.

---

## Build & Test Workflows

### Building the Client
```sh
./make.sh
```
*Dependencies:* `libcurl`, `ncurses`, standard C++ compiler (`g++`).

### Running Unit Tests
Compile and run `tests.cpp`:
```sh
g++ tests.cpp util.cpp -I. -o tests && ./tests
```

### Running the Client
```sh
./slchat "Firstname Lastname"
```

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
1. **Enum Definition**: Define symbolic constants in `sl.h` (e.g., `enum AssetType { AT_TEXTURE = 0, AT_OBJECT = 6, ... }`).
2. **Global Static Array**: Declare a global static mapping array (e.g., `G_ASSET_TYPES`) pairing enum values with their string representations.
3. **Dispatcher Routine**: Implement a small dispatcher/lookup function that iterates over the mapping array to resolve values cleanly without bulky `switch` statements.

### Command Table & Dispatcher Pattern
For user slash-commands (e.g., `/ls`, `/cd`, `/tp`), follow this pattern:
1. **Command Structure**: Define a `CommandDef` struct pairing command names/aliases with usage strings and function pointer handlers (`void (*handler)(Client* cl, const std::string& arg)`).
2. **Static Command Table**: Declare a global static command table (`G_COMMANDS`) mapping all slash commands and their aliases to their respective handler functions.
3. **Tiny Dispatcher**: Implement a lightweight dispatcher (`client_command`) that parses the command verb and dispatches directly via the command table without large `if-else` chains.

### Subcommand Table & Dispatcher Pattern
For commands with subcommands (e.g., `/lmark add`, `/friend add`), follow the same structural convention recursively:
1. **Subcommand Structure**: Define a `SubCommandDef` struct pairing subcommand names/aliases with usage strings and handlers (`void (*handler)(Client* cl, const std::string& arg)`).
2. **Static Subcommand Table**: Declare a static subcommand table (e.g., `G_LMARK_SUBCOMMANDS`, `G_FRIEND_SUBCOMMANDS`) for each compound command.
3. **Subcommand Dispatcher**: Parse the subcommand verb and dispatch via the subcommand table to avoid nested `if-else` statements.

### Command-Dependent Autocompletion & Callback Pattern
For tab-completion of command arguments tailored to each command:
1. **Completion Callback Type**: Define `typedef std::vector<std::string> (*CompleteFn)(Client* cl, const std::string& arg_prefix);`.
2. **CommandDef Extension**: Include `CompleteFn complete` in `CommandDef` to attach command-specific candidate generators (e.g., `complete_landmark`, `complete_friend`, `complete_inventory_item`).
3. **Completion Dispatcher**: Implement `client_complete` in `client.cpp` which completes command verbs when before the first space, and dispatches to the matched command's `.complete` callback when completing arguments.
