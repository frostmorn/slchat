#include "session/send.h"

#include "base/util.h"
#include "proto/protocol.h"

void agent_block(Client* cl, Buf& b)
{
    put_uuid(b, cl->agent_id);
    put_uuid(b, cl->session_id);
}

void send_agent_update(Client* cl, Circuit* c)
{
    Buf b;
    agent_block(cl, b);
    put_f32(b, 0); put_f32(b, 0); put_f32(b, 0);        /* body rotation (identity) */
    put_f32(b, 0); put_f32(b, 0); put_f32(b, 0);        /* head rotation */
    put_u8(b, 0);                                       /* state */
    put_vec3(b, cl->pos[0], cl->pos[1], cl->pos[2]);    /* camera center */
    put_vec3(b, 1, 0, 0); put_vec3(b, 0, 1, 0); put_vec3(b, 0, 0, 1);
    put_f32(b, 8.0f);                                   /* draw distance: keep it small */
    put_u32(b, 0);                                      /* control flags */
    put_u8(b, 0);                                       /* flags */
    send_msg(c, MSG_AgentUpdate, b, false);
}

void send_throttle(Client* cl, Circuit* c)
{
    /* resend, land, wind, cloud, task, texture, asset  (bits/second) */
    static const float th[7] = { 15000, 1000, 1000, 1000, 15000, 1000, 5000 };
    Buf b;
    agent_block(cl, b);
    put_u32(b, cl->circuit_code);
    put_u32(b, 0);                                      /* gen counter */
    put_u8(b, 28);
    for (int i = 0; i < 7; i++) put_f32(b, th[i]);
    send_msg(c, MSG_AgentThrottle, b, true);
}

void send_handshake(Client* cl, Circuit* c)
{
    Buf b;
    put_u32(b, cl->circuit_code);
    put_uuid(b, cl->session_id);
    put_uuid(b, cl->agent_id);
    send_msg(c, MSG_UseCircuitCode, b, true);

    Buf m;
    agent_block(cl, m);
    put_u32(m, cl->circuit_code);
    send_msg(c, MSG_CompleteAgentMovement, m, true);

    send_agent_update(cl, c);
}

void send_chat(Client* cl, const std::string& text, int type)
{
    Buf b;
    agent_block(cl, b);
    put_str2(b, utf8_trunc(text, CHAT_MAX_BYTES));
    put_u8(b, (uint8_t)type);
    put_u32(b, 0);                                      /* channel 0 = local chat */
    send_msg(&cl->cur, MSG_ChatFromViewer, b, true);
}

void send_im_ex(Client* cl, const Uuid& to, const std::string& text, int dialog, const Uuid& id, const Buf& bucket)
{
    Buf b;
    agent_block(cl, b);
    put_u8(b, 0);                                       /* FromGroup */
    put_uuid(b, to);
    put_u32(b, 0);                                      /* ParentEstateID */
    put_uuid(b, uuid_zero());                           /* RegionID */
    put_vec3(b, cl->pos[0], cl->pos[1], cl->pos[2]);
    put_u8(b, 0);                                       /* Offline */
    put_u8(b, (uint8_t)dialog);
    put_uuid(b, id);                                    /* session id, or the transaction of an offer */
    put_u32(b, 0);                                      /* Timestamp */
    put_str1(b, cl->first + " " + cl->last);
    put_str2(b, utf8_trunc(text, CHAT_MAX_BYTES));
    put_u16(b, (uint16_t)bucket.size());                /* BinaryBucket */
    b.insert(b.end(), bucket.begin(), bucket.end());
    put_u32(b, 0);                                      /* EstateBlock.EstateID */
    put_u8(b, 0);                                       /* MetaData: 0 blocks */
    send_msg(&cl->cur, MSG_ImprovedInstantMessage, b, true);
}

void send_im(Client* cl, const Uuid& to, const std::string& text, int dialog)
{
    Buf bucket(1, 0);                                   /* empty: one NUL */
    send_im_ex(cl, to, text, dialog, uuid_xor(cl->agent_id, to) /* p2p session id */, bucket);
}

void send_chat_lines(Client* cl, const std::vector<std::string>& lines)
{
    std::vector<std::string> messages = pack_lines(lines, CHAT_MAX_BYTES);
    for (size_t i = 0; i < messages.size(); i++) send_chat(cl, messages[i], CHAT_NORMAL);
}

void send_attach(Client* cl, const InventoryItem& item, int point)
{
    Buf b;
    agent_block(cl, b);
    put_uuid(b, item.id);
    put_uuid(b, cl->agent_id);                          /* OwnerID */
    put_u8(b, (uint8_t)point);                          /* AttachmentPt: 0 = where the object says */
    put_u32(b, item.flags);                             /* ItemFlags */
    put_u32(b, item.group_mask);
    put_u32(b, item.everyone_mask);
    put_u32(b, item.next_owner_mask);
    put_str1(b, item.name);
    put_str1(b, item.desc);
    send_msg(&cl->cur, MSG_RezSingleAttachmentFromInv, b, true);
}

void send_detach(Client* cl, const Uuid& item_id)
{
    Buf b;
    put_uuid(b, cl->agent_id);
    put_uuid(b, item_id);
    send_msg(&cl->cur, MSG_DetachAttachmentIntoInv, b, true);
}

void send_give_item(Client* cl, const Uuid& to, const InventoryItem& item)
{
    /* as the viewer offers one: the text is the item's name, the id a new transaction, and the
     * bucket the asset type followed by the item's id */
    Uuid transaction = uuid_zero();
    uuid_parse(random_hex(16).c_str(), &transaction);
    Buf bucket;
    put_u8(bucket, (uint8_t)item.type);
    put_uuid(bucket, item.id);
    send_im_ex(cl, to, item.name, IM_INVENTORY_OFFERED, transaction, bucket);
}

void send_move_item(Client* cl, const Uuid& item_id, const Uuid& folder_id)
{
    Buf b;
    agent_block(cl, b);
    put_u8(b, 0);                                       /* Stamp: keep the item's date */
    put_u8(b, 1);                                       /* InventoryData: one block */
    put_uuid(b, item_id);
    put_uuid(b, folder_id);
    put_str1(b, "");                                    /* NewName: unchanged */
    send_msg(&cl->cur, MSG_MoveInventoryItem, b, true);
}

void send_purge_item(Client* cl, const Uuid& item_id)
{
    Buf b;
    agent_block(cl, b);
    put_u8(b, 1);                                       /* InventoryData: one block */
    put_uuid(b, item_id);
    send_msg(&cl->cur, MSG_RemoveInventoryItem, b, true);
}
