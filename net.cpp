#include "sl.h"
#include "core.h"
#include "net.h"
#include "inv.h"
#include "cmd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netdb.h>
#include <curl/curl.h>
#include <algorithm>

#define CHANNEL_NAME "slchat-c11"
#define CLIENT_VERSION "0.1.0"
#define MAX_PACKET 1200

static size_t wr_cb(char* p, size_t sz, size_t n, void* ud)
{
    std::string* s = (std::string*)ud;
    s->append(p, sz * n);
    return sz * n;
}

/* ================================================================== */
/* circuits: sockets, reliable send/ack                                */
/* ================================================================== */

static std::string to_hex(const uint8_t* d, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    std::string s;
    s.reserve(n * 3);
    for (size_t i = 0; i < n; i++) {
        unsigned char b = d[i];
        s.push_back(hex[b >> 4]);
        s.push_back(hex[b & 0x0f]);
        s.push_back(' ');
    }
    return s;
}

bool circuit_init(Circuit* c, const struct sockaddr_in* peer)
{
    bool v = c->open ? c->verbose : false;
    *c = Circuit();
    c->fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (c->fd < 0) return false;
    fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL, 0) | O_NONBLOCK);
    c->peer    = *peer;
    c->open    = true;
    c->last_rx = now_s();
    c->verbose = v;
    return true;
}

void circuit_close(Circuit* c)
{
    if (c->open && c->fd >= 0) close(c->fd);
    *c = Circuit();
    c->fd = -1;
}

static void msg_number(Buf& p, uint32_t key)
{
    uint32_t f = key >> 16, n = key & 0xFFFF;
    switch (f) {
    case 0: put_u8(p, (uint8_t)n); break;
    case 1: put_u8(p, 0xFF); put_u8(p, (uint8_t)n); break;
    case 2: put_u8(p, 0xFF); put_u8(p, 0xFF); put_u8(p, (uint8_t)(n >> 8)); put_u8(p, (uint8_t)n); break;
    default: put_u8(p, 0xFF); put_u8(p, 0xFF); put_u8(p, 0xFF); put_u8(p, (uint8_t)n); break;
    }
}

static void raw_send(Circuit* c, const uint8_t* d, size_t n)
{
    if (c->verbose) {
        printf("[v] UDP OUT [size %zu]: %s\n", n, to_hex(d, n).c_str());
        fflush(stdout);
    }
    sendto(c->fd, d, n, 0, (const struct sockaddr*)&c->peer, sizeof c->peer);
}

void send_msg(Circuit* c, uint32_t key, const Buf& body, bool reliable)
{
    if (!c->open) return;
    Buf p;
    put_u8(p, reliable ? PF_RELIABLE : 0);
    c->seq++;
    if (c->seq >= 0x01000000u) c->seq = 1;
    p.push_back((uint8_t)(c->seq >> 24)); p.push_back((uint8_t)(c->seq >> 16));   /* big endian */
    p.push_back((uint8_t)(c->seq >> 8));  p.push_back((uint8_t)c->seq);
    put_u8(p, 0);                                                                /* no extra header */
    msg_number(p, key);
    p.insert(p.end(), body.begin(), body.end());
    if (p.size() > MAX_PACKET) return;
    if (reliable) {
        Pending pd;
        pd.seq = c->seq; pd.pkt = p; pd.sent = now_s(); pd.tries = 0;
        c->unacked.push_back(pd);
    }
    raw_send(c, &p[0], p.size());
}

static void ack_remove(Circuit* c, uint32_t seq)
{
    for (size_t i = 0; i < c->unacked.size(); i++)
        if (c->unacked[i].seq == seq) { c->unacked.erase(c->unacked.begin() + (long)i); return; }
}

void flush_acks(Circuit* c)
{
    while (c->open && !c->to_ack.empty()) {
        size_t n = std::min<size_t>(c->to_ack.size(), 255);
        Buf b;
        put_u8(b, (uint8_t)n);
        for (size_t i = 0; i < n; i++) put_u32(b, c->to_ack[i]);       /* body: little endian */
        c->to_ack.erase(c->to_ack.begin(), c->to_ack.begin() + (long)n);
        send_msg(c, MSG_PacketAck, b, false);
    }
}

void resend_due(Client* cl, Circuit* c, double t)
{
    for (size_t i = 0; i < c->unacked.size(); ) {
        Pending& pd = c->unacked[i];
        if (t - pd.sent < 3.0) { i++; continue; }
        if (pd.tries >= 4) {
            VLOG(cl, "dropping unacked packet seq %u", pd.seq);
            c->unacked.erase(c->unacked.begin() + (long)i);
            continue;
        }
        pd.pkt[0] |= PF_RESENT;
        raw_send(c, &pd.pkt[0], pd.pkt.size());
        pd.sent = t;
        pd.tries++;
        i++;
    }
}

