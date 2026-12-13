#include "session/teleport.h"

#include "base/util.h"
#include "proto/protocol.h"
#include "session/caps.h"
#include "session/send.h"

#include <arpa/inet.h>
#include <string.h>

void tp_reset(Client* cl) { cl->tp = TP_IDLE; cl->tp_deadline = 0; }

/* A teleport may only start when none is running. */
static bool tp_refuse_if_busy(Client* cl)
{
    if (cl->tp == TP_IDLE) return false;
    say_line("* a teleport is already in progress");
    return true;
}

/* A request is on its way: wait for the sim's answer, for up to a minute. */
static void tp_request_sent(Client* cl)
{
    cl->tp = TP_REQUESTED;
    cl->tp_deadline = now_s() + 60;
}

void send_tp_request(Client* cl, uint64_t handle)
{
    Buf b;
    agent_block(cl, b);
    put_u64(b, handle);
    put_vec3(b, cl->tp_pos[0], cl->tp_pos[1], cl->tp_pos[2]);
    put_vec3(b, 0, 1, 0);
    send_msg(&cl->cur, MSG_TeleportLocationRequest, b, true);
    tp_request_sent(cl);
}

void start_teleport(Client* cl, const std::string& region, const float pos[3])
{
    if (tp_refuse_if_busy(cl)) return;
    cl->tp_name = region;
    memcpy(cl->tp_pos, pos, sizeof cl->tp_pos);
    cl->tp = TP_MAPLOOKUP;
    cl->tp_deadline = now_s() + 20;

    Buf b;
    agent_block(cl, b);
    put_u32(b, 2);                                      /* flags: layer */
    put_u32(b, 0);                                      /* estate id (sim fills) */
    put_u8(b, 0);                                       /* godlike */
    put_str1(b, region);
    send_msg(&cl->cur, MSG_MapNameRequest, b, true);
    say_line("* looking up region '%s'...", clean(region).c_str());
}

static void send_landmark_request(Client* cl, const Uuid& landmark)
{
    Buf b;
    agent_block(cl, b);
    put_uuid(b, landmark);
    send_msg(&cl->cur, MSG_TeleportLandmarkRequest, b, true);
    tp_request_sent(cl);
}

/* Teleport to a landmark from the inventory; the sim wants the landmark's asset id. */
void start_landmark_teleport(Client* cl, const Uuid& asset_id, const std::string& name)
{
    if (tp_refuse_if_busy(cl)) return;
    send_landmark_request(cl, asset_id);
    say_line("* teleporting to landmark '%s'...", clean(name).c_str());
}

void teleport_home(Client* cl)
{
    if (tp_refuse_if_busy(cl)) return;
    send_landmark_request(cl, uuid_zero());             /* the zero landmark is home */
    say_line("* teleporting home...");
}

void teleport_accept_lure(Client* cl)
{
    if (!cl->have_lure) { say_line("* no pending teleport offer"); return; }
    if (tp_refuse_if_busy(cl)) return;
    Buf b;
    agent_block(cl, b);
    put_uuid(b, cl->last_lure);
    put_u32(b, TELEPORT_VIA_LURE);
    send_msg(&cl->cur, MSG_TeleportLureRequest, b, true);
    cl->have_lure = false;
    tp_request_sent(cl);
    say_line("* accepting teleport offer...");
}

/* The sim told us where to go: open a circuit to it, drop the old sim's capabilities and start the
 * handshake there. */
void tp_connect_new_sim(Client* cl, const struct sockaddr_in& peer, const std::string& seed_cap)
{
    circuit_close(&cl->nxt);
    if (!circuit_init(&cl->nxt, &peer)) { say_line("* socket() failed"); tp_reset(cl); return; }
    cl->nxt.seed_cap = seed_cap;
    cl->nxt.verbose = cl->verbose;

    http_cancel(&cl->http, &cl->seed);
    cl->voice_caps.clear();                             /* they belong to the region we leave */
    cl->eq_url.clear();                                 /* old sim's queue is dead */
    http_cancel(&cl->http, &cl->eq);

    cl->tp = TP_ARRIVING;
    cl->tp_deadline = now_s() + 30;
    send_handshake(cl, &cl->nxt);
    say_line("* teleport: connecting to new region...");
}

/* TeleportFinish arrives on the event queue */
void tp_finish_event(Client* cl, const Val* info)
{
    const Val* ipv = val_get(info, "SimIP");
    std::string seed = val_str(val_get(info, "SeedCapability"));
    long port = (long)val_int(val_get(info, "SimPort"));
    if (!ipv || ipv->s.size() != 4 || port <= 0 || port > 65535) {
        say_line("* malformed TeleportFinish event");
        tp_reset(cl);
        return;
    }
    tp_connect_new_sim(cl, circuit_peer(ipv->s.data(), (uint16_t)port), seed);   /* the address is in network order */
}

void tp_arrived(Client* cl)
{
    circuit_close(&cl->cur);
    cl->cur = cl->nxt;
    cl->nxt = Circuit();
    cl->nxt.fd = -1;
    tp_reset(cl);
    send_throttle(cl, &cl->cur);
    cl->eq_have_ack = false;
    seed_fetch(cl, cl->cur.seed_cap);
    say_line("* teleport complete");
}
