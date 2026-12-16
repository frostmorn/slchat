#include "session/recv.h"

#include "base/output.h"
#include "base/util.h"
#include "proto/protocol.h"
#include "session/caps.h"
#include "session/events.h"
#include "session/parcel.h"
#include "session/people.h"
#include "session/send.h"
#include "session/teleport.h"

#include <arpa/inet.h>
#include <math.h>
#include <string.h>

static const char* chat_verb(int type)
{
    if (type == CHAT_WHISPER) return " whispers";
    if (type == CHAT_SHOUT)   return " shouts";
    return "";
}

/* The sim pings now and then: answer with the same PingID. */
static void on_ping_check(Circuit* c, Rd* r)
{
    Buf b;
    put_u8(b, rd_u8(r));
    send_msg(c, MSG_CompletePingCheck, b, false);
}

static void on_chat(Client* cl, Rd* r)
{
    std::string from = rd_str1(r);
    Uuid src = rd_uuid(r);
    rd_uuid(r);                                         /* owner */
    int stype = rd_u8(r), ctype = rd_u8(r);
    rd_u8(r);                                           /* audible */
    float p[3]; rd_vec3(r, p);
    std::string msg = rd_str2(r);
    if (r->err || msg.empty() || ctype == CHAT_START || ctype == CHAT_STOP) return;
    if (stype == 1) region_avatar_update(cl, src, from, p);
    event_chat(cl, src, from, stype, ctype, msg);
    if (msg.compare(0, 4, "/me ") == 0 && stype != 2)
        say_line("* %s %s", clean(from).c_str(), clean(msg.substr(4)).c_str());
    else
        say_line("[chat] %s%s%s: %s", stype == 2 ? "(object) " : "", clean(from).c_str(),
                 chat_verb(ctype), clean(msg).c_str());
}

static void on_im(Client* cl, Rd* r)
{
    Uuid from = rd_uuid(r);
    rd_uuid(r);                                         /* session id */
    rd_u8(r);                                           /* from group */
    rd_uuid(r);                                         /* to agent */
    rd_u32(r);                                          /* parent estate */
    rd_uuid(r);                                         /* region id */
    float p[3]; rd_vec3(r, p);
    rd_u8(r);                                           /* offline */
    int dialog = rd_u8(r);
    Uuid id = rd_uuid(r);
    rd_u32(r);                                          /* timestamp */
    std::string name = rd_str1(r);
    std::string msg  = rd_str2(r);
    if (r->err) return;

    known_add(cl, from, name);

    switch (dialog) {
    case IM_NOTHING_SPECIAL:
        cl->last_im_from = from; cl->have_last_im = true;
        say_line("[IM] %s: %s", clean(name).c_str(), clean(msg).c_str());
        event_im(cl, "message", from, name, msg);
        break;
    case IM_TYPING_START: case IM_TYPING_STOP:
        break;
    case IM_LURE_USER:
        cl->last_lure = id; cl->have_lure = true;
        say_line("[teleport offer] %s: %s   (type /accept to go)", clean(name).c_str(), clean(msg).c_str());
        event_im(cl, "teleport_offer", from, name, msg);
        break;
    case IM_TELEPORT_REQUEST:
        say_line("[teleport request] %s: %s", clean(name).c_str(), clean(msg).c_str());
        event_im(cl, "teleport_request", from, name, msg);
        break;
    case IM_FROM_TASK: case IM_FROM_TASK_AS_ALERT:
        say_line("[object IM] %s: %s", clean(name).c_str(), clean(msg).c_str());
        event_im(cl, "object", from, name, msg);
        break;
    case IM_MESSAGEBOX:
        say_line("[notice] %s", clean(msg).c_str());
        event_im(cl, "notice", from, name, msg);
        break;
    case IM_FRIENDSHIP_OFFERED:
        known_add(cl, from, name);
        say_line("[friend request] %s: %s (accepting is not supported)", clean(name).c_str(), clean(msg).c_str());
        event_im(cl, "friend_request", from, name, msg);
        break;
    case IM_SESSION_SEND:
        say_line("[group/conf] %s: %s", clean(name).c_str(), clean(msg).c_str());
        event_im(cl, "group", from, name, msg);
        break;
    default:
        VLOG(cl, "IM dialog %d from %s: %s", dialog, clean(name).c_str(), clean(msg).c_str());
    }
}

