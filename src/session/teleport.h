/* teleport.h - the teleport state machine: asking for one, and arriving on the new sim */
#pragma once

#include "base/llsd.h"
#include "session/client.h"

#include <netinet/in.h>

void tp_reset(Client* cl);                                 /* back to idle */
void send_tp_request(Client* cl, uint64_t handle);         /* ask for the teleport to cl->tp_pos on that region */
void start_teleport(Client* cl, const std::string& region, const float pos[3]);   /* look the region up, then go */
void start_landmark_teleport(Client* cl, const Uuid& asset_id, const std::string& name);

void teleport_home(Client* cl);                            /* /home */
void teleport_accept_lure(Client* cl);                     /* /accept: go where the last offer said */

/* TeleportFinish says which sim to go to, over the event queue (tp_finish_event) or over UDP
 * (read by recv, which calls tp_connect_new_sim itself).  The new sim then confirms with
 * AgentMovementComplete: tp_arrived. */
void tp_finish_event(Client* cl, const Val* info);
void tp_connect_new_sim(Client* cl, const struct sockaddr_in& peer, const std::string& seed_cap);
void tp_arrived(Client* cl);
