/* rez.h - putting things into the world: an inventory object, or a plain prim made on the spot */
#pragma once

#include "session/client.h"

/* A prim as ObjectAdd describes it.  Everything it does not name is a plain, solid, uncut shape. */
struct PrimSpec {
    PrimShape shape;
    int       material;
    float     scale[3];
};

/* a fresh PrimSpec of this shape: a 0.5 m wooden one, like the viewer's default */
PrimSpec prim_spec(const PrimShape& shape);

/* 2 m ahead of the avatar (the client never turns, so that is +X), kept inside the region */
void rez_default_position(const Client* cl, float pos[3]);

/* RezObject: rez an inventory object at pos (region coordinates).  The sim answers with the new
 * object, or an alert when it may not (see recv); a no-copy object leaves the inventory. */
void send_rez_item(Client* cl, const InventoryItem& item, const float pos[3]);

/* ObjectAdd: make a new prim at pos */
void send_rez_prim(Client* cl, const PrimSpec& spec, const float pos[3]);
