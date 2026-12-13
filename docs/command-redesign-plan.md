# `slchat` Command System Redesign Plan

This document outlines a comprehensive plan for restructuring, renaming, and standardizing the slash-command system in `slchat` to improve consistency, discoverability, and ergonomics.

---

## 1. Objectives & Principles

- **Namespacing & Hierarchy**: Group related actions under logical parent commands (e.g., `/tp`, `/friend`, `/landmark`) using subcommands rather than polluting the global command namespace with flat, concatenated verbs (`/tpto`, `/tprequest`, `/tpcrowd`).
- **Consistent Naming Conventions**: Adopt clear, predictable verb-noun and noun-verb patterns across all commands.
- **Alias Consolidation**: Establish a single canonical name for each command while maintaining legacy commands as backward-compatible aliases.
- **Improved Discoverability**: Enable unified help generation and subcommand usage messages.

---

## 2. Proposed Command Namespace Restructuring

### A. Teleportation & Navigation (`/tp`)
Consolidate fragmented navigation commands into a clean subcommand hierarchy under `/tp`.

| Current Command(s) | Proposed Command & Syntax | Description |
|---|---|---|
| `/tp <region> [x y z]` / `/tp <region>/x/y/z` | `/tp region <name> [x y z]` | Teleport to a region simulator and coordinates. |
| `/tp <landmark>` | `/tp landmark <name>` | Teleport to a saved landmark. |
| `/tpto <who>` | `/tp user <who>` | Teleport to an avatar's location. |
| `/tprequest <who>` | `/tp invite <who>` | Request teleport permission to an avatar. |
| `/tpcrowd`, `/tpcrowdnext`, `/lscrowds` | `/tp crowd [list \| next \| jump]` | List and navigate avatar density clusters. |
| `/home` | `/tp home` | Teleport to home location. |

### B. Social & Friend Management (`/friend`)
Eliminate overlapping primary names (`/friendlist`, `/friends`, `/friend`) in favor of a single canonical command.

| Current Command(s) | Proposed Command & Syntax | Description |
|---|---|---|
| `/friendlist`, `/friends`, `/friend` | `/friend` (Aliases: `/friends`, `/friendlist`) | Base friend management command. |
| *N/A (Subcommand)* | `/friend list` | List all friends and their online status. |
| *N/A (Subcommand)* | `/friend add <who>` | Add an avatar as a friend. |
| *N/A (Subcommand)* | `/friend remove <who>` | Remove an avatar from friends. |

### C. Landmark & Location Management (`/landmark`)
Resolve the naming mismatch between `/lmark` and `/landmarks`.

| Current Command(s) | Proposed Command & Syntax | Description |
|---|---|---|
| `/lmark`, `/landmarks` | `/landmark` (Aliases: `/lmark`, `/landmarks`) | Base landmark management command. |
| `/lmark list` | `/landmark list` | List saved landmarks. |
| `/lmark add <name> [...]` | `/landmark add <name> [region/x/y/z]` | Save current or specified location. |
| `/lmark remove <name>` | `/landmark remove <name>` | Delete a saved landmark. |
| `/lmark info`, `/lmark fetch` | `/landmark info <name>` | Fetch or display landmark details. |

### D. Inventory & Media Flat Commands
Streamline redundant single-word aliases.

| Current Command(s) | Proposed Canonical Command | Deprecated / Alias |
|---|---|---|
| `/ls`, `/lsinv` | `/ls` | `/lsinv` (Alias) |
| `/parcelmedia`, `/media` | `/media` | `/parcelmedia` (Alias) |
| `/quit`, `/exit` | `/quit` | `/exit` (Alias) |
| `/help`, `/?` | `/help` | `/?` (Alias) |

## 3. Implementation & Verification Roadmap

1. **Phase 1: Subcommand Table Expansion**: Update `src/app/cmd.cpp` to introduce expanded subcommand tables for `/tp` (`G_TP_SUBCOMMANDS`).
2. **Phase 2: Handler Refactoring**: Migrate legacy handlers (`cmd_tpto`, `cmd_tpcrowd`, etc.) into subcommand implementations under `cmd_tp`.
3. **Phase 3: Tab-Completion Updates**: Enhance `complete_landmark`, `complete_friend`, and new `complete_tp` completion callbacks to support the redesigned hierarchy.
4. **Phase 4: Testing & Validation**: Update unit tests in `tests/unit/test_cmd.cpp` (or corresponding unit tests) to verify both new canonical commands and legacy aliases.