/* ================================================================== */
/* outgoing messages                                                   */
/* ================================================================== */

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

static void send_throttle(Client* cl, Circuit* c)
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
    put_str2(b, utf8_trunc(text, 1023));
    put_u8(b, (uint8_t)type);
    put_u32(b, 0);                                      /* channel 0 = local chat */
    send_msg(&cl->cur, MSG_ChatFromViewer, b, true);
}

/* ---- /parcelmedia ---------------------------------------------------------------------------- */

/* Say a /parcelmedia answer where the command was typed: the terminal, or local chat for //parcelmedia
 * (the answer comes later, so the synchronous output capture of // cannot be used for it). */
void parcel_say(Client* cl, const std::vector<std::string>& lines)
{
    if (!cl->parcel_report_to_chat) {
        for (size_t i = 0; i < lines.size(); i++) say_line("%s", lines[i].c_str());
        return;
    }
    std::string chunk;
    for (size_t i = 0; i < lines.size(); i++) {
        if (!chunk.empty() && chunk.size() + 1 + lines[i].size() > 1000) {
            send_chat(cl, chunk, CHAT_NORMAL);
            chunk.clear();
        }
        chunk += chunk.empty() ? lines[i] : "\n" + lines[i];
    }
    if (!chunk.empty()) send_chat(cl, chunk, CHAT_NORMAL);
}

/* Ask the sim which parcel covers the avatar, the way the viewer does: the 4 m cell around the
 * position, SnapSelection off.  The sim echoes our own positive SequenceID, which tells the answer
 * apart from selection/hover/collision replies (negative ids) and from pushed updates. */
int32_t send_parcel_request(Client* cl)
{
    float x = cl->pos[0] < 0 ? 0 : cl->pos[0];
    float y = cl->pos[1] < 0 ? 0 : cl->pos[1];
    float west = 4.0f * floorf(x / 4.0f), south = 4.0f * floorf(y / 4.0f);
    int32_t seq = ++cl->parcel_seq;
    Buf b;
    agent_block(cl, b);
    put_u32(b, (uint32_t)seq);
    put_f32(b, west);
    put_f32(b, south);
    put_f32(b, west + 4.0f);
    put_f32(b, south + 4.0f);
    put_u8(b, 0);                                       /* SnapSelection */
    send_msg(&cl->cur, MSG_ParcelPropertiesRequest, b, true);
    return seq;
}

/* ParcelProperties, from UDP (OpenSim, old sims) or from the event queue (main grid). */
static void on_parcel_properties(Client* cl, int32_t result, int32_t seq, const std::string& name,
                                 const std::string& music, const std::string& media)
{
    if (cl->parcel_report_seq == 0 || seq != cl->parcel_report_seq) return;
    cl->parcel_report_seq = 0;
    std::vector<std::string> lines;
    if (result < 0) {                                   /* PARCEL_RESULT_NO_DATA */
        lines.push_back("* no parcel data for this position");
    } else {
        lines.push_back("* parcel: " + clean(name));
        lines.push_back("* media url: " + (media.empty() ? std::string("(none)") : clean(media)));
        lines.push_back("* music url: " + (music.empty() ? std::string("(none)") : clean(music)));
    }
    parcel_say(cl, lines);
}

void send_im(Client* cl, const Uuid& to, const std::string& text)
{
    Buf b;
    agent_block(cl, b);
    put_u8(b, 0);                                       /* FromGroup */
    put_uuid(b, to);
    put_u32(b, 0);                                      /* ParentEstateID */
    put_uuid(b, uuid_zero());                           /* RegionID */
    put_vec3(b, cl->pos[0], cl->pos[1], cl->pos[2]);
    put_u8(b, 0);                                       /* Offline */
    put_u8(b, IM_NOTHING_SPECIAL);
    put_uuid(b, uuid_xor(cl->agent_id, to));            /* p2p session id */
    put_u32(b, 0);                                      /* Timestamp */
    put_str1(b, cl->first + " " + cl->last);
    put_str2(b, utf8_trunc(text, 1023));
    put_u16(b, 1); put_u8(b, 0);                        /* empty binary bucket */
    put_u32(b, 0);                                      /* EstateBlock.EstateID */
    put_u8(b, 0);                                       /* MetaData: 0 blocks */
    send_msg(&cl->cur, MSG_ImprovedInstantMessage, b, true);
}

/* ================================================================== */
/* http (seed capability and event queue) on curl_multi                */
/* ================================================================== */

