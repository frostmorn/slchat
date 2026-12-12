/* people.h - the names we know, the friends list, who is in the region and where they gather */
#pragma once

#include "base/llsd.h"
#include "base/wire.h"
#include "session/client.h"

void known_add(Client* cl, const Uuid& id, const std::string& name);
void region_avatar_update(Client* cl, const Uuid& id, const std::string& name, const float pos[3]);

/* One friend as the various grids describe it.  online_known (optional) says whether the entry
 * carried an online flag at all. */
bool parse_friend_entry(const Val* b, Uuid* id_out, std::string* name_out, bool* online_out,
                        bool* online_known = NULL);
void friends_notify(Client* cl, Rd* r, bool online);        /* Online/OfflineNotification */

/* Add a friend, or update the one with this id: its online flag (when online_known) and its name
 * (unless it is only the uuid, a placeholder).  A friend with a zero id is always added. */
enum FriendChange { FRIEND_UNCHANGED, FRIEND_ADDED, FRIEND_UPDATED };
FriendChange friend_set(Client* cl, const Uuid& id, const std::string& name, bool online, bool online_known);
void load_friends(Client* cl);
void save_friends(Client* cl);

void compute_crowds(Client* cl);                            /* fills cl->crowds, densest first */