static void on_coarse_location(Client* cl, Rd* r)
{
    int loc_count = rd_u8(r);
    struct Loc { uint8_t x, y, z; };
    std::vector<Loc> locs;
    for (int i = 0; i < loc_count && !r->err; i++) {
        uint8_t x = rd_u8(r);
        uint8_t y = rd_u8(r);
        uint8_t z = rd_u8(r);
        locs.push_back({x, y, z});
    }
    int you_idx = (int)(int16_t)rd_u16(r);
    int prey_idx = (int)(int16_t)rd_u16(r);
    (void)prey_idx;
    int agent_count = rd_u8(r);

    std::vector<Uuid> current;
    std::vector<Loc> positions;

    for (int i = 0; i < agent_count && !r->err; i++) {
        Uuid id = rd_uuid(r);
        if (uuid_is_zero(id)) continue;
        Loc pos = {128, 128, 8};
        if (i < (int)locs.size()) {
          pos = locs[i];
        }
        current.push_back(id);
        positions.push_back(pos);
    } 
 
    if (r->err) return;

    if (you_idx >= 0 && you_idx < (int)locs.size()) {
        cl->pos[0] = (float)locs[you_idx].x;
        cl->pos[1] = (float)locs[you_idx].y;
        cl->pos[2] = (float)locs[you_idx].z * 4.0f;
    }

    // Remove avatars no longer present in this simulator snapshot.
    for (size_t i = 0; i < cl->region_avatars.size(); ) {
        bool present = uuid_in(current, cl->region_avatars[i].id);

        if (!present) {
            say_line("* %s left the region",
                     clean(cl->region_avatars[i].name).c_str());
            cl->region_avatars.erase(cl->region_avatars.begin() + (long)i);
       } else {
            i++;
        }
    }

    // Add new avatars and update existing positions.
    for (size_t i = 0; i < current.size(); i++) {
        Uuid id = current[i];
        if (!uuid_is_zero(cl->agent_id) && uuid_eq(id, cl->agent_id)) {
            if (you_idx < 0 || you_idx >= (int)locs.size()) {
                cl->pos[0] = (float)positions[i].x;
                cl->pos[1] = (float)positions[i].y;
                cl->pos[2] = (float)positions[i].z * 4.0f;
            }
            continue;
        }

        std::string name = uuid_str(id);

        // Prefer a previously resolved name.
        const Known* known = find_by_id(cl->known, id);
        if (known) name = known->name;

        float pos[3] = {
            (float)positions[i].x,
            (float)positions[i].y,
            (float)positions[i].z * 4.0f
        };

        region_avatar_update(cl, id, name, pos);
    }

    // Resolve names for newly discovered avatars.
    check_and_fetch_names(cl);
}

/* What the sim tells us when it refuses something - "no rezzing here" for one - and some other
 * notices.  Newer sims put the notice's name in AlertInfo (the viewer looks its text up in its own
 * tables), older ones the text in AlertData. */
static void on_alert(Client* cl, Rd* r)
{
    std::string text = rd_str1(r);
    if (!r->err && !text.empty()) say_line("[alert] %s", clean(text).c_str());
    int n = rd_u8(r);
    for (int i = 0; i < n && !r->err; i++) {
        std::string key = rd_str1(r);
        std::string params = rd_str1(r);
        if (r->err) break;
        say_line("[alert] %s", clean(key).c_str());
        VLOG(cl, "alert %s params: %s", clean(key).c_str(), clean(params).c_str());
    }
}

static void on_map_block(Client* cl, Rd* r)
{
    rd_uuid(r); rd_u32(r);
    int n = rd_u8(r);
    bool found = false;
    uint32_t fx = 0, fy = 0;
    std::string fname;
    for (int i = 0; i < n && !r->err; i++) {
        uint32_t x = rd_u16(r), y = rd_u16(r);
        std::string name = rd_str1(r);
        rd_u8(r); rd_u32(r); rd_u8(r); rd_u8(r); rd_uuid(r);
        if (r->err || name.empty()) continue;
        bool exact = lower(name) == lower(cl->tp_name);
        if (exact || !found) { found = true; fx = x; fy = y; fname = name; }
        if (exact) break;
    }
    if (cl->tp != TP_MAPLOOKUP) return;
    if (!found) { say_line("* region '%s' not found", clean(cl->tp_name).c_str()); tp_reset(cl); return; }
    uint64_t handle = ((uint64_t)(fx * 256u) << 32) | (uint64_t)(fy * 256u);
    say_line("* teleporting to %s (%u,%u)...", clean(fname).c_str(), fx, fy);
    send_tp_request(cl, handle);
}