void http_cancel(Client* cl, HttpReq* r)
{
    if (!r->active) return;
    curl_multi_remove_handle(cl->multi, r->easy);
    curl_easy_cleanup(r->easy);
    if (r->hdrs) curl_slist_free_all(r->hdrs);
    r->easy = NULL; r->hdrs = NULL; r->active = false;
}

void http_start(Client* cl, HttpReq* r, int kind, const std::string& url,
                       const std::string& body, long timeout_s, bool is_get)
{
    http_cancel(cl, r);
    r->easy = curl_easy_init();
    if (!r->easy) return;
    r->body = body;
    r->resp.clear();
    r->kind = kind;
    if (cl->verbose) {
        const char* kstr = "UNKNOWN";
        if (kind == HK_SEED) kstr = "SEED";
        else if (kind == HK_EQ) kstr = "EQ";
        else if (kind == HK_FRIENDS) kstr = "FRIENDS";
        else if (kind == HK_NAMES) kstr = "NAMES";
        else if (kind == HK_INVENTORY) kstr = "INVENTORY";
        printf("[v] HTTP OUT [kind %s] %s URL: %s\nBODY:\n%s\n", kstr, is_get ? "GET" : "POST", url.c_str(), body.c_str());
        fflush(stdout);
    }
    r->hdrs = curl_slist_append(NULL, "Accept: application/llsd+xml");
    if (!is_get) {
        r->hdrs = curl_slist_append(r->hdrs, "Content-Type: application/llsd+xml");
    }
    curl_easy_setopt(r->easy, CURLOPT_URL, url.c_str());
    if (is_get) {
        curl_easy_setopt(r->easy, CURLOPT_HTTPGET, 1L);
    } else {
        curl_easy_setopt(r->easy, CURLOPT_POST, 1L);
        curl_easy_setopt(r->easy, CURLOPT_POSTFIELDS, r->body.c_str());
        curl_easy_setopt(r->easy, CURLOPT_POSTFIELDSIZE, (long)r->body.size());
    }
    curl_easy_setopt(r->easy, CURLOPT_HTTPHEADER, r->hdrs);
    curl_easy_setopt(r->easy, CURLOPT_WRITEFUNCTION, wr_cb);
    curl_easy_setopt(r->easy, CURLOPT_WRITEDATA, &r->resp);
    curl_easy_setopt(r->easy, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(r->easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(r->easy, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(r->easy, CURLOPT_USERAGENT, CHANNEL_NAME "/" CLIENT_VERSION);
    curl_multi_add_handle(cl->multi, r->easy);
    r->active = true;
}

void seed_fetch(Client* cl, const std::string& url)
{
    if (url.empty()) return;
    http_start(cl, &cl->seed, HK_SEED, url,
               "<llsd><array><string>EventQueueGet</string><string>Friends</string><string>BuddyList</string><string>GetFriendList</string><string>MapAgentFriends</string><string>AvatarNameLookup</string><string>GetDisplayNames</string><string>FetchInventoryDescendents</string><string>FetchInventoryDescendents2</string><string>FetchInventory</string><string>FetchInventory2</string></array></llsd>", 30);
}

void friends_fetch(Client* cl, const std::string& url)
{
    if (url.empty() || cl->friends_req.active) return;
    http_start(cl, &cl->friends_req, HK_FRIENDS, url, "<llsd><map/></llsd>", 30);
}

static void avatar_names_fetch_ids(Client* cl, const std::string& url, bool use_ids, const std::vector<Uuid>& ids)
{
    if (url.empty() || cl->names_req.active || ids.empty()) return;
    if (use_ids) {
        std::string full_url = url;
        if (full_url[full_url.size() - 1] != '/') {
            full_url += '/';
        }
        for (size_t i = 0; i < ids.size(); i++) {
            if (i == 0) full_url += "?ids=";
            else full_url += "&ids=";
            full_url += uuid_str(ids[i]);
        }
        http_start(cl, &cl->names_req, HK_NAMES, full_url, "", 30, true);
    } else {
        std::string body = "<llsd><map><key>agents</key><array>";
        for (size_t i = 0; i < ids.size(); i++) {
            body += "<uuid>" + uuid_str(ids[i]) + "</uuid>";
        }
        body += "</array></map></llsd>";
        http_start(cl, &cl->names_req, HK_NAMES, url, body, 30, false);
    }
}

static void avatar_names_fetch(Client* cl, const std::string& url, bool use_ids)
{
    std::vector<Uuid> ids;
    for (size_t i = 0; i < cl->friends.size(); i++) {
        ids.push_back(cl->friends[i].id);
    }
    for (size_t i = 0; i < cl->region_avatars.size(); i++) {
        bool found = false;
        for (size_t j = 0; j < ids.size(); j++) {
            if (uuid_eq(ids[j], cl->region_avatars[i].id)) { found = true; break; }
        }
        if (!found) ids.push_back(cl->region_avatars[i].id);
    }
    avatar_names_fetch_ids(cl, url, use_ids, ids);
}

void check_and_fetch_names(Client* cl)
{
    if (cl->names_url.empty() || cl->names_req.active) return;
    std::vector<Uuid> unknown_ids;
    for (size_t i = 0; i < cl->region_avatars.size(); i++) {
        if (cl->region_avatars[i].name == uuid_str(cl->region_avatars[i].id)) {
            bool already = false;
            for (size_t k = 0; k < unknown_ids.size(); k++) {
                if (uuid_eq(unknown_ids[k], cl->region_avatars[i].id)) { already = true; break; }
            }
            if (!already) unknown_ids.push_back(cl->region_avatars[i].id);
        }
    }
    if (!unknown_ids.empty()) {
        avatar_names_fetch_ids(cl, cl->names_url, cl->names_use_ids, unknown_ids);
    }
}

static void parse_and_update_agent_info(Client* cl, const Val* info, size_t* updated)
{
    if (!info || info->t != Val::MAP) return;
    std::string id_str = val_str(val_get(info, "id"));
    if (id_str.empty()) id_str = val_str(val_get(info, "agent_id"));
    if (id_str.empty()) id_str = val_str(val_get(info, "agent-id"));
    Uuid id;
    if (!uuid_parse(id_str.c_str(), &id)) return;

    std::string first = val_str(val_get(info, "first_name"));
    if (first.empty()) first = val_str(val_get(info, "first-name"));
    if (first.empty()) first = val_str(val_get(info, "FirstName"));
    std::string last = val_str(val_get(info, "last_name"));
    if (last.empty()) last = val_str(val_get(info, "last-name"));
    if (last.empty()) last = val_str(val_get(info, "LastName"));
    std::string username = val_str(val_get(info, "username"));
    if (username.empty()) username = val_str(val_get(info, "account_name"));
    std::string display = val_str(val_get(info, "display_name"));

    std::string name;
    if (!first.empty()) name = first + (last.empty() ? "" : " " + last);
    else if (!username.empty()) name = username;
    else if (!display.empty()) name = display;

    if (!name.empty()) {
        for (size_t j = 0; j < cl->friends.size(); j++) {
            if (uuid_eq(cl->friends[j].id, id)) {
                cl->friends[j].name = name;
                (*updated)++;
            }
        }
        for (size_t j = 0; j < cl->region_avatars.size(); j++) {
            if (uuid_eq(cl->region_avatars[j].id, id)) {
                cl->region_avatars[j].name = name;
                (*updated)++;
                if (cl->region_avatars[j].is_new){
                  cl->region_avatars[j].is_new = false;
                  say_line("* %s appeared in the region", clean(cl->region_avatars[j].name).c_str());
                } 
            }
        }
        known_add(cl, id, name);
    }
}

static void on_names(Client* cl, long status, const std::string& resp)
{
    VLOG(cl, "avatar names response status %ld, len %zu, resp: %s", status, resp.size(), resp.c_str());
    Val v;
    if (status == 200 && llsd_parse(resp, &v)) {
        const Val* agents = &v;
        if (v.t == Val::MAP) {
            agents = val_get(&v, "agents");
            if (!agents) agents = val_get(&v, "display_names");
            if (!agents) agents = &v;
        }
        size_t updated = 0;
        if (agents && agents->t == Val::MAP) {
            for (size_t i = 0; i < agents->keys.size() && i < agents->vals.size(); i++) {
                const Val* info = &agents->vals[i];
                if (info && info->t == Val::MAP) {
                    parse_and_update_agent_info(cl, info, &updated);
                }
            }
        } else if (agents && agents->t == Val::ARR) {
            for (size_t i = 0; i < agents->vals.size(); i++) {
                parse_and_update_agent_info(cl, &agents->vals[i], &updated);
            }
        }
        if (updated > 0) {
            save_friends(cl);
            VLOG(cl, "resolved names for %zu friends", updated);
        }
    }
}

static void on_friends(Client* cl, long status, const std::string& resp)
{
    VLOG(cl, "friends response status %ld, len %zu, resp: %s", status, resp.size(), resp.c_str());
    Val v;
    if (status == 200 && llsd_parse(resp, &v)) {
        const Val* list = &v;
        if (v.t == Val::MAP) {
            list = val_get(&v, "friends");
            if (!list) list = val_get(&v, "BuddyList");
            if (!list) list = val_get(&v, "result");
            if (!list) list = val_get(&v, "Array");
        }
        if (list && list->t == Val::ARR) {
            size_t added = 0;
            size_t updated = 0;
            for (size_t i = 0; i < list->vals.size(); i++) {
                Uuid id;
                std::string name;
                bool online = false, known = false;
                if (parse_friend_entry(&list->vals[i], &id, &name, &online, &known)) {
                    bool found = false;
                    for (size_t j = 0; j < cl->friends.size(); j++) {
                        if (uuid_eq(cl->friends[j].id, id)) {
                            if (known && cl->friends[j].online != online) {
                                cl->friends[j].online = online;
                                updated++;
                            }
                            if (!name.empty() && name != uuid_str(id) && cl->friends[j].name != name) {
                                cl->friends[j].name = name;
                                updated++;
                            }
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        cl->friends.push_back({id, name, online});
                        known_add(cl, id, name);
                        added++;
                    }
                }
            }
            if (added > 0 || updated > 0) {
                save_friends(cl);
                if (added > 0) say_line("* loaded %zu new friends from capability", added);
            }
        }
    }
}

/* OnlineNotification / OfflineNotification have a Variable AgentBlock, so the body is
 * [count:u8][AgentID * count]: the sim batches every friend whose state changed (all the online
 * friends in one message right after login).  Only a real change is announced. */
void eq_poll(Client* cl)
{
    if (cl->eq_url.empty() || cl->eq.active) return;
    std::string body = "<llsd><map><key>ack</key>";
    if (cl->eq_have_ack) { char t[40]; snprintf(t, sizeof t, "<integer>%lld</integer>", (long long)cl->eq_ack); body += t; }
    else body += "<undef/>";
    body += "<key>done</key><boolean>false</boolean></map></llsd>";
    http_start(cl, &cl->eq, HK_EQ, cl->eq_url, body, 90);
}

/* ================================================================== */
/* teleport                                                            */
/* ================================================================== */

void tp_reset(Client* cl) { cl->tp = TP_IDLE; cl->tp_deadline = 0; }

static void send_tp_request(Client* cl, uint64_t handle)
{
    Buf b;
    agent_block(cl, b);
    put_u64(b, handle);
    put_vec3(b, cl->tp_pos[0], cl->tp_pos[1], cl->tp_pos[2]);
    put_vec3(b, 0, 1, 0);
    send_msg(&cl->cur, MSG_TeleportLocationRequest, b, true);
    cl->tp = TP_REQUESTED;
    cl->tp_deadline = now_s() + 60;
}

void start_teleport(Client* cl, const std::string& region, const float pos[3])
{
    if (cl->tp != TP_IDLE) { say_line("* a teleport is already in progress"); return; }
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

/* Teleport to a landmark from the inventory; the sim wants the landmark's asset id. */
void start_landmark_teleport(Client* cl, const Uuid& asset_id, const std::string& name)
{
    if (cl->tp != TP_IDLE) { say_line("* a teleport is already in progress"); return; }
    Buf b;
    agent_block(cl, b);
    put_uuid(b, asset_id);
    send_msg(&cl->cur, MSG_TeleportLandmarkRequest, b, true);
    cl->tp = TP_REQUESTED;
    cl->tp_deadline = now_s() + 60;
    say_line("* teleporting to landmark '%s'...", clean(name).c_str());
}

/* TeleportFinish arrives on the event queue: open a circuit to the new sim */
static void tp_finish_event(Client* cl, const Val* info)
{
    const Val* ipv = val_get(info, "SimIP");
    std::string seed = val_str(val_get(info, "SeedCapability"));
    long port = (long)val_int(val_get(info, "SimPort"));
    if (!ipv || ipv->s.size() != 4 || port <= 0 || port > 65535) {
        say_line("* malformed TeleportFinish event");
        tp_reset(cl);
        return;
    }
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof peer);
    peer.sin_family = AF_INET;
    peer.sin_port   = htons((uint16_t)port);
    memcpy(&peer.sin_addr, ipv->s.data(), 4);           /* already in network order */

    circuit_close(&cl->nxt);
    if (!circuit_init(&cl->nxt, &peer)) { say_line("* socket() failed"); tp_reset(cl); return; }
    cl->nxt.seed_cap = seed;
    cl->nxt.verbose = cl->verbose;

    http_cancel(cl, &cl->seed);
    cl->eq_url.clear();                                 /* old sim's queue is dead */
    http_cancel(cl, &cl->eq);

    cl->tp = TP_ARRIVING;
    cl->tp_deadline = now_s() + 30;
    send_handshake(cl, &cl->nxt);
    say_line("* teleport: connecting to new region...");
}

static void tp_arrived(Client* cl)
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

/* ================================================================== */
/* event queue events                                                  */
/* ================================================================== */

static void handle_event(Client* cl, const std::string& name, const Val* body)
{
    if (name == "TeleportFinish") {
        tp_finish_event(cl, val_at(val_get(body, "Info"), 0));
    } else if (name == "CrossedRegion") {
        say_line("* crossed a region border (not supported, expect trouble)");
    } else if (name == "ChatterBoxInvitation") {
        say_line("* incoming group/conference IM invitation (not supported)");
    } else if (name == "ParcelProperties") {
        /* the main grid sends this here instead of over UDP: same blocks, as LLSD */
        const Val* pd = val_at(val_get(body, "ParcelData"), 0);
        if (pd) {
            on_parcel_properties(cl, (int32_t)val_int(val_get(pd, "RequestResult")),
                                 (int32_t)val_int(val_get(pd, "SequenceID")),
                                 val_str(val_get(pd, "Name")), val_str(val_get(pd, "MusicURL")),
                                 val_str(val_get(pd, "MediaURL")));
        }
    } else {
        VLOG(cl, "event %s", name.c_str());
    }
}

static void on_seed(Client* cl, long status, const std::string& resp)
{
    VLOG(cl, "seed response status %ld, resp: %s", status, resp.c_str());
    Val v;
    bool ok = false;
    if (status == 200 && llsd_parse(resp, &v)) {
        std::string url = val_str(val_get(&v, "EventQueueGet"));
        if (!url.empty()) {
            cl->eq_url = url;
            cl->eq_have_ack = false;
            cl->eq_fails = 0;
            VLOG(cl, "event queue: %s", url.c_str());
            eq_poll(cl);
            ok = true;
        }
        std::string friends_url = val_str(val_get(&v, "Friends"));
        if (friends_url.empty()) friends_url = val_str(val_get(&v, "BuddyList"));
        if (friends_url.empty()) friends_url = val_str(val_get(&v, "GetFriendList"));
        if (friends_url.empty()) friends_url = val_str(val_get(&v, "MapAgentFriends"));
        if (friends_url.empty()) friends_url = val_str(val_get(&v, "AvatarPickerSearch"));
        if (!friends_url.empty()) {
            VLOG(cl, "friends cap found: %s", friends_url.c_str());
            friends_fetch(cl, friends_url);
            ok = true;
        }
        std::string names_url = val_str(val_get(&v, "GetDisplayNames"));
        bool use_ids = true;
        if (names_url.empty()) {
            names_url = val_str(val_get(&v, "AvatarNameLookup"));
            use_ids = false;
        }
        if (!names_url.empty()) {
            VLOG(cl, "avatar name lookup cap found: %s (use_ids=%d)", names_url.c_str(), (int)use_ids);
            cl->names_url = names_url;
            cl->names_use_ids = use_ids;
            avatar_names_fetch(cl, names_url, use_ids);
            check_and_fetch_names(cl);
            ok = true;
        }
        std::string inv_url = val_str(val_get(&v, "FetchInventoryDescendents2"));
        if (inv_url.empty()) inv_url = val_str(val_get(&v, "FetchInventoryDescendents"));
        if (!inv_url.empty()) {
            VLOG(cl, "inventory fetch cap found: %s", inv_url.c_str());
            cl->inventory_url = inv_url;
            if (!cl->inventory_done) inventory_fetch(cl, inv_url);   /* the seed is re-fetched on every region change */
            ok = true;
        }
        if (ok) return;
    }
    say_line("* no event queue capability (HTTP %ld): teleport will not work", status);
}

static void on_eq(Client* cl, CURLcode rc, long status, const std::string& resp)
{
    if (cl->eq_url.empty()) return;                     /* cancelled meanwhile */
    if (rc == CURLE_OK && status == 200) {
        Val v;
        if (llsd_parse(resp, &v)) {
            const Val* id = val_get(&v, "id");
            if (id) { cl->eq_have_ack = true; cl->eq_ack = val_int(id); }
            const Val* evs = val_get(&v, "events");
            size_t n = (evs && evs->t == Val::ARR) ? evs->vals.size() : 0;
            for (size_t i = 0; i < n; i++) {
                const Val* e = &evs->vals[i];
                handle_event(cl, val_str(val_get(e, "message")), val_get(e, "body"));
            }
            cl->eq_fails = 0;
            if (!cl->eq_url.empty()) eq_poll(cl);
            return;
        }
    }
    if (status == 404 || status == 410) {
        say_line("* event queue closed by server (HTTP %ld)", status);
        cl->eq_url.clear();
        return;
    }
    if (status == 504 || status == 503 || status == 502 || status == 500 || status == 499 || rc == CURLE_OPERATION_TIMEDOUT) {   /* just idle */
        cl->eq_fails = 0;
        eq_poll(cl);
        return;
    }
    if (++cl->eq_fails > 8) {
        say_line("* event queue keeps failing, giving up on it");
        cl->eq_url.clear();
        return;
    }
    cl->eq_retry_at = now_s() + 2.0;
}

void http_pump(Client* cl)
{
    if (!cl->multi) return;
    int running = 0;
    curl_multi_perform(cl->multi, &running);
    int left = 0;
    CURLMsg* m;
    while ((m = curl_multi_info_read(cl->multi, &left)) != NULL) {
        if (m->msg != CURLMSG_DONE) continue;
        CURL* easy = m->easy_handle;
        CURLcode rc = m->data.result;
        HttpReq* r = NULL;
        if (cl->seed.active && cl->seed.easy == easy) r = &cl->seed;
        else if (cl->eq.active && cl->eq.easy == easy) r = &cl->eq;
        else if (cl->friends_req.active && cl->friends_req.easy == easy) r = &cl->friends_req;
        else if (cl->names_req.active && cl->names_req.easy == easy) r = &cl->names_req;
        else if (cl->inventory_req.active && cl->inventory_req.easy == easy) r = &cl->inventory_req;
        if (!r) continue;
        long status = 0;
        curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
        std::string resp;
        resp.swap(r->resp);
        int kind = r->kind;
        if (cl->verbose) {
            const char* kstr = "UNKNOWN";
            if (kind == HK_SEED) kstr = "SEED";
            else if (kind == HK_EQ) kstr = "EQ";
            else if (kind == HK_FRIENDS) kstr = "FRIENDS";
            else if (kind == HK_NAMES) kstr = "NAMES";
            else if (kind == HK_INVENTORY) kstr = "INVENTORY";
            printf("[v] HTTP IN [kind %s] status: %ld (curl: %d) len: %zu\nRESP:\n%s\n",
                   kstr, status, (int)rc, resp.size(), resp.c_str());
            fflush(stdout);
        }
        http_cancel(cl, r);                             /* removes + frees the handle */
        if (kind == HK_SEED) on_seed(cl, rc == CURLE_OK ? status : 0, resp);
        else if (kind == HK_EQ) on_eq(cl, rc, status, resp);
        else if (kind == HK_FRIENDS) on_friends(cl, rc == CURLE_OK ? status : 0, resp);
        else if (kind == HK_NAMES) on_names(cl, rc == CURLE_OK ? status : 0, resp);
        else if (kind == HK_INVENTORY) on_inventory(cl, rc == CURLE_OK ? status : 0, resp);
    }
}

/* ================================================================== */
/* incoming UDP messages                                               */
/* ================================================================== */

static const char* chat_verb(int type)
{
    if (type == CHAT_WHISPER) return " whispers";
    if (type == CHAT_SHOUT)   return " shouts";
    return "";
}

// Server sends periodical ping checks, we can use that to refetch data
static void on_ping_check(Client *cl, Circuit* c, Rd* r){
        Buf b; put_u8(b, rd_u8(r));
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
        break;
    case IM_TYPING_START: case IM_TYPING_STOP:
        break;
    case IM_LURE_USER:
        cl->last_lure = id; cl->have_lure = true;
        say_line("[teleport offer] %s: %s   (type /accept to go)", clean(name).c_str(), clean(msg).c_str());
        break;
    case IM_FROM_TASK: case IM_FROM_TASK_AS_ALERT:
        say_line("[object IM] %s: %s", clean(name).c_str(), clean(msg).c_str());
        break;
    case IM_MESSAGEBOX:
        say_line("[notice] %s", clean(msg).c_str());
        break;
    case IM_FRIENDSHIP_OFFERED:
        known_add(cl, from, name);
        say_line("[friend request] %s: %s (accepting is not supported)", clean(name).c_str(), clean(msg).c_str());
        break;
    case IM_SESSION_SEND:
        say_line("[group/conf] %s: %s", clean(name).c_str(), clean(msg).c_str());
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
        bool present = false;
        for (size_t j = 0; j < current.size(); j++) {
            if (uuid_eq(cl->region_avatars[i].id, current[j])) {
                present = true;
                break;
            }
        }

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
        for (size_t j = 0; j < cl->known.size(); j++) {
            if (uuid_eq(cl->known[j].id, id)) {
                name = cl->known[j].name;
                break;
            }
        }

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
        on_ping_check(cl, c, r);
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
        struct sockaddr_in peer;
        memset(&peer, 0, sizeof peer);
        peer.sin_family = AF_INET;
        peer.sin_port   = htons(sim_port);
        memcpy(&peer.sin_addr, &sim_ip, 4);

        circuit_close(&cl->nxt);
        if (!circuit_init(&cl->nxt, &peer)) { say_line("* socket() failed"); tp_reset(cl); break; }
        cl->nxt.seed_cap = "";
        cl->nxt.verbose = cl->verbose;

        http_cancel(cl, &cl->seed);
        cl->eq_url.clear();
        http_cancel(cl, &cl->eq);

        cl->tp = TP_ARRIVING;
        cl->tp_deadline = now_s() + 30;
        send_handshake(cl, &cl->nxt);
        say_line("* teleport: connecting to new region...");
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
    case MSG_OnlineNotification:  friends_notify(cl, r, true);  break;
    case MSG_OfflineNotification: friends_notify(cl, r, false); break;
    case MSG_ParcelProperties: {
        /* UDP is deprecated for this one, but OpenSim and old sims still use it */
        int32_t result = (int32_t)rd_u32(r);
        int32_t seq = (int32_t)rd_u32(r);
        rd_u8(r);                                       /* SnapSelection */
        rd_skip(r, 4 * 4);                              /* Self/Other/PublicCount, LocalID */
        rd_skip(r, 16 + 1 + 4 + 4 + 4 + 4 + 12 + 12);   /* OwnerID .. AABBMax */
        rd_skip(r, rd_u16(r));                          /* Bitmap */
        rd_skip(r, 4 + 1 + 8 * 4 + 4 + 4 + 4 + 4);      /* Area .. SalePrice */
        std::string name = rd_str1(r);
        rd_str1(r);                                     /* Desc */
        std::string music = rd_str1(r);
        std::string media = rd_str1(r);
        if (!r->err) on_parcel_properties(cl, result, seq, name, music, media);
        break; }
    default:
        VLOG(cl, "unhandled message %08x %s", key, message_name(key));
    }
}

static void process_packet(Client* cl, Circuit* c, const uint8_t* p, size_t n)
{
    if (n < 7) return;
    uint8_t  flags = p[0];
    uint32_t seq   = ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 8) | p[4];
    size_t   hdr   = 6 + p[5];
    if (hdr >= n) return;
    size_t end = n;

    if (flags & PF_ACK) {                               /* appended acks: big endian, count last */
        size_t na = p[end - 1];
        if (end < hdr + 1 + 4 * na) return;
        size_t base = end - 1 - 4 * na;
        for (size_t i = 0; i < na; i++) {
            const uint8_t* a = p + base + 4 * i;
            ack_remove(c, ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3]);
        }
        end = base;
    }
    if (flags & PF_RELIABLE) {
        c->to_ack.push_back(seq);
        bool dup = false;
        for (int i = 0; i < 256; i++) if (c->seen[i] == seq) { dup = true; break; }
        if (dup) return;
        c->seen[c->seen_n++ & 255] = seq;
    }

    Buf tmp;
    const uint8_t* body;
    size_t blen;
    if (flags & PF_ZERO) {
        if (!zero_decode(p + hdr, end - hdr, &tmp) || tmp.empty()) return;
        body = &tmp[0]; blen = tmp.size();
    } else {
        body = p + hdr; blen = end - hdr;
    }
    if (blen < 1) return;

    uint32_t key;
    size_t off;
    if (body[0] != 0xFF)      { key = MK_HIGH(body[0]); off = 1; }
    else if (blen < 2)        return;
    else if (body[1] != 0xFF) { key = MK_MED(body[1]);  off = 2; }
    else if (blen < 4)        return;
    else if (body[2] != 0xFF) { key = MK_LOW(((uint32_t)body[2] << 8) | body[3]); off = 4; }
    else                      { key = MK_FIXED(body[3]); off = 4; }

    Rd r;
    rd_init(&r, body + off, blen - off);
    handle_message(cl, c, key, &r);
}

void client_recv(Client* cl, Circuit* c)
{
    if (!c->open) return;
    uint8_t buf[4096];
    for (int i = 0; i < 500; i++) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n = recvfrom(c->fd, buf, sizeof buf, 0, (struct sockaddr*)&from, &fl);
        if (n < 0) break;
        if (from.sin_addr.s_addr != c->peer.sin_addr.s_addr || from.sin_port != c->peer.sin_port) continue;
        if (c->verbose) {
            printf("[v] UDP IN [size %zu]: %s\n", (size_t)n, to_hex(buf, (size_t)n).c_str());
            fflush(stdout);
        }
        c->last_rx = now_s();
        process_packet(cl, c, buf, (size_t)n);
        if (!c->open) break;                            /* handler may have swapped circuits */
    }
}

