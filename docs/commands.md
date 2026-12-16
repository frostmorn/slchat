# Commands

What the command tree looks like and how it is implemented.  The design is in
[command-specification.md](command-specification.md); `/help` and `/help COMMAND` inside the client
are generated from the same tables the commands run from, so they cannot drift from the code.

## The tree

Short top-level names, conventional Unix verbs for sub-commands (`ls`, `rm`, `add`, `go`, `req`, `mv`):

| Command | Sub-commands |
|---|---|
| `/chat` | `say`, `whisper`, `shout` TEXT |
| `/im WHO TEXT`, `/re TEXT` | |
| `/tp REGION [X Y Z]` | `to WHO`, `req WHO`, `accept`, `home`, `region REGION [X Y Z]` |
| `/crowd` | `ls`, `next`, `go [INDEX]` |
| `/fr` | `ls`, `add WHO`, `rm WHO` |
| `/mark` | `ls`, `add NAME [Region/x/y/z]`, `rm NAME`, `go NAME`, `info NAME`, `fetch` |
| `/inv` | `ls [PATH]`, `cd PATH`, `find NAME`, `rez ITEM [POSITION]`, `attach ITEM [POINT]`, `detach ITEM`, `give WHO ITEM`, `rm ITEM` |
| `/obj` | reserved, see below |
| `/loc`, `/near [DIST]`, `/land media`, `/who` | |
| `/alias`, `/unalias`, `/scr`, `/ipc`, `/help`, `/quit` | |

A bare `/fr`, `/mark` or `/crowd` lists; a bare `/inv`, `/chat`, `/land` or `/obj` shows its sub-commands.

Decisions where the specification is silent or loose:

* **`/tp`**: `home` and `accept` are only the sub-commands when nothing follows them, so a region called
  "Home Sweet Home" still works; `to` and `req` always are, and `/tp region To The Moon` is the way
  to a region named like a sub-command.  `/tp NAME` still tries your saved landmarks first.
  `/tp to WHO` goes to an avatar in the current region, as `/tpto` did.
* **`/crowd`** works on the crowds (clusters of avatars) as before: `ls` numbers them, `go INDEX` teleports to
  the one numbered so, `go` alone to the densest, `next` to the next.
* **`/near`** is what `/nearby` was: the avatars around you.  It will also scan objects once `/obj` exists.
* **`/mark info` and `fetch`**, **`/who`** and **`/unalias`** are not in the specification; they were
  there before and nothing replaces them, so they stay.
* **`/obj`** is reserved: every verb of the specification is registered and says it is not implemented.
  The client does not track world objects yet (that needs the object update messages); until it
  does, `/inv rez` can only say that a rez was sent.

## Older names

They still work, so that scripts, `~/.slchat/onload` and habits do, but `/help` does not list them
and Tab does not offer them (`/help OLDNAME` says what replaced it).  They are the `legacy`
block at the end of `G_COMMANDS` in `src/app/cmd.cpp`; deleting an entry removes that name.
Note that a built-in name, old ones included, cannot be taken by an alias.

| Before | Now | | Before | Now |
|---|---|---|---|---|
| `/say`, `/s`, `/shout`, `/whisper` | `/chat say`, `shout`, `whisper` | | `/lmark`, `/landmarks` | `/mark` (`list`, `remove`, `del` as sub-commands too) |
| `/r` | `/re` | | `/ls`, `/lsinv` | `/inv ls` |
| `/tpto`, `/tprequest` | `/tp to`, `/tp req` | | `/cd` | `/inv cd` |
| `/accept`, `/home` | `/tp accept`, `/tp home` | | `/objseek` | `/inv find` |
| `/tpcrowd`, `/tpcrowdnext`, `/lscrowds` | `/crowd go`, `next`, `ls` | | `/attach`, `/detach` | `/inv attach`, `/inv detach` |
| `/friend`, `/friends`, `/friendlist` | `/fr` | | `/nearby`, `/where` | `/near`, `/loc` |
| `/parcelmedia`, `/media` | `/land media` | | `/script`, `/exit`, `/?` | `/scr`, `/quit`, `/help` |

`/scr list` is now `/scr ls` (`list` still works).

## `/inv rez`

```
/inv rez ITEM [POSITION]
/inv rez prim [SHAPE] [scale=SIZE | scale=X,Y,Z] [material=NAME] [POSITION]
```

**ITEM** is an inventory object, named by its name or its path (`/Objects/Red Cube`, or relative to the
current folder or the root, as for folders).  A name that more than one item has is refused, and the
paths are listed.  Only objects can be rezzed.  The item's rez is sent as `RezObject`, carrying the
item as the inventory crawl knows it (permissions, flags, sale info).  A no-copy object leaves the
inventory, and the command says so.  To rez an item that is itself called `prim`, give its path.

**POSITION** is region coordinates: `100 110 30`, `<100, 110, 30>`, `100,110,30` or `100/110/30`.
Without one, the object appears 2 m ahead of you (+X: the client never turns).  The raycast is bypassed,
so the object is put exactly there.

**`prim`** makes a new prim with `ObjectAdd`, a 0.5 m wooden box unless told otherwise:

| Option | Values |
|---|---|
| `SHAPE` | `box` (default), `cylinder`, `prism`, `sphere`, `torus`, `tube`, `ring` |
| `scale=` | one size for all axes, or `X,Y,Z`; each 0.01 to 64 m |
| `material=` | `stone`, `metal`, `glass`, `wood` (default), `flesh`, `plastic`, `rubber`, `light` |

The shapes are plain: uncut, untwisted, solid (a torus, tube and ring have the viewer's 0.25 hole).
Like `attach`, a prim is created even though it never was in the inventory: `/inv` is where
things that are *yours* start, `/obj` is for what is already in the world.

If the sim refuses (no rez rights on the parcel, say), it answers with an alert, which the client now
prints as `[alert] ...`.  Newer sims put the name of a notice there rather than its text.

## `/inv attach`, `give`, `rm`

* `attach ITEM [POINT]`: `POINT` is a name (`chest`, `skull`, `left_hand`, `right_upper_arm`,
  `hud_top_left`, ... `Left Hand` and `left-hand` also do) or a number 1-55.  Without one, the object goes where it was made for.
  (The old `/attach` sent a message without the item's name and description, which the template requires.)
* `give WHO ITEM`: an inventory offer, as the viewer makes one.  Needs the transfer permission.
* `rm ITEM`: moves the item to the Trash; an item already there is deleted for good.  Our copy of the
  inventory is changed at once, since the sim does not report such changes to us.

## For developers

* `src/app/cmd.cpp`: `G_COMMANDS` (`CommandDef`: name, usage, help, handler, completer, sub-command table),
  `/help`, completion.  `src/app/invcmd.cpp`: everything under `/inv`.
* A **sub-command table** (`SubCommandDef`) gives each entry its usage, one-line help and argument
  completer.  `dispatch_subcommands`, `complete_with_subcommands` and `say_subcommands` serve every
  compound command.
* A completer returns candidates that each complete **all** of what was typed after the command word, however
  many words that is; `client_complete` cuts them to the word being typed.  (So inventory names with blanks
  complete correctly: `/inv cd Body P` offers `Parts`.)
* `src/session/rez.cpp`: `send_rez_item`, `send_rez_prim`.  Prim shapes, materials and attachment points are
  in `src/proto/protocol.cpp`, as lookup tables.

Tests: `make cmd-test` (the command tree and the packets of rez, attach, give and rm against the fake grid
of `ipc_test.py`, every packet decoded against `tools/message_template.msg`), `make complete-test`
(tab completion), `make ipc-test` (as before), `make check` (layers).