static void handle_message(Client* cl, Circuit* c, uint32_t key, Rd* r)
{
    switch (key) {
    case MSG_PacketAck: {
        int n = rd_u8(r);
        for (int i = 0; i < n; i++) { uint32_t id = rd_u32(r); if (r->err) break; ack_remove(c, id); }
        break; }
    case MSG_StartPingCheck: {
        on_ping_check(c, r);
        break; }
    case MSG_RegionHandshake: {
        rd_u32(r); rd_u8(r);
        std::string name = rd_str1(r);
        if (!r->err) { c->sim_name = name; say_line("* region: %s", clean(name).c_str()); }
        Buf b; agent_block(cl, b); put_u32(b, 0);       /* RegionInfo.Flags */
        send_msg(c, MSG_RegionHandshakeReply, b, true);
        break; }
    case MSG_AgentMovementComplete: {
        rd_uuid(r); rd_uuid(r);
        float pos[3], look[3];
        rd_vec3(r, pos); rd_vec3(r, look);
        uint64_t handle = rd_u64(r);
        if (r->err) break;
        c->handle = handle;
        memcpy(cl->pos, pos, sizeof pos);
        cl->in_world = true;
        say_line("* in world at <%.0f, %.0f, %.0f>", pos[0], pos[1], pos[2]);
        if (c == &cl->nxt) tp_arrived(cl);
        else               send_throttle(cl, c);
        break; }
    case MSG_ChatFromSimulator:      on_chat(cl, r); break;
    case MSG_ImprovedInstantMessage: on_im(cl, r);   break;
    case MSG_CoarseLocationUpdate:   on_coarse_location(cl, r); break;
    case MSG_MapBlockReply:          on_map_block(cl, r); break;
    case MSG_TeleportStart:
        say_line("* teleport started");
        break;
    case MSG_TeleportFinish: {
        rd_uuid(r);                                     /* AgentID */
        rd_u32(r);                                      /* LocationID */
        uint32_t sim_ip = rd_u32(r);                    /* SimIP */
        uint16_t sim_port = rd_u16(r);                  /* SimPort */
        rd_u64(r);                                      /* RegionHandle */
        rd_u8(r);                                       /* SimAccess */
        rd_u32(r);                                      /* TeleportFlags */
        if (r->err) {
            say_line("* malformed TeleportFinish message");
            tp_reset(cl);
            break;
        }
        tp_connect_new_sim(cl, circuit_peer(&sim_ip, sim_port), "");
        break; }
    case MSG_TeleportProgress: {
        rd_uuid(r); rd_u32(r);
        std::string m = rd_str1(r);
        if (!r->err) say_line("* teleport: %s", clean(m).c_str());
        break; }
    case MSG_TeleportFailed: {
        rd_uuid(r);
        std::string m = rd_str1(r);
        say_line("* teleport failed: %s", clean(m).c_str());
        tp_reset(cl);
        break; }
    case MSG_TeleportLocal: {
        rd_uuid(r); rd_u32(r);
        float pos[3]; rd_vec3(r, pos);
        if (!r->err) memcpy(cl->pos, pos, sizeof pos);
        say_line("* teleported within the region to <%.0f, %.0f, %.0f>", cl->pos[0], cl->pos[1], cl->pos[2]);
        tp_reset(cl);
        break; }
    case MSG_KickUser: {
        rd_u32(r); rd_u16(r); rd_uuid(r); rd_uuid(r);
        std::string m = rd_str2(r);
        say_line("* kicked by the simulator: %s", clean(m).c_str());
        cl->done = true;
        break; }
    case MSG_LogoutReply:
        cl->done = true;
        break;
    case MSG_AlertMessage: on_alert(cl, r); break;
    case MSG_AgentAlertMessage: {
        rd_uuid(r);                                     /* AgentID */
        rd_u8(r);                                       /* Modal */
        std::string m = rd_str1(r);
        if (!r->err && !m.empty()) say_line("[alert] %s", clean(m).c_str());
        break; }
    case MSG_OnlineNotification:  friends_notify(cl, r, true);  break;
    case MSG_OfflineNotification: friends_notify(cl, r, false); break;
    case MSG_ParcelProperties: {
        /* UDP is deprecated for this one, but OpenSim and old sims still use it */
        int32_t result = (int32_t)rd_u32(r);
        int32_t seq = (int32_t)rd_u32(r);
        rd_u8(r);                                       /* SnapSelection */
        rd_skip(r, 3 * 4);                              /* Self/Other/PublicCount */
        int32_t local_id = (int32_t)rd_u32(r);
        rd_skip(r, 16 + 1 + 4 + 4 + 4 + 4 + 12 + 12);   /* OwnerID .. AABBMax */
        rd_skip(r, rd_u16(r));                          /* Bitmap */
        rd_skip(r, 4 + 1 + 8 * 4 + 4 + 4);              /* Area .. OtherCleanTime */
        uint32_t flags = rd_u32(r);                     /* ParcelFlags */
        rd_skip(r, 4);                                  /* SalePrice */
        std::string name = rd_str1(r);
        rd_str1(r);                                     /* Desc */
        std::string music = rd_str1(r);
        std::string media = rd_str1(r);
        if (!r->err) on_parcel_properties(cl, result, seq, local_id, flags, name, music, media);
        break; }
    default:
        VLOG(cl, "unhandled message %08x %s", key, message_name(key));
    }
}

void client_recv(Client* cl, Circuit* c)
{
    Message m;
    for (int i = 0; i < 500 && c->open; i++) {          /* a handler may close the circuit (teleport) */
        int got = circuit_recv(c, &m);
        if (got == CIRC_EMPTY) break;
        if (got != CIRC_MESSAGE) continue;
        Rd r;
        rd_init(&r, m.body.data(), m.body.size());
        handle_message(cl, c, m.key, &r);
    }
}
