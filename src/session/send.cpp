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

void send_im(Client* cl, const Uuid& to, const std::string& text, int dialog)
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
    put_uuid(b, uuid_xor(cl->agent_id, to));            /* p2p session id */
    put_u32(b, 0);                                      /* Timestamp */
    put_str1(b, cl->first + " " + cl->last);
    put_str2(b, utf8_trunc(text, CHAT_MAX_BYTES));
    put_u16(b, 1); put_u8(b, 0);                        /* empty binary bucket */
    put_u32(b, 0);                                      /* EstateBlock.EstateID */
    put_u8(b, 0);                                       /* MetaData: 0 blocks */
    send_msg(&cl->cur, MSG_ImprovedInstantMessage, b, true);
}

void send_chat_lines(Client* cl, const std::vector<std::string>& lines)
{
    std::vector<std::string> messages = pack_lines(lines, CHAT_MAX_BYTES);
    for (size_t i = 0; i < messages.size(); i++) send_chat(cl, messages[i], CHAT_NORMAL);
}

void send_attach(Client* cl, const Uuid& item_id)
{
    Buf b;
    agent_block(cl, b);
    put_uuid(b, item_id);
    put_uuid(b, cl->agent_id);                          /* OwnerID */
    put_u8(b, 0);                                       /* AttachmentPt: where the object says */
    for (int i = 0; i < 4; i++) put_u32(b, 0);          /* ItemFlags, GroupMask, EveryoneMask, NextOwnerMask */
    send_msg(&cl->cur, MSG_RezSingleAttachmentFromInv, b, true);
}

void send_detach(Client* cl, const Uuid& item_id)
{
    Buf b;
    put_uuid(b, cl->agent_id);
    put_uuid(b, item_id);
    send_msg(&cl->cur, MSG_DetachAttachmentIntoInv, b, true);
}
