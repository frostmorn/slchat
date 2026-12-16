# Command Specification & Design Philosophy

## Design Conventions
* **Short top-level names:** Keep root commands concise and easy to type (e.g., `/inv`, `/fr`, `/tp`).
* **Conventional Unix verbs:** Standardize subcommands using familiar CLI verbs rather than custom abbreviations:
  * `ls` instead of `list`
  * `rm` instead of `remove`
  * `add` instead of `create`
  * `req` instead of `request`
  * `go` instead of `teleport to`
  * `mv` for moving/renaming

---

## Core Architecture: `/inv` vs. `/obj`

A strict conceptual boundary separates asset management from in-world simulation entities:
* **`/inv` (Inventory):** Operations on assets you own or can access in your inventory—including actions that instantiate items into the world (e.g., `rez`, `attach`).
* **`/obj` (World Objects):** Operations on physical objects already existing within the simulator.

> **Implementation Note:** `/inv attach` and `/inv rez` should remain inventory actions internally, even though they spawn or modify entities in the virtual world. `/obj take` bridges the two by returning a world object back into inventory (permissions permitting).

---

## Command Reference

### Communication
| Command | Description |
| :--- | :--- |
| `/chat say TEXT` | Speak in normal local chat |
| `/chat whisper TEXT` | Whisper in local chat |
| `/chat shout TEXT` | Shout in local chat |
| `/im WHO TEXT` | Send an instant message to a user |
| `/re TEXT` | Reply to the last received instant message |

### Teleportation & Navigation
| Command | Description |
| :--- | :--- |
| `/tp REGION [X Y Z]` | Teleport to a region and optional coordinates |
| `/tp to WHO` | Teleport directly to a user |
| `/tp req WHO` | Request a teleport lure from a user |
| `/tp accept` | Accept a pending teleport offer/request |
| `/tp home` | Teleport to your home location |

### Crowd & Nearby Avatars
| Command | Description |
| :--- | :--- |
| `/crowd ls` | List avatars in the vicinity |
| `/crowd next` | Cycle to the next avatar in the list |
| `/crowd go INDEX` | Move/teleport to the avatar at `INDEX` |

### Friends
| Command | Description |
| :--- | :--- |
| `/fr ls` | List friends and online status |
| `/fr add WHO` | Send a friend request |
| `/fr rm WHO` | Remove a friend |

### Landmarks & Bookmarks
| Command | Description |
| :--- | :--- |
| `/mark ls` | List saved landmarks/bookmarks |
| `/mark add NAME` | Bookmark current location as `NAME` |
| `/mark rm NAME` | Delete bookmark `NAME` |
| `/mark go NAME` | Teleport to bookmark `NAME` |

### Inventory (`/inv`)
| Command | Description |
| :--- | :--- |
| `/inv ls [PATH]` | List inventory contents at `PATH` (or current directory) |
| `/inv cd PATH` | Change current inventory directory |
| `/inv find NAME` | Search inventory for `NAME` |
| `/inv rez ITEM [POSITION]` | Instantiate an inventory item into the world |
| `/inv attach ITEM [POINT]` | Attach an inventory item to an attachment point |
| `/inv detach ITEM` | Detach an active attachment |
| `/inv give WHO ITEM` | Give an inventory item to another user |
| `/inv rm ITEM` | Remove/delete an item from inventory |

### World Objects (`/obj` — Reserved / Planned)
| Command | Description |
| :--- | :--- |
| `/obj ls [DIST]` | List nearby objects in the world |
| `/obj info OBJECT` | Inspect object properties and permissions |
| `/obj touch OBJECT` | Trigger a touch interaction on an object |
| `/obj sit OBJECT` | Sit on an object |
| `/obj move OBJECT POSITION` | Reposition an object (permissions permitting) |
| `/obj take OBJECT` | Take an in-world object back into inventory |
| `/obj del OBJECT` | Delete an object from the world *(requires explicit confirmation)* |

### Environment & World Info
| Command | Description |
| :--- | :--- |
| `/loc` | Display current region and coordinates |
| `/near [DIST]` | Scan nearby environment within `DIST` |
| `/land media` | Inspect or control parcel media streams |

### System & Utility
| Command | Description |
| :--- | :--- |
| `/alias` | Manage command aliases |
| `/scr` | Manage or inspect scripts |
| `/ipc` | Inter-process communication controls |
| `/help` | Display command help |
| `/quit` | Disconnect and exit the client |
