/* invcmd.h - /inv: the inventory, and what is done with its items.
 *
 * /inv is about what you own or can reach in your inventory, including the actions that put an
 * item into the world (rez, attach).  /obj is about objects that are already there; /obj take is
 * what brings one back.  See docs/commands.md. */
#pragma once

#include "app/cmd.h"

void cmd_inv(Client* cl, const std::string& arg);

/* the table, for /help and completion (cmd.cpp lists /inv with the other commands) */
extern const SubCommandDef G_INV_SUBCOMMANDS[];
extern const size_t        G_INV_SUBCOMMANDS_COUNT;
