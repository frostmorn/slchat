/* send.h - the messages we send to the sim: chat, IM, agent updates, the circuit handshake */
#pragma once

#include "session/client.h"

void agent_block(Client* cl, Buf& b);                      /* AgentID + SessionID: the start of most bodies */
void send_handshake(Client* cl, Circuit* c);               /* UseCircuitCode, CompleteAgentMovement, AgentUpdate */
void send_agent_update(Client* cl, Circuit* c);
void send_throttle(Client* cl, Circuit* c);
enum { CHAT_MAX_BYTES = 1023 };            /* the most text one chat message or IM carries */

void send_chat(Client* cl, const std::string& text, int type);      /* on channel 0 */
void send_chat_lines(Client* cl, const std::vector<std::string>& lines);   /* local chat, packed: see pack_lines */
void send_im(Client* cl, const Uuid& to, const std::string& text, int dialog = 0 /* IM_NOTHING_SPECIAL */);
/* an IM with the session/transaction id and binary bucket of its dialog (send_im: the p2p session, no bucket) */
void send_im_ex(Client* cl, const Uuid& to, const std::string& text, int dialog, const Uuid& id, const Buf& bucket);

/* what is done with inventory items (the item must be one of ours, as the inventory crawl knows it) */
void send_attach(Client* cl, const InventoryItem& item, int point);   /* RezSingleAttachmentFromInv: wear it; point 0 = where it says */
void send_detach(Client* cl, const Uuid& item_id);         /* DetachAttachmentIntoInv: take it off again */
void send_give_item(Client* cl, const Uuid& to, const InventoryItem& item);   /* an inventory offer, IM_INVENTORY_OFFERED */
void send_move_item(Client* cl, const Uuid& item_id, const Uuid& folder_id);  /* MoveInventoryItem */
void send_purge_item(Client* cl, const Uuid& item_id);     /* RemoveInventoryItem: gone for good */
