/* client.cpp - login, LLUDP circuits, message handlers, event queue, teleport */
#include "sl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <arpa/inet.h>
#include <algorithm>
#include <math.h>

#define CHANNEL_NAME "slchat-c11"
#define CLIENT_VERSION "0.1.0"
#define MAX_PACKET 1200

/* ================================================================== */
/* small helpers                                                       */
/* ================================================================== */

double now_s()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void (*g_output_cb)(const std::string& line) = NULL;

static Client* g_capturing_client = nullptr;
static std::vector<std::string>* g_captured_lines = nullptr;
static Client* g_active_client = nullptr;

static void write_pipe_out(Client* cl, const std::string& text)
{
    if (cl->pipe_out_path.empty()) return;
    /* O_NOFOLLOW + 0600: never write through a symlink, never create a world-readable copy of our chat */
    int fd = open(cl->pipe_out_path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE* f = fdopen(fd, "ab");
    if (!f) { close(fd); return; }

    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string part;
        if (nl == std::string::npos) {
            part = text.substr(pos);
            pos = text.size();
        } else {
            part = text.substr(pos, nl - pos);
            pos = nl + 1;
        }
        if (!part.empty() && part[part.size() - 1] == '\r') {
            part.resize(part.size() - 1);
        }

        while (part.size() > 1024) {
            std::string sub = part.substr(0, 1024);
            part = part.substr(1024);
            fwrite(sub.data(), 1, sub.size(), f);
            fwrite("\n", 1, 1, f);
        }

        if (!part.empty()) {
            fwrite(part.data(), 1, part.size(), f);
            fwrite("\n", 1, 1, f);
        } else if (nl != std::string::npos) {
            fwrite("\n", 1, 1, f);
        }
    }
    fflush(f);
    fclose(f);
}

static void say_line(const char* fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::string s(buf);
    if (g_active_client && !g_active_client->pipe_out_path.empty()) {
        write_pipe_out(g_active_client, s);
    }
    if (g_captured_lines) {
        g_captured_lines->push_back(s);
        return;
    }
    if (g_output_cb) {
        g_output_cb(s);
    } else {
        printf("%s\n", s.c_str());
        fflush(stdout);
    }
}

#define VLOG(cl, ...) do { if ((cl)->verbose) { printf("[v] "); say_line(__VA_ARGS__); } } while (0)

/* remote text may contain terminal escapes: neutralise control bytes */
static std::string clean(const std::string& s)
{
    std::string o = s;
    for (size_t i = 0; i < o.size(); i++) {
        unsigned char c = (unsigned char)o[i];
        if ((c < 0x20 && c != '\n') || c == 0x7f) o[i] = '?';
    }
    return o;
}

static std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

static std::string unquote(const std::string& s)
{
    if (s.size() >= 2 && s[0] == '"' && s[s.size() - 1] == '"') return s.substr(1, s.size() - 2);
    return s;
}

std::string lower(std::string s)
{
    for (size_t i = 0; i < s.size(); i++) s[i] = (char)tolower((unsigned char)s[i]);
    return s;
}

/* cut to max bytes without splitting a UTF-8 sequence */
static std::string utf8_trunc(const std::string& s, size_t max)
{
    if (s.size() <= max) return s;
    size_t n = max;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return s.substr(0, n);
}

static void known_add(Client* cl, const Uuid& id, const std::string& name)
{
    if (name.empty() || uuid_is_zero(id)) return;
    for (size_t i = 0; i < cl->known.size(); i++)
        if (uuid_eq(cl->known[i].id, id)) { cl->known[i].name = name; return; }
    if (cl->known.size() >= 500) cl->known.erase(cl->known.begin());
    Known k; k.id = id; k.name = name;
    cl->known.push_back(k);
}

static void check_and_fetch_names(Client* cl);

static void region_avatar_update(Client* cl, const Uuid& id, const std::string& name, const float pos[3])
{
    if (uuid_is_zero(id)) return;
    if (!name.empty()) {
        known_add(cl, id, name);
    }
    bool found = false;
    for (size_t i = 0; i < cl->region_avatars.size(); i++) {
        if (uuid_eq(cl->region_avatars[i].id, id)) {
            if (!name.empty()) cl->region_avatars[i].name = name;
            if (pos) memcpy(cl->region_avatars[i].pos, pos, sizeof cl->region_avatars[i].pos);
            cl->region_avatars[i].last_seen = now_s();
            found = true;
            break;
        }
    }
    if (!found) {
        RegionAvatar ra;
        ra.id = id;
        ra.name = name.empty() ? uuid_str(id) : name;
        if (pos) memcpy(ra.pos, pos, sizeof ra.pos);
        else { ra.pos[0] = 128; ra.pos[1] = 128; ra.pos[2] = 30; }
        ra.last_seen = now_s();
        ra.is_new = true;
        cl->region_avatars.push_back(ra);
    }
    check_and_fetch_names(cl);
}

/* ================================================================== */
/* login (XML-RPC over HTTPS, blocking)                                */
/* ================================================================== */

static size_t wr_cb(char* p, size_t sz, size_t n, void* ud)
{
    ((std::string*)ud)->append(p, sz * n);
    return sz * n;
}

static void xr_str(std::string& o, const char* k, const std::string& v)
{
    o += "<member><name>"; o += k; o += "</name><value><string>";
    o += xml_escape(v);
    o += "</string></value></member>";
}
static void xr_int(std::string& o, const char* k, long v)
{
    char t[32]; snprintf(t, sizeof t, "%ld", v);
    o += "<member><name>"; o += k; o += "</name><value><int>"; o += t; o += "</int></value></member>";
}
static void xr_bool(std::string& o, const char* k, bool v)
{
    o += "<member><name>"; o += k; o += "</name><value><boolean>";
    o += v ? "1" : "0";
    o += "</boolean></value></member>";
}

static void load_friends(Client* cl);
static void save_friends(Client* cl);
static void load_landmarks(Client* cl);
static void save_landmarks(Client* cl);

static std::string val_dump(const Val* v)
{
    if (!v) return "nil";
    switch (v->t) {
        case Val::UNDEF: return "undef";
        case Val::BOOL: return v->b ? "true" : "false";
        case Val::INT: { char t[64]; snprintf(t, sizeof t, "%lld", (long long)v->i); return t; }
        case Val::REAL: { char t[64]; snprintf(t, sizeof t, "%f", v->r); return t; }
        case Val::STR: return "\"" + v->s + "\"";
        case Val::BIN: return "bin[" + std::to_string(v->s.size()) + "]";
        case Val::ARR: {
            std::string s = "[";
            for (size_t i = 0; i < v->vals.size(); i++) {
                if (i > 0) s += ", ";
                s += val_dump(&v->vals[i]);
            }
            return s + "]";
        }
        case Val::MAP: {
            std::string s = "{";
            for (size_t i = 0; i < v->keys.size() && i < v->vals.size(); i++) {
                if (i > 0) s += ", ";
                s += v->keys[i] + ": " + val_dump(&v->vals[i]);
            }
            return s + "}";
        }
    }
    return "?";
}

static bool parse_friend_entry(const Val* b, Uuid* id_out, std::string* name_out, bool* online_out,
                               bool* online_known = nullptr)
{
    if (!b || b->t != Val::MAP) return false;

    std::string id_str = val_str(val_get(b, "buddy_id"));
    if (id_str.empty()) id_str = val_str(val_get(b, "buddy-id"));
    if (id_str.empty()) id_str = val_str(val_get(b, "id"));
    if (id_str.empty()) id_str = val_str(val_get(b, "AgentID"));
    if (id_str.empty()) id_str = val_str(val_get(b, "agent_id"));
    if (id_str.empty()) id_str = val_str(val_get(b, "agent-id"));
    if (id_str.empty()) id_str = val_str(val_get(b, "friend_id"));
    if (id_str.empty()) id_str = val_str(val_get(b, "friend-id"));

    Uuid id;
    if (!uuid_parse(id_str.c_str(), &id)) return false;
    *id_out = id;

    std::string name = val_str(val_get(b, "buddy_name"));
    if (name.empty()) name = val_str(val_get(b, "buddy-name"));
    if (name.empty()) name = val_str(val_get(b, "name"));
    if (name.empty()) name = val_str(val_get(b, "display_name"));
    if (name.empty()) name = val_str(val_get(b, "display-name"));
    if (name.empty()) name = val_str(val_get(b, "FullName"));
    if (name.empty()) name = val_str(val_get(b, "full_name"));
    if (name.empty()) name = val_str(val_get(b, "full-name"));
    if (name.empty()) {
        std::string first = val_str(val_get(b, "first_name"));
        if (first.empty()) first = val_str(val_get(b, "first-name"));
        if (first.empty()) first = val_str(val_get(b, "FirstName"));
        std::string last = val_str(val_get(b, "last_name"));
        if (last.empty()) last = val_str(val_get(b, "last-name"));
        if (last.empty()) last = val_str(val_get(b, "LastName"));
        if (!first.empty()) name = first + (last.empty() ? "" : " " + last);
    }
    if (name.empty()) name = uuid_str(id);
    *name_out = name;

    bool online = false;
    const Val* on_v = val_get(b, "online");
    if (!on_v) on_v = val_get(b, "Online");
    if (!on_v) on_v = val_get(b, "is_online");
    if (!on_v) on_v = val_get(b, "is-online");
    bool known = false;                                 /* a missing flag means "don't know", not "offline" */
    if (on_v) {
        if (on_v->t == Val::BOOL) { online = on_v->b; known = true; }
        else if (on_v->t == Val::INT) { online = (on_v->i != 0); known = true; }
        else if (on_v->t == Val::STR) { online = (on_v->s == "true" || on_v->s == "1"); known = true; }
    }
    *online_out = online;
    if (online_known) *online_known = known;

    return true;
}

bool client_login(Client* cl, const std::string& uri, const std::string& user,
                  const std::string& password, const std::string& start,
                  bool agree_tos, const std::string& mfa_token,
                  const std::string& mfa_hash, std::string* reason,
                  std::string* message, std::string* new_mfa_hash)
{
    /* "First Last", "First.Last" or "First" (=> last name Resident) */
    std::string first, last;
    size_t sp = user.find_first_of(" .");
    if (sp == std::string::npos) { first = user; last = "Resident"; }
    else { first = trim(user.substr(0, sp)); last = trim(user.substr(sp + 1)); }

    char host[256] = "host";
    gethostname(host, sizeof host - 1);
    std::string hid = md5_hex(host, strlen(host));

    std::string body =
        "<?xml version=\"1.0\"?><methodCall><methodName>login_to_simulator</methodName>"
        "<params><param><value><struct>";
    xr_str (body, "first", first);
    xr_str (body, "last", last);
    xr_str (body, "passwd", "$1$" + md5_hex(password.data(), password.size()));
    xr_str (body, "start", start);
    xr_str (body, "channel", CHANNEL_NAME);
    xr_str (body, "version", CLIENT_VERSION);
    xr_str (body, "platform", "Lin");
    xr_int (body, "address_size", (long)(sizeof(void*) * 8));
    xr_str (body, "mac", hid);
    xr_str (body, "id0", hid);
    xr_str (body, "host_id", "");
    xr_bool(body, "agree_to_tos", agree_tos);
    xr_bool(body, "read_critical", agree_tos);
    xr_bool(body, "extended_errors", true);
    xr_str (body, "token", mfa_token);
    xr_str (body, "mfa_hash", mfa_hash);
    body += "<member><name>options</name><value><array><data>"
            "<value><string>adult_compliant</string></value>"
            "<value><string>buddy-list</string></value>"
            "<value><string>inventory-root</string></value>"
            "<value><string>inventory-skeleton</string></value>"
            "</data></array></value></member>";
    body += "</struct></value></param></params></methodCall>";

    if (cl->verbose) {
        printf("[v] HTTP OUT [login] URL: %s\nBODY:\n%s\n", uri.c_str(), body.c_str());
        fflush(stdout);
    }

    CURL* e = curl_easy_init();
    if (!e) { *reason = "internal"; *message = "curl init failed"; return false; }
    std::string resp;
    curl_slist* h = curl_slist_append(NULL, "Content-Type: text/xml");
    curl_easy_setopt(e, CURLOPT_URL, uri.c_str());
    curl_easy_setopt(e, CURLOPT_POST, 1L);
    curl_easy_setopt(e, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE, (long)body.size());
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, wr_cb);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, &resp);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, 90L);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_USERAGENT, CHANNEL_NAME "/" CLIENT_VERSION);
    CURLcode rc = curl_easy_perform(e);
    long status = 0;
    curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(h);
    curl_easy_cleanup(e);

    if (cl->verbose) {
        printf("[v] HTTP IN [login] status: %ld (curl: %d)\nRESP:\n%s\n", status, (int)rc, resp.c_str());
        fflush(stdout);
    }

    if (rc != CURLE_OK) { *reason = "http"; *message = curl_easy_strerror(rc); return false; }

    Val v;
    std::string fault;
    if (!xmlrpc_parse_response(resp, &v, &fault)) {
        char t[64]; snprintf(t, sizeof t, "unparseable login reply (HTTP %ld)", status);
        *reason = "protocol"; *message = fault.empty() ? std::string(t) : fault;
        return false;
    }

    if (val_get(&v, "mfa_hash")) *new_mfa_hash = val_str(val_get(&v, "mfa_hash"));

    if (val_str(val_get(&v, "login"), "false") != "true") {
        *reason  = val_str(val_get(&v, "reason"), "unknown");
        *message = val_str(val_get(&v, "message"));
        return false;
    }

    cl->first  = unquote(val_str(val_get(&v, "first_name"), first.c_str()));
    cl->last   = unquote(val_str(val_get(&v, "last_name"),  last.c_str()));
    if (!uuid_parse(val_str(val_get(&v, "agent_id")).c_str(), &cl->agent_id) ||
        !uuid_parse(val_str(val_get(&v, "session_id")).c_str(), &cl->session_id)) {
        *reason = "protocol"; *message = "login reply lacks agent/session id";
        return false;
    }
    uuid_parse(val_str(val_get(&v, "secure_session_id")).c_str(), &cl->secure_session_id);
    cl->circuit_code = (uint32_t)val_int(val_get(&v, "circuit_code"));

    std::string ip   = val_str(val_get(&v, "sim_ip"));
    long        port = (long)val_int(val_get(&v, "sim_port"));
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof peer);
    peer.sin_family = AF_INET;
    peer.sin_port   = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip.c_str(), &peer.sin_addr) != 1 || port <= 0) {
        *reason = "protocol"; *message = "login reply has bad sim_ip/sim_port: " + ip;
        return false;
    }
    cl->cur.peer     = peer;
    cl->cur.seed_cap = val_str(val_get(&v, "seed_capability"));
    cl->login_handle = ((uint64_t)val_int(val_get(&v, "region_x")) << 32) |
                        (uint64_t)val_int(val_get(&v, "region_y"));
    cl->cur.handle   = cl->login_handle;

    const Val* bl = val_get(&v, "buddy-list");
    if (!bl) bl = val_get(&v, "buddy_list");
    if (bl && bl->t == Val::ARR) {
        VLOG(cl, "login response buddy-list count: %zu", bl->vals.size());
        for (size_t i = 0; i < bl->vals.size(); i++) {
            const Val* b = &bl->vals[i];
            VLOG(cl, "buddy entry raw [%zu]: %s", i, val_dump(b).c_str());
            Uuid id;
            std::string name;
            bool online = false;
            if (parse_friend_entry(b, &id, &name, &online)) {
                cl->friends.push_back({id, name, online});
                known_add(cl, id, name);
                VLOG(cl, "friend [login]: %s (%s) online=%d", name.c_str(), uuid_str(id).c_str(), online);
            }
        }
    } else {
        VLOG(cl, "login response has no buddy-list");
    }

    load_friends(cl);
    load_landmarks(cl);

    const Val* inv_root = val_get(&v, "inventory-root");
    if (inv_root && inv_root->t == Val::ARR && !inv_root->vals.empty()) {
        const Val* root_map = &inv_root->vals[0];
        const Val* fid = val_get(root_map, "folder_id");
        if (fid && fid->t == Val::STR) {
            uuid_parse(fid->s.c_str(), &cl->inventory_root_id);
            InventoryFolder root_f;
            root_f.id = cl->inventory_root_id;
            memset(&root_f.parent_id, 0, sizeof root_f.parent_id);
            root_f.name = "My Inventory";
            cl->inventory_folders[uuid_str(cl->inventory_root_id)] = root_f;
            VLOG(cl, "inventory root folder id: %s", uuid_str(cl->inventory_root_id).c_str());
        }
    }

    *message = val_str(val_get(&v, "message"));
    return true;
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

static bool circuit_init(Circuit* c, const struct sockaddr_in* peer)
{
    bool v = c->open ? c->verbose : false;
    *c = Circuit();
    c->fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (c->fd < 0) return false;
    fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL, 0) | O_NONBLOCK);
    c->peer    = *peer;
    c->open    = true;
    c->last_rx = now_s();
    c->verbose = v;
    return true;
}

static void circuit_close(Circuit* c)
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

static void send_msg(Circuit* c, uint32_t key, const Buf& body, bool reliable)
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

static void flush_acks(Circuit* c)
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

static void resend_due(Client* cl, Circuit* c, double t)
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

static void agent_block(Client* cl, Buf& b)
{
    put_uuid(b, cl->agent_id);
    put_uuid(b, cl->session_id);
}

static void send_agent_update(Client* cl, Circuit* c)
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

static void send_handshake(Client* cl, Circuit* c)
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

static void send_chat(Client* cl, const std::string& text, int type)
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
static void parcel_say(Client* cl, const std::vector<std::string>& lines)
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
static int32_t send_parcel_request(Client* cl)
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

static void send_im(Client* cl, const Uuid& to, const std::string& text)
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

static void http_cancel(Client* cl, HttpReq* r)
{
    if (!r->active) return;
    curl_multi_remove_handle(cl->multi, r->easy);
    curl_easy_cleanup(r->easy);
    if (r->hdrs) curl_slist_free_all(r->hdrs);
    r->easy = NULL; r->hdrs = NULL; r->active = false;
}

static void http_start(Client* cl, HttpReq* r, int kind, const std::string& url,
                       const std::string& body, long timeout_s, bool is_get = false)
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

static void seed_fetch(Client* cl, const std::string& url)
{
    if (url.empty()) return;
    http_start(cl, &cl->seed, HK_SEED, url,
               "<llsd><array><string>EventQueueGet</string><string>Friends</string><string>BuddyList</string><string>GetFriendList</string><string>MapAgentFriends</string><string>AvatarNameLookup</string><string>GetDisplayNames</string><string>FetchInventoryDescendents</string><string>FetchInventoryDescendents2</string><string>FetchInventory</string><string>FetchInventory2</string></array></llsd>", 30);
}

static void friends_fetch(Client* cl, const std::string& url)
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

static void check_and_fetch_names(Client* cl)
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
static void friends_notify(Client* cl, Rd* r, bool online)
{
    int n = rd_u8(r);
    for (int k = 0; k < n && !r->err; k++) {
        Uuid id = rd_uuid(r);
        if (r->err) break;
        for (size_t i = 0; i < cl->friends.size(); i++) {
            if (!uuid_eq(cl->friends[i].id, id)) continue;
            if (cl->friends[i].online != online) {
                cl->friends[i].online = online;
                say_line("* %s %s", clean(cl->friends[i].name).c_str(), online ? "came online" : "went offline");
            }
            break;
        }
    }
}

/* Folder/asset type numbers of the SL protocol (LLFolderType / LLAssetType). */
enum { INV_FT_LANDMARK = 3, INV_FT_FAVORITE = 23, INV_AT_LANDMARK = 3 };
static const int INV_BATCH = 5;                         /* folders per request, like the viewer */

/* Request the next batch of pending folders (children of each: subfolders and items). */
static void inventory_request_next(Client* cl)
{
    std::string body = "<llsd><map><key>folders</key><array>";
    for (int n = 0; n < INV_BATCH && !cl->inventory_pending.empty(); n++) {
        std::string id = uuid_str(cl->inventory_pending.front());
        cl->inventory_pending.erase(cl->inventory_pending.begin());
        body += "<map><key>folder_id</key><uuid>" + id + "</uuid>"
                "<key>owner_id</key><uuid>" + uuid_str(cl->agent_id) + "</uuid>"
                "<key>sort_order</key><integer>0</integer>"
                "<key>fetch_folders</key><boolean>1</boolean>"
                "<key>fetch_items</key><boolean>1</boolean></map>";
    }
    body += "</array></map></llsd>";
    http_start(cl, &cl->inventory_req, HK_INVENTORY, cl->inventory_url, body, 30);
}

/* FetchInventoryDescendents2 is not recursive: asking for the inventory root only lists the
 * *names* of its subfolders. Landmarks live inside Landmarks (and Favorites), so walk
 * root -> Landmarks/Favorites -> their subfolders, one batch per reply (see on_inventory). */
static void inventory_fetch(Client* cl, const std::string& url)
{
    if (url.empty() || cl->inventory_req.active || !cl->inventory_pending.empty()) return;
    if (uuid_is_zero(cl->inventory_root_id)) {
        say_line("* inventory root folder unknown, cannot fetch landmarks");
        return;
    }
    cl->inventory_url = url;
    cl->inventory_seen.clear();
    cl->inventory_seen.insert(uuid_str(cl->inventory_root_id));
    cl->inventory_in_root = true;
    cl->inventory_pending.push_back(cl->inventory_root_id);
    inventory_request_next(cl);
}

static bool parse_landmark_asset_text(const char* buffer, size_t buffer_size, Uuid* region_id, float pos[3])
{
    unsigned int version = 0;
    int chars_read = 0;
    int chars_read_total = 0;
    int count = sscanf(buffer, "Landmark version %u\n%n", &version, &chars_read);
    chars_read_total += chars_read;
    if (count != 1 || chars_read_total >= (int)buffer_size) return false;

    if (version == 1) {
        double px = 128, py = 128, pz = 30;
        count = sscanf(buffer + chars_read_total, "position %lf %lf %lf\n%n", &px, &py, &pz, &chars_read);
        if (count == 3) {
            pos[0] = (float)px;
            pos[1] = (float)py;
            pos[2] = (float)pz;
            return true;
        }
    } else if (version == 2) {
        char reg_str[256];
        count = sscanf(buffer + chars_read_total, "region_id %254s\n%n", reg_str, &chars_read);
        chars_read_total += chars_read;
        if (count != 1) return false;
        uuid_parse(reg_str, region_id);

        double lx = 128, ly = 128, lz = 30;
        count = sscanf(buffer + chars_read_total, "local_pos %lf %lf %lf\n%n", &lx, &ly, &lz, &chars_read);
        if (count == 3) {
            pos[0] = (float)lx;
            pos[1] = (float)ly;
            pos[2] = (float)lz;
            return true;
        }
    }
    return false;
}

static void inventory_add_landmark(Client* cl, const std::string& name, const Uuid& asset, size_t* changed)
{
    std::string loc = uuid_str(asset);                  /* location holds the asset id, /tp uses it */
    for (size_t k = 0; k < cl->landmarks.size(); k++) {
        if (lower(cl->landmarks[k].name) == lower(name)) {
            if (cl->landmarks[k].location != loc || !uuid_eq(cl->landmarks[k].asset_id, asset)) {
                cl->landmarks[k].location = loc;
                cl->landmarks[k].asset_id = asset;
                (*changed)++;
            }
            return;
        }
    }
    Landmark lm;
    lm.name = name;
    lm.location = loc;
    lm.asset_id = asset;
    memset(&lm.region_id, 0, sizeof lm.region_id);
    lm.pos[0] = 128; lm.pos[1] = 128; lm.pos[2] = 30;
    cl->landmarks.push_back(lm);
    (*changed)++;
}

std::string get_inventory_folder_path(const Client* cl, const Uuid& folder_id)
{
    if (uuid_is_zero(folder_id) || uuid_eq(folder_id, cl->inventory_root_id)) return "/";
    std::vector<std::string> parts;
    Uuid curr_id = folder_id;
    int depth = 0;
    while (!uuid_is_zero(curr_id) && !uuid_eq(curr_id, cl->inventory_root_id) && depth < 32) {
        auto it = cl->inventory_folders.find(uuid_str(curr_id));
        if (it == cl->inventory_folders.end()) break;
        parts.push_back(it->second.name);
        curr_id = it->second.parent_id;
        depth++;
    }
    std::string path;
    for (int i = (int)parts.size() - 1; i >= 0; i--) {
        path += "/" + parts[i];
    }
    return path.empty() ? "/" : path;
}

std::string get_inventory_item_path(const Client* cl, const InventoryItem& item)
{
    std::string folder_path = get_inventory_folder_path(cl, item.folder_id);
    if (folder_path == "/") return "/" + item.name;
    return folder_path + "/" + item.name;
}

static const InventoryFolder* find_folder_by_path(const Client* cl, const std::string& query_raw)
{
    std::string q = trim(query_raw);
    if (q.empty() || q == "/" || q == ".") {
        if (!uuid_is_zero(cl->inventory_root_id)) {
            auto it = cl->inventory_folders.find(uuid_str(cl->inventory_root_id));
            if (it != cl->inventory_folders.end()) {
                return &it->second;
            }
        }
        for (auto const& pair : cl->inventory_folders) {
            if (uuid_is_zero(pair.second.parent_id)) {
                return &pair.second;
            }
        }
        return nullptr;
    }

    if (q == "..") {
        if (cl->current_inv_path == "/" || cl->current_inv_path.empty()) {
            return find_folder_by_path(cl, "/");
        }
        size_t last_slash = cl->current_inv_path.find_last_of('/');
        if (last_slash == 0 || last_slash == std::string::npos) {
            return find_folder_by_path(cl, "/");
        }
        std::string parent_path = cl->current_inv_path.substr(0, last_slash);
        if (parent_path.empty()) parent_path = "/";
        return find_folder_by_path(cl, parent_path);
    }

    std::string q_lower = lower(q);

    if (q[0] == '/') {
        for (auto const& pair : cl->inventory_folders) {
            std::string fpath = lower(get_inventory_folder_path(cl, pair.second.id));
            if (fpath == q_lower) {
                return &pair.second;
            }
        }
        return nullptr;
    }

    if (!cl->current_inv_path.empty() && cl->current_inv_path != "/") {
        std::string rel_path = cl->current_inv_path + "/" + q;
        for (auto const& pair : cl->inventory_folders) {
            std::string fpath = lower(get_inventory_folder_path(cl, pair.second.id));
            if (fpath == lower(rel_path)) {
                return &pair.second;
            }
        }
    }

    std::string root_rel_path = "/" + q;
    for (auto const& pair : cl->inventory_folders) {
        std::string fpath = lower(get_inventory_folder_path(cl, pair.second.id));
        if (fpath == lower(root_rel_path)) {
            return &pair.second;
        }
    }

    for (auto const& pair : cl->inventory_folders) {
        if (lower(pair.second.name) == q_lower) {
            return &pair.second;
        }
    }

    return nullptr;
}

static const Landmark* find_landmark(const Client* cl, const std::string& query_raw)
{
    std::string q = lower(trim(query_raw));
    if (q.empty()) return nullptr;
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        if (lower(cl->landmarks[i].name) == q) return &cl->landmarks[i];
    }
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        if (lower(cl->landmarks[i].name).find(q) != std::string::npos ||
            lower(cl->landmarks[i].location).find(q) != std::string::npos) {
            return &cl->landmarks[i];
        }
    }
    return nullptr;
}

static const InventoryItem* find_inventory_item(const Client* cl, const std::string& query_raw)
{
    std::string q = lower(trim(query_raw));
    if (q.empty()) return nullptr;
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        if (lower(get_inventory_item_path(cl, cl->inventory_items[i])) == q) {
            return &cl->inventory_items[i];
        }
    }
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        if (lower(cl->inventory_items[i].name) == q) {
            return &cl->inventory_items[i];
        }
    }
    return nullptr;
}

/* One FetchInventoryDescendents2 reply: {folders: [{categories: [...], items: [...]}, ...]}.
 * Queues subfolders and populates inventory tree (folders and items). */
static void inventory_parse_reply(Client* cl, const Val* root, size_t* changed)
{
    const Val* folders = val_get(root, "folders");
    if (!folders || folders->t != Val::ARR) return;
    for (size_t i = 0; i < folders->vals.size(); i++) {
        const Val* f = &folders->vals[i];
        Uuid parent_folder_id;
        const Val* pfv = val_get(f, "folder_id");
        if (pfv) uuid_parse(val_str(pfv).c_str(), &parent_folder_id);

        const Val* cats = val_get(f, "categories");
        for (size_t k = 0; cats && cats->t == Val::ARR && k < cats->vals.size(); k++) {
            const Val* c = &cats->vals[k];
            const Val* idv = val_get(c, "category_id");
            if (!idv) idv = val_get(c, "folder_id");
            Uuid id;
            if (!idv || !uuid_parse(val_str(idv).c_str(), &id)) continue;
            std::string name = val_str(val_get(c, "name"));

            Uuid p_id = parent_folder_id;
            const Val* pidv = val_get(c, "parent_id");
            if (pidv) {
                uuid_parse(val_str(pidv).c_str(), &p_id);
            }

            InventoryFolder folder;
            folder.id = id;
            folder.parent_id = p_id;
            folder.name = name.empty() ? "Folder" : name;
            cl->inventory_folders[uuid_str(id)] = folder;

            if (!uuid_is_zero(id) && cl->inventory_seen.insert(uuid_str(id)).second) {
                cl->inventory_pending.push_back(id);
            }
        }

        const Val* items = val_get(f, "items");
        for (size_t k = 0; items && items->t == Val::ARR && k < items->vals.size(); k++) {
            const Val* it = &items->vals[k];
            const Val* idv = val_get(it, "item_id");
            Uuid item_id;
            if (!idv || !uuid_parse(val_str(idv).c_str(), &item_id)) continue;

            std::string name = val_str(val_get(it, "name"));
            if (name.empty()) name = "Item";
            int type = val_int(val_get(it, "type"), -1);
            int inv_type = val_int(val_get(it, "inv_type"), -1);
            Uuid asset_id;
            const Val* asv = val_get(it, "asset_id");
            if (asv) uuid_parse(val_str(asv).c_str(), &asset_id);

            Uuid f_id = parent_folder_id;
            const Val* fidv = val_get(it, "folder_id");
            if (fidv) uuid_parse(val_str(fidv).c_str(), &f_id);

            bool found_item = false;
            for (size_t idx = 0; idx < cl->inventory_items.size(); idx++) {
                if (uuid_eq(cl->inventory_items[idx].id, item_id)) {
                    cl->inventory_items[idx].name = name;
                    cl->inventory_items[idx].folder_id = f_id;
                    cl->inventory_items[idx].type = type;
                    cl->inventory_items[idx].inv_type = inv_type;
                    cl->inventory_items[idx].asset_id = asset_id;
                    found_item = true;
                    break;
                }
            }
            if (!found_item) {
                InventoryItem inv_item;
                inv_item.id = item_id;
                inv_item.folder_id = f_id;
                inv_item.name = name;
                inv_item.type = type;
                inv_item.inv_type = inv_type;
                inv_item.asset_id = asset_id;
                cl->inventory_items.push_back(inv_item);
            }

            if (type == INV_AT_LANDMARK || inv_type == INV_AT_LANDMARK) {
                if (!uuid_is_zero(asset_id)) {
                    inventory_add_landmark(cl, name, asset_id, changed);
                }
            }
        }
    }
}

static void on_inventory(Client* cl, long status, const std::string& resp)
{
    VLOG(cl, "inventory response status %ld, len %zu, resp: %s", status, resp.size(), resp.c_str());
    Val v;
    if (status != 200 || !llsd_parse(resp, &v)) {
        cl->inventory_pending.clear();                  /* give up on this crawl, /lmark fetch retries */
        cl->inventory_in_root = false;
        if (status == 200) say_line("* landmark fetch failed (unparseable reply)");
        else               say_line("* landmark fetch failed (HTTP %ld)", status);
        return;
    }
    size_t changed = 0;
    inventory_parse_reply(cl, &v, &changed);
    cl->inventory_in_root = false;
    if (changed > 0) {
        save_landmarks(cl);
        VLOG(cl, "loaded %zu new/updated landmarks from inventory capability (total: %zu)", changed, cl->landmarks.size());
    }
    if (!cl->inventory_pending.empty()) inventory_request_next(cl);
    else cl->inventory_done = true;
}

static void eq_poll(Client* cl)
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

static void tp_reset(Client* cl) { cl->tp = TP_IDLE; cl->tp_deadline = 0; }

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

static void start_teleport(Client* cl, const std::string& region, const float pos[3])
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
static void start_landmark_teleport(Client* cl, const Uuid& asset_id, const std::string& name)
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

static void http_pump(Client* cl)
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

/* ================================================================== */
/* connect / tick / logout                                             */
/* ================================================================== */

/* send_chat() keeps at most this many bytes of a chat message and drops the rest, so the pipe must
 * never hand it more: pieces are cut here, and a piece never ends inside a UTF-8 character. */
static const size_t PIPE_MSG_MAX = 1023;

static std::string pipe_cut(const std::string& s)
{
    std::string part = utf8_trunc(s, PIPE_MSG_MAX);
    return part.empty() ? s.substr(0, PIPE_MSG_MAX) : part;     /* not UTF-8 at all: cut by bytes */
}

/* Lines taken from the pipe file, handled like typed input.  Commands run one by one; a run of plain
 * lines becomes ONE multi-line chat message (up to PIPE_MSG_MAX bytes, longer lines are cut). */
static void pipe_dispatch(Client* cl, const std::vector<std::string>& parsed_lines)
{
    std::string current_msg;
    auto flush_msg = [&](const std::string& m) {
        std::string trimmed = trim(m);
        if (!trimmed.empty()) {
            client_command(cl, trimmed);
        }
    };

    for (size_t i = 0; i < parsed_lines.size(); i++) {
        std::string line_str = parsed_lines[i];
        bool is_cmd = (!line_str.empty() && line_str[0] == '/');

        if (is_cmd) {
            if (!current_msg.empty()) {
                flush_msg(current_msg);
                current_msg.clear();
            }
            while (line_str.size() > PIPE_MSG_MAX) {
                std::string part = pipe_cut(line_str);
                line_str = line_str.substr(part.size());
                flush_msg(part);
            }
            flush_msg(line_str);
        } else {
            while (line_str.size() > PIPE_MSG_MAX) {
                std::string part = pipe_cut(line_str);
                line_str = line_str.substr(part.size());
                if (!current_msg.empty()) {
                    flush_msg(current_msg);
                    current_msg.clear();
                }
                flush_msg(part);
            }
            if (current_msg.empty()) {
                current_msg = line_str;
            } else {
                if (current_msg.size() + 1 + line_str.size() <= PIPE_MSG_MAX) {
                    current_msg += "\n" + line_str;
                } else {
                    flush_msg(current_msg);
                    current_msg = line_str;
                }
            }
        }
    }
    if (!current_msg.empty()) {
        flush_msg(current_msg);
    }
}

/* How long a line without a newline may sit in the pipe before it is sent anyway.  A writer that
 * produces a line in pieces (a bot streaming text, printf, echo -n) is not cut in the middle. */
static const double PIPE_IDLE_FLUSH = 0.5;

/* slpipein: lines written to /tmp/slpipein_<First>_<Last> are handled as if they were typed.
 *
 * The file is a drop box: everything in it is consumed and the file is emptied again.  Following
 * it by offset (like tail -f) cannot tell "appended" apart from "overwritten with something at
 * least as long" (echo msg > file), from an identical rewrite, or from rm + recreate when the
 * inode gets reused, so such messages were lost or cut in the middle. */
void client_check_pipe(Client* cl)
{
    if (cl->pipe_path.empty()) return;

    std::string data;
    struct stat st;
    if (stat(cl->pipe_path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        int fd = open(cl->pipe_path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            if (!cl->pipe_warned) {
                cl->pipe_warned = true;
                say_line("* cannot use %s: %s", cl->pipe_path.c_str(), strerror(errno));
            }
            return;
        }
        const size_t cap = 1u << 20;                    /* a runaway writer must not stall the UI */
        char buf[4096];
        for (;;) {
            ssize_t n;
            while ((n = read(fd, buf, sizeof buf)) > 0 && data.size() < cap) data.append(buf, (size_t)n);
            struct stat st2;
            /* more may have been appended while we read: go round again until the size is stable */
            if (n < 0 || data.size() >= cap || fstat(fd, &st2) != 0 || (size_t)st2.st_size <= data.size()) break;
        }
        /* empty it before acting on the data, so a failure here cannot make us repeat the lines */
        if (ftruncate(fd, 0) != 0) {
            if (!cl->pipe_warned) {
                cl->pipe_warned = true;
                say_line("* cannot empty %s: %s", cl->pipe_path.c_str(), strerror(errno));
            }
            close(fd);
            return;
        }
        close(fd);
        /* a writer that kept its own file offset across our truncate leaves a hole of NULs */
        data.erase(std::remove(data.begin(), data.end(), '\0'), data.end());
    }

    double now = now_s();
    std::vector<std::string> lines;
    if (!data.empty()) {
        std::string chunk = cl->pipe_leftover + data;
        cl->pipe_leftover.clear();
        size_t pos = 0;
        for (;;) {
            size_t nl = chunk.find('\n', pos);
            if (nl == std::string::npos) { cl->pipe_leftover = chunk.substr(pos); break; }
            std::string line = chunk.substr(pos, nl - pos);
            if (!line.empty() && line[line.size() - 1] == '\r') line.resize(line.size() - 1);
            lines.push_back(line);
            pos = nl + 1;
        }
        cl->pipe_leftover_at = now;
    } else if (!cl->pipe_leftover.empty() && now - cl->pipe_leftover_at >= PIPE_IDLE_FLUSH) {
        std::string line = cl->pipe_leftover;
        cl->pipe_leftover.clear();
        if (!line.empty() && line[line.size() - 1] == '\r') line.resize(line.size() - 1);
        lines.push_back(line);
    }
    if (!lines.empty()) pipe_dispatch(cl, lines);
}

void client_connect(Client* cl)
{
    struct sockaddr_in peer = cl->cur.peer;
    std::string seed = cl->cur.seed_cap;
    uint64_t handle = cl->cur.handle;
    if (!circuit_init(&cl->cur, &peer)) { say_line("* socket() failed"); cl->done = true; return; }
    cl->cur.seed_cap = seed;
    cl->cur.handle = handle;
    cl->cur.verbose = cl->verbose;
    cl->nxt.fd = -1;
    cl->pos[0] = 128; cl->pos[1] = 128; cl->pos[2] = 30;
    cl->multi = curl_multi_init();
    cl->next_agent_update = now_s() + 0.5;
    send_handshake(cl, &cl->cur);
    seed_fetch(cl, seed);

    std::string av = cl->first + "_" + cl->last;
    for (size_t i = 0; i < av.size(); i++) {
        if (av[i] == ' ' || av[i] == '.') av[i] = '_';
    }
    g_active_client = cl;

    cl->pipe_path = "/tmp/slpipein_" + av;
    /* fresh and empty (old lines are not replayed); 0600 + O_NOFOLLOW so nobody else can speak
     * through our avatar or point the path at one of our files */
    int pfd = open(cl->pipe_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    int perr = errno;
    cl->pipe_leftover.clear();
    cl->pipe_leftover_at = 0;
    cl->pipe_warned = false;
    if (pfd >= 0) {
        close(pfd);
        say_line("* pipe input monitor active: %s", cl->pipe_path.c_str());
    } else {
        say_line("* pipe input disabled, cannot create %s: %s", cl->pipe_path.c_str(), strerror(perr));
        cl->pipe_path.clear();
    }

    /* slpipeout: everything shown (see say_line) is appended here.  Same precautions as the input
     * file, and 0600 matters even more: this file carries IMs */
    cl->pipe_out_path = "/tmp/slpipeout_" + av;
    int ofd = open(cl->pipe_out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    int oerr = errno;
    if (ofd >= 0) {
        struct stat st;
        close(ofd);
        cl->pipe_out_exists = true;
        if (stat(cl->pipe_out_path.c_str(), &st) == 0) {
            cl->pipe_out_inode = st.st_ino;
            cl->pipe_out_offset = st.st_size;
        } else {
            cl->pipe_out_inode = 0;
            cl->pipe_out_offset = 0;
        }
        say_line("* pipe output monitor active: %s", cl->pipe_out_path.c_str());
    } else {
        say_line("* pipe output disabled, cannot create %s: %s", cl->pipe_out_path.c_str(), strerror(oerr));
        cl->pipe_out_path.clear();
        cl->pipe_out_exists = false;
    }
}

void client_tick(Client* cl)
{
    double t = now_s();
    http_pump(cl);

    /* piped input waits while a teleport is in flight: chat sent to the circuit being left is lost */
    if (cl->tp == TP_IDLE && !cl->logging_out) client_check_pipe(cl);

    if (cl->parcel_report_seq != 0 && t >= cl->parcel_report_deadline) {
        cl->parcel_report_seq = 0;
        parcel_say(cl, std::vector<std::string>(1, "* no parcel info received from the sim"));
    }

    if (cl->eq_retry_at > 0 && t >= cl->eq_retry_at) {
        cl->eq_retry_at = 0;
        eq_poll(cl);
    }

    flush_acks(&cl->cur);
    flush_acks(&cl->nxt);

    if (t >= cl->next_resend) {
        cl->next_resend = t + 0.5;
        resend_due(cl, &cl->cur, t);
        resend_due(cl, &cl->nxt, t);
    }

    if (t >= cl->next_agent_update && !cl->logging_out) {
        cl->next_agent_update = t + 0.5;
        if (cl->tp == TP_ARRIVING) send_agent_update(cl, &cl->nxt);
        else                       send_agent_update(cl, &cl->cur);
    }

    if (cl->tp != TP_IDLE && cl->tp_deadline > 0 && t > cl->tp_deadline) {
        say_line("* teleport timed out");
        if (cl->tp == TP_ARRIVING) circuit_close(&cl->nxt);
        tp_reset(cl);
    }

    if (cl->logging_out && t >= cl->logout_deadline) cl->done = true;

    if (!cl->logging_out && cl->cur.open && t - cl->cur.last_rx > 60.0 && cl->tp != TP_ARRIVING) {
        say_line("* no packets from the simulator for 60s, giving up");
        cl->done = true;
    }
}

void client_logout(Client* cl)
{
    if (cl->logging_out) return;
    cl->logging_out = true;
    cl->logout_deadline = now_s() + 5.0;
    if (!cl->cur.open) { cl->done = true; return; }
    Buf b;
    agent_block(cl, b);
    send_msg(&cl->cur, MSG_LogoutRequest, b, true);
    say_line("* logging out...");
}

void client_shutdown(Client* cl)
{
    if (cl->multi) {
        http_cancel(cl, &cl->seed);
        http_cancel(cl, &cl->eq);
        curl_multi_cleanup(cl->multi);
        cl->multi = NULL;
    }
    circuit_close(&cl->cur);
    circuit_close(&cl->nxt);
}

/* ================================================================== */
/* console commands                                                    */
/* ================================================================== */

static void split_word(const std::string& s, std::string* word, std::string* rest)
{
    size_t a = 0;
    while (a < s.size() && isspace((unsigned char)s[a])) a++;
    size_t b = a;
    while (b < s.size() && !isspace((unsigned char)s[b])) b++;
    *word = s.substr(a, b - a);
    *rest = trim(s.substr(b));
}

/* target of /im: uuid, "quoted name", or a word matched against names we have seen */
static bool resolve_target(Client* cl, std::string* args, Uuid* out)
{
    std::string a = trim(*args);
    if (a.empty()) return false;
    if (a[0] == '"') {
        size_t q = a.find('"', 1);
        if (q == std::string::npos) return false;
        std::string who = a.substr(1, q - 1);
        std::string rest = trim(a.substr(q + 1));
        *args = rest;
        if (uuid_parse(who.c_str(), out)) return true;
        std::string w = lower(who);
        int hits = 0;
        Uuid match_id = uuid_zero();
        for (size_t i = 0; i < cl->known.size(); i++) {
            if (lower(cl->known[i].name) == w) { match_id = cl->known[i].id; hits++; }
        }
        if (hits == 1) { *out = match_id; return true; }
    }

    // Try matching 2-word name first (e.g. "First Last" message)
    std::string w1, r1;
    split_word(a, &w1, &r1);
    std::string w2, r2;
    split_word(r1, &w2, &r2);
    if (!w2.empty()) {
        std::string candidate = w1 + " " + w2;
        std::string candidate_lower = lower(candidate);
        for (size_t i = 0; i < cl->known.size(); i++) {
            if (lower(cl->known[i].name) == candidate_lower) {
                *out = cl->known[i].id;
                *args = r2;
                return true;
            }
        }
    }

    std::string who, rest;
    split_word(a, &who, &rest);
    *args = rest;
    if (uuid_parse(who.c_str(), out)) return true;

    std::string w = lower(who);
    int hits = 0;
    Uuid match_id = uuid_zero();
    for (int pass = 0; pass < 3 && hits == 0; pass++)   /* exact, prefix, substring */
        for (size_t i = 0; i < cl->known.size(); i++) {
            std::string n = lower(cl->known[i].name);
            bool ok = pass == 0 ? n == w : pass == 1 ? n.compare(0, w.size(), w) == 0 : n.find(w) != std::string::npos;
            if (ok) { match_id = cl->known[i].id; hits++; }
        }
    if (hits == 0) { say_line("* don't know anyone matching '%s' (use their UUID)", clean(who).c_str()); return false; }
    if (hits > 1)  { say_line("* '%s' is ambiguous, be more specific or use /who", clean(who).c_str()); return false; }
    *out = match_id;
    return true;
}

static bool is_number(const std::string& s)
{
    if (s.empty()) return false;
    char* e;
    strtod(s.c_str(), &e);
    return *e == 0;
}

/* "Region", "Region x y z", "Region/x/y/z" (spaces allowed in the region name) */
static std::string parse_tp_args(std::string a, float pos[3])
{
    pos[0] = 128; pos[1] = 128; pos[2] = 30;
    for (size_t i; (i = a.find("%20")) != std::string::npos; ) a.replace(i, 3, " ");
    if (a.find('/') != std::string::npos) {
        std::vector<std::string> parts;
        size_t s = 0;
        for (;;) {
            size_t i = a.find('/', s);
            parts.push_back(trim(a.substr(s, i == std::string::npos ? i : i - s)));
            if (i == std::string::npos) break;
            s = i + 1;
        }
        for (size_t k = 1; k < parts.size() && k <= 3; k++) pos[k - 1] = (float)atof(parts[k].c_str());
        return parts[0];
    }
    std::vector<std::string> tok;
    size_t s = 0;
    while (s < a.size()) {
        while (s < a.size() && isspace((unsigned char)a[s])) s++;
        size_t e = s;
        while (e < a.size() && !isspace((unsigned char)a[e])) e++;
        if (e > s) tok.push_back(a.substr(s, e - s));
        s = e;
    }
    size_t nnum = 0;
    while (nnum < 3 && nnum + 1 < tok.size() && is_number(tok[tok.size() - 1 - nnum])) nnum++;
    if (nnum == 1) nnum = 0;                            /* a lone number is part of the name */
    for (size_t k = 0; k < nnum; k++) pos[k] = (float)atof(tok[tok.size() - nnum + k].c_str());
    std::string name;
    for (size_t k = 0; k + nnum < tok.size(); k++) { if (k) name += ' '; name += tok[k]; }
    return name;
}

static std::string get_config_path(const std::string& filename) {
    const char* home = getenv("HOME");
    std::string dir = home ? std::string(home) + "/.slchat" : ".slchat";
    struct stat st;
    if (stat(dir.c_str(), &st) != 0) {
        mkdir(dir.c_str(), 0755);
    }
    return dir + "/" + filename;
}

static void save_friends(Client* cl)
{
    std::string path = get_config_path("slchat_friends.txt");
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return;
    for (size_t i = 0; i < cl->friends.size(); i++) {
        fprintf(f, "%s %d %s\n", uuid_str(cl->friends[i].id).c_str(), cl->friends[i].online ? 1 : 0, cl->friends[i].name.c_str());
    }
    fclose(f);
}

static void load_friends(Client* cl)
{
    std::string path = get_config_path("slchat_friends.txt");
    FILE* f = fopen(path.c_str(), "r");
    if (!f) {
        VLOG(cl, "slchat_friends.txt not found");
        return;
    }
    char buf[1024];
    size_t count = 0;
    while (fgets(buf, sizeof buf, f)) {
        std::string line = trim(buf);
        if (line.empty() || line[0] == '#') continue;
        size_t sp1 = line.find(' ');
        if (sp1 == std::string::npos) continue;
        std::string id_str = line.substr(0, sp1);
        size_t sp2 = line.find(' ', sp1 + 1);
        if (sp2 == std::string::npos) continue;
        /* field 2 is the online flag as it was when the last session ended; it says nothing about
         * now (the sim reports who is online after login), so it is not restored */
        std::string name = trim(line.substr(sp2 + 1));
        Uuid id;
        if (uuid_parse(id_str.c_str(), &id)) {
            if (name.empty()) name = uuid_str(id);
            bool found = false;
            for (size_t i = 0; i < cl->friends.size(); i++) {
                if (uuid_eq(cl->friends[i].id, id)) {
                    cl->friends[i].name = name;
                    found = true;
                    break;
                }
            }
            if (!found) {
                cl->friends.push_back({id, name, false});
                known_add(cl, id, name);
                count++;
            }
            VLOG(cl, "friend [file]: %s (%s)", name.c_str(), uuid_str(id).c_str());
        }
    }
    fclose(f);
    VLOG(cl, "loaded %zu friends from slchat_friends.txt (total friends: %zu)", count, cl->friends.size());
}

static void save_landmarks(Client* cl)
{
    std::string path = get_config_path("slchat_landmarks.txt");
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return;
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        fprintf(f, "%s | %s\n", cl->landmarks[i].name.c_str(), cl->landmarks[i].location.c_str());
    }
    fclose(f);
}

static void load_landmarks(Client* cl)
{
    std::string path = get_config_path("slchat_landmarks.txt");
    FILE* f = fopen(path.c_str(), "r");
    if (!f) {
        VLOG(cl, "slchat_landmarks.txt not found");
        return;
    }
    char buf[1024];
    size_t count = 0;
    while (fgets(buf, sizeof buf, f)) {
        std::string line = trim(buf);
        if (line.empty() || line[0] == '#') continue;
        size_t pipe = line.find(" | ");
        if (pipe == std::string::npos) continue;
        std::string name = trim(line.substr(0, pipe));
        std::string loc = trim(line.substr(pipe + 3));
        if (!name.empty() && !loc.empty()) {
            bool found = false;
            for (size_t i = 0; i < cl->landmarks.size(); i++) {
                if (lower(cl->landmarks[i].name) == lower(name)) {
                    cl->landmarks[i].location = loc;
                    found = true;
                    break;
                }
            }
            if (!found) {
                cl->landmarks.push_back({name, loc});
                count++;
            }
        }
    }
    fclose(f);
    VLOG(cl, "loaded %zu landmarks from slchat_landmarks.txt (total: %zu)", count, cl->landmarks.size());
}

static float avatar_distance(const float p1[3], const float p2[3])
{
    float dx = p1[0] - p2[0];
    float dy = p1[1] - p2[1];
    float dz = p1[2] - p2[2];
    return sqrtf(dx*dx + dy*dy + dz*dz);
}

struct NearbyCompare {
    float agent_pos[3];
    bool operator()(const RegionAvatar& a, const RegionAvatar& b) const {
        float da = (a.pos[0] - agent_pos[0])*(a.pos[0] - agent_pos[0]) +
                   (a.pos[1] - agent_pos[1])*(a.pos[1] - agent_pos[1]) +
                   (a.pos[2] - agent_pos[2])*(a.pos[2] - agent_pos[2]);
        float db = (b.pos[0] - agent_pos[0])*(b.pos[0] - agent_pos[0]) +
                   (b.pos[1] - agent_pos[1])*(b.pos[1] - agent_pos[1]) +
                   (b.pos[2] - agent_pos[2])*(b.pos[2] - agent_pos[2]);
        return da < db;
    }
};

static void print_help()
{
    say_line("plain text        say in local chat");
    say_line("//<command>       run a command and say its output in local chat");
    say_line("/shout /whisper   local chat, louder or quieter");
    say_line("/im <who> <text>  who = uuid, \"quoted name\" or a name seen in chat/IM");
    say_line("/r <text>         reply to the last IM sender");
    say_line("/tp Region [x y z]   also Region/x/y/z or /tp <landmark>");
    say_line("/tpto <who>       teleport to avatar in region");
    say_line("/tprequest <who>  send teleport request to avatar");
    say_line("/tpcrowd          teleport to largest avatar density cluster");
    say_line("/tpcrowdnext      teleport to next avatar density cluster");
    say_line("/lscrowds         list all found crowd clusters and members");
    say_line("/accept           accept the last teleport offer");
    say_line("/home             teleport home");
    say_line("/who              people seen so far");
    say_line("/nearby [dist]    list avatars in region (default 30m, 0=all)");
    say_line("/friendlist       list friends");
    say_line("/friend add <who> add friend");
    say_line("/friend remove <who> remove friend");
    say_line("/lmark [list|add|remove|info|fetch] manage landmarks");
    say_line("/lsinv [path]     list folder contents (ls-like directory view)");
    say_line("/cd [path]        change current inventory path");
    say_line("/objseek <name>   search inventory items and show full tree paths");
    say_line("/attach <name>    attach an object by name or full path");
    say_line("/detach <name>    detach an object by name or full path");
    say_line("/where            current region and position");
    say_line("/parcelmedia      media and music URL of the current parcel (/media)");
    say_line("/quit             log out");
}

struct AssetTypeMapping {
    int type;
    const char* name;
};

static const AssetTypeMapping G_ASSET_TYPES[] = {
    {AT_TEXTURE, "texture"},
    {AT_SOUND, "sound"},
    {AT_CALLINGCARD, "callingcard"},
    {AT_LANDMARK, "landmark"},
    {AT_SCRIPT, "script"},
    {AT_CLOTHING, "clothing"},
    {AT_OBJECT, "object"},
    {AT_NOTECARD, "notecard"},
    {AT_CATEGORY, "category"},
    {AT_LSL_TEXT, "lsltext"},
    {AT_LSL_BYTECODE, "lslbytecode"},
    {AT_TEXTURE_TGA, "texture_tga"},
    {AT_BODYPART, "bodypart"},
    {AT_SOUND_WAV, "sound_wav"},
    {AT_IMAGE_TGA, "image_tga"},
    {AT_IMAGE_JPEG, "image_jpeg"},
    {AT_ANIMATION, "animation"},
    {AT_GESTURE, "gesture"},
    {AT_SIMSTATE, "simstate"},
    {AT_LINK, "link"},
    {AT_LINK_FOLDER, "link_folder"},
    {AT_SNAPSHOT, "snapshot"},
    {AT_WAV, "wav"}
};

static const char* asset_type_name(int type)
{
    for (size_t i = 0; i < sizeof(G_ASSET_TYPES) / sizeof(G_ASSET_TYPES[0]); i++) {
        if (G_ASSET_TYPES[i].type == type) {
            return G_ASSET_TYPES[i].name;
        }
    }
    return "unknown";
}

static void cmd_say(Client* cl, const std::string& arg) { if (!arg.empty()) send_chat(cl, arg, CHAT_NORMAL); }
static void cmd_shout(Client* cl, const std::string& arg) { if (!arg.empty()) send_chat(cl, arg, CHAT_SHOUT); }
static void cmd_whisper(Client* cl, const std::string& arg) { if (!arg.empty()) send_chat(cl, arg, CHAT_WHISPER); }
static void cmd_im(Client* cl, const std::string& arg) {
    Uuid to;
    std::string text = arg;
    if (!resolve_target(cl, &text, &to)) return;
    if (text.empty()) { say_line("* usage: /im <who> <text>"); return; }
    send_im(cl, to, text);
    say_line("[IM to %s] %s", uuid_str(to).c_str(), clean(text).c_str());
}
static void cmd_r(Client* cl, const std::string& arg) {
    if (!cl->have_last_im) { say_line("* nobody to reply to yet"); return; }
    if (arg.empty()) { say_line("* usage: /r <text>"); return; }
    send_im(cl, cl->last_im_from, arg);
    say_line("[IM to %s] %s", uuid_str(cl->last_im_from).c_str(), clean(arg).c_str());
}
static void cmd_tp(Client* cl, const std::string& arg) {
    float pos[3];
    std::string name;
    std::string lookup_arg = trim(arg);
    bool matched_landmark = false;
    if (!lookup_arg.empty()) {
        const Landmark* lm = find_landmark(cl, lookup_arg);
        if (lm) {
            Uuid lm_asset;
            if (uuid_parse(lm->location.c_str(), &lm_asset) && !uuid_is_zero(lm_asset)) {
                start_landmark_teleport(cl, lm_asset, lm->name);
                return;
            }
            name = parse_tp_args(lm->location, pos);
            matched_landmark = true;
            say_line("* teleporting to landmark '%s' (%s)...", lm->name.c_str(), lm->location.c_str());
        }
    }
    if (!matched_landmark) {
        name = parse_tp_args(arg, pos);
    }
    if (name.empty()) { say_line("* usage: /tp Region [x y z] or /tp <landmark_name>"); return; }
    start_teleport(cl, name, pos);
}
static void cmd_lmark_list(Client* cl, const std::string& arg) {
    if (cl->landmarks.empty()) {
        say_line("* no saved landmarks (use /lmark add <name> [Region/x/y/z])");
    } else {
        say_line("* saved landmarks (%zu):", cl->landmarks.size());
        for (size_t i = 0; i < cl->landmarks.size(); i++) {
            say_line("  %s -> %s", cl->landmarks[i].name.c_str(), cl->landmarks[i].location.c_str());
        }
    }
}

static void cmd_lmark_add(Client* cl, const std::string& arg) {
    if (arg.empty()) {
        say_line("* usage: /lmark add <name> [Region/x/y/z]");
        return;
    }
    std::string lm_name, lm_loc;
    size_t first_space = arg.find(' ');
    if (first_space == std::string::npos) {
        lm_name = arg;
        char loc_buf[256];
        snprintf(loc_buf, sizeof loc_buf, "%s/%.0f/%.0f/%.0f", cl->cur.sim_name.c_str(), cl->pos[0], cl->pos[1], cl->pos[2]);
        lm_loc = loc_buf;
    } else {
        lm_name = arg.substr(0, first_space);
        lm_loc = trim(arg.substr(first_space + 1));
    }
    bool updated = false;
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        if (lower(cl->landmarks[i].name) == lower(lm_name)) {
            cl->landmarks[i].name = lm_name;
            cl->landmarks[i].location = lm_loc;
            updated = true;
            break;
        }
    }
    if (!updated) {
        cl->landmarks.push_back({lm_name, lm_loc});
    }
    save_landmarks(cl);
    say_line("* landmark saved: %s -> %s", lm_name.c_str(), lm_loc.c_str());
}

static void cmd_lmark_remove(Client* cl, const std::string& arg) {
    if (arg.empty()) {
        say_line("* usage: /lmark remove <name>");
        return;
    }
    const Landmark* lm = find_landmark(cl, arg);
    bool removed = false;
    if (lm) {
        for (auto it = cl->landmarks.begin(); it != cl->landmarks.end(); ) {
            if (it->name == lm->name) {
                say_line("* removed landmark: %s", it->name.c_str());
                it = cl->landmarks.erase(it);
                removed = true;
                break;
            } else {
                it++;
            }
        }
    }
    if (removed) save_landmarks(cl);
    else say_line("* landmark not found: %s", arg.c_str());
}

static void cmd_lmark_info(Client* cl, const std::string& arg) {
    if (arg.empty()) {
        say_line("* usage: /lmark info <name>");
        return;
    }
    const Landmark* lm = find_landmark(cl, arg);
    if (lm) {
        say_line("Landmark: %s", lm->name.c_str());
        say_line("  Location: %s", lm->location.c_str());
        if (!uuid_is_zero(lm->asset_id)) {
            say_line("  Asset ID: %s", uuid_str(lm->asset_id).c_str());
        }
        if (!uuid_is_zero(lm->region_id)) {
            say_line("  Region ID: %s", uuid_str(lm->region_id).c_str());
        }
        say_line("  Local Pos: %.1f, %.1f, %.1f", lm->pos[0], lm->pos[1], lm->pos[2]);
    } else {
        say_line("* landmark not found: %s", arg.c_str());
    }
}

static void cmd_lmark_fetch(Client* cl, const std::string& arg) {
    if (cl->inventory_url.empty()) {
        say_line("* no inventory fetch capability available yet");
    } else {
        inventory_fetch(cl, cl->inventory_url);
        say_line("* fetching landmarks from inventory capability...");
    }
}

struct SubCommandDef {
    const char* name;
    const char* usage;
    void (*handler)(Client* cl, const std::string& arg);
};

static const SubCommandDef G_LMARK_SUBCOMMANDS[] = {
    { "list",   "/lmark list", cmd_lmark_list },
    { "add",    "/lmark add <name> [Region/x/y/z]", cmd_lmark_add },
    { "remove", "/lmark remove <name>", cmd_lmark_remove },
    { "del",    "/lmark remove <name>", cmd_lmark_remove },
    { "info",   "/lmark info <name>", cmd_lmark_info },
    { "fetch",  "/lmark fetch", cmd_lmark_fetch },
};

static void cmd_lmark(Client* cl, const std::string& arg) {
    std::string subcmd, subarg;
    split_word(arg, &subcmd, &subarg);
    subcmd = lower(subcmd);
    if (subcmd.empty()) {
        cmd_lmark_list(cl, subarg);
        return;
    }
    for (size_t i = 0; i < sizeof(G_LMARK_SUBCOMMANDS) / sizeof(G_LMARK_SUBCOMMANDS[0]); i++) {
        if (subcmd == G_LMARK_SUBCOMMANDS[i].name) {
            G_LMARK_SUBCOMMANDS[i].handler(cl, subarg);
            return;
        }
    }
    say_line("* usage: /lmark [list|add|remove|fetch] ...");
}
static void cmd_tpto(Client* cl, const std::string& arg) {
    Uuid target_id;
    std::string target_arg = arg;
    if (!resolve_target(cl, &target_arg, &target_id)) return;
    float target_pos[3] = {128, 128, 30};
    for (size_t i = 0; i < cl->region_avatars.size(); i++) {
        if (uuid_eq(cl->region_avatars[i].id, target_id)) {
            memcpy(target_pos, cl->region_avatars[i].pos, sizeof target_pos);
            break;
        }
    }
    start_teleport(cl, cl->cur.sim_name, target_pos);
    say_line("* teleporting to avatar at <%.0f, %.0f, %.0f>...", target_pos[0], target_pos[1], target_pos[2]);
}
static void cmd_tprequest(Client* cl, const std::string& arg) {
    Uuid target_id;
    std::string target_arg = arg;
    if (!resolve_target(cl, &target_arg, &target_id)) return;
    send_im(cl, target_id, "Teleport request");
    say_line("* sent teleport request to %s", uuid_str(target_id).c_str());
}
static void compute_crowds(Client* cl) {
    cl->crowds.clear();
    if (cl->region_avatars.empty()) return;

    float radius = 10.0f;          // 10m radius circle
    float min_separation = 25.0f;  // Minimum separation distance between distinct crowd centers

    for (size_t i = 0; i < cl->region_avatars.size(); i++) {
        float cx = cl->region_avatars[i].pos[0];
        float cy = cl->region_avatars[i].pos[1];

        int count = 0;
        float sum_x = 0.0f;
        float sum_y = 0.0f;
        float sum_z = 0.0f;
        std::vector<std::string> members;

        for (size_t j = 0; j < cl->region_avatars.size(); j++) {
            float dx = cl->region_avatars[j].pos[0] - cx;
            float dy = cl->region_avatars[j].pos[1] - cy;
            if (dx*dx + dy*dy <= radius*radius) {
                count++;
                sum_x += cl->region_avatars[j].pos[0];
                sum_y += cl->region_avatars[j].pos[1];
                sum_z += cl->region_avatars[j].pos[2];
                members.push_back(cl->region_avatars[j].name);
            }
        }

        if (count > 0) {
            CrowdCluster cc;
            cc.pos[0] = sum_x / count;
            cc.pos[1] = sum_y / count;
            cc.pos[2] = sum_z / count;
            cc.count = count;
            cc.member_names = members;
            cl->crowds.push_back(cc);
        }
    }

    struct CompareCrowd {
        bool operator()(const CrowdCluster& a, const CrowdCluster& b) const {
            if (a.count != b.count) return a.count > b.count;
            return false;
        }
    };
    std::sort(cl->crowds.begin(), cl->crowds.end(), CompareCrowd());

    // Deduplicate close centroids ensuring distinct crowd groups
    std::vector<CrowdCluster> unique_crowds;
    for (size_t i = 0; i < cl->crowds.size(); i++) {
        bool duplicate = false;
        for (size_t j = 0; j < unique_crowds.size(); j++) {
            float dx = cl->crowds[i].pos[0] - unique_crowds[j].pos[0];
            float dy = cl->crowds[i].pos[1] - unique_crowds[j].pos[1];
            if (dx*dx + dy*dy <= min_separation * min_separation) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            unique_crowds.push_back(cl->crowds[i]);
        }
    }
    cl->crowds = unique_crowds;
    cl->current_crowd_index = 0;
}

static void cmd_lscrowds(Client* cl, const std::string& arg) {
    if (cl->region_avatars.empty()) {
        say_line("* no avatars tracked in region yet");
        return;
    }
    compute_crowds(cl);
    if (cl->crowds.empty()) {
        say_line("* no crowd clusters found in region");
        return;
    }
    say_line("* found %zu crowd cluster(s) in region '%s':", cl->crowds.size(), clean(cl->cur.sim_name).c_str());
    for (size_t i = 0; i < cl->crowds.size(); i++) {
        const CrowdCluster& cc = cl->crowds[i];
        say_line("  [%zu] center <%.1f, %.1f, %.1f> (%d avatars):",
                 i + 1, cc.pos[0], cc.pos[1], cc.pos[2], cc.count);
        for (size_t m = 0; m < cc.member_names.size(); m++) {
            say_line("    - %s", clean(cc.member_names[m]).c_str());
        }
    }
}

static void cmd_tpcrowd(Client* cl, const std::string& arg) {
    if (cl->region_avatars.empty()) {
        say_line("* no avatars tracked in region yet");
        return;
    }
    compute_crowds(cl);
    if (cl->crowds.empty()) {
        say_line("* no crowd clusters found in region");
        return;
    }
    cl->current_crowd_index = 0;
    const CrowdCluster& cc = cl->crowds[0];
    say_line("* densest crowd (1/%zu) in region '%s' at <%.1f, %.1f, %.1f> (%d avatars)",
             cl->crowds.size(), clean(cl->cur.sim_name).c_str(), cc.pos[0], cc.pos[1], cc.pos[2], cc.count);
    start_teleport(cl, cl->cur.sim_name, cc.pos);
}

static void cmd_tpcrowdnext(Client* cl, const std::string& arg) {
    if (cl->region_avatars.empty()) {
        say_line("* no avatars tracked in region yet");
        return;
    }
    if (cl->crowds.empty()) {
        compute_crowds(cl);
    }
    if (cl->crowds.empty()) {
        say_line("* no crowd clusters found in region");
        return;
    }
    cl->current_crowd_index = (cl->current_crowd_index + 1) % cl->crowds.size();
    const CrowdCluster& cc = cl->crowds[cl->current_crowd_index];
    say_line("* next crowd (%zu/%zu) in region '%s' at <%.1f, %.1f, %.1f> (%d avatars)",
             cl->current_crowd_index + 1, cl->crowds.size(), clean(cl->cur.sim_name).c_str(), cc.pos[0], cc.pos[1], cc.pos[2], cc.count);
    start_teleport(cl, cl->cur.sim_name, cc.pos);
}
static void cmd_accept(Client* cl, const std::string& arg) {
    if (!cl->have_lure) { say_line("* no pending teleport offer"); return; }
    if (cl->tp != TP_IDLE) { say_line("* a teleport is already in progress"); return; }
    Buf b;
    put_uuid(b, cl->agent_id); put_uuid(b, cl->session_id);
    put_uuid(b, cl->last_lure);
    put_u32(b, TELEPORT_VIA_LURE);
    send_msg(&cl->cur, MSG_TeleportLureRequest, b, true);
    cl->have_lure = false;
    cl->tp = TP_REQUESTED;
    cl->tp_deadline = now_s() + 60;
    say_line("* accepting teleport offer...");
}
static void cmd_home(Client* cl, const std::string& arg) {
    if (cl->tp != TP_IDLE) { say_line("* a teleport is already in progress"); return; }
    Buf b;
    agent_block(cl, b);
    put_uuid(b, uuid_zero());
    send_msg(&cl->cur, MSG_TeleportLandmarkRequest, b, true);
    cl->tp = TP_REQUESTED;
    cl->tp_deadline = now_s() + 60;
    say_line("* teleporting home...");
}
static void cmd_who(Client* cl, const std::string& arg) {
    if (cl->known.empty()) say_line("* nobody seen yet");
    for (size_t i = 0; i < cl->known.size(); i++)
        say_line("  %s  %s", uuid_str(cl->known[i].id).c_str(), clean(cl->known[i].name).c_str());
}
static void cmd_nearby(Client* cl, const std::string& arg) {
    float max_dist = 30.0f;
    if (!arg.empty()) {
        max_dist = (float)atof(arg.c_str());
    }
    if (cl->region_avatars.empty()) {
        say_line("* no avatars tracked in region yet");
        return;
    }
    std::vector<RegionAvatar> list = cl->region_avatars;
    NearbyCompare nc;
    memcpy(nc.agent_pos, cl->pos, sizeof nc.agent_pos);
    std::sort(list.begin(), list.end(), nc);

    size_t shown = 0;
    say_line("* nearby avatars (limit: %.0fm, 0=all):", max_dist);
    for (size_t i = 0; i < list.size(); i++) {
        float dist = avatar_distance(cl->pos, list[i].pos);
        if (max_dist > 0.0f && dist > max_dist) continue;
        say_line("  %.1fm  %s <%s> at <%.0f, %.0f, %.0f>",
                 dist, clean(list[i].name).c_str(), uuid_str(list[i].id).c_str(),
                 list[i].pos[0], list[i].pos[1], list[i].pos[2]);
        shown++;
    }
    if (shown == 0) {
        say_line("* no avatars found within %.0fm", max_dist);
    }
}
static void cmd_friend_add(Client* cl, const std::string& arg) {
    if (arg.empty()) { say_line("* usage: /friend add <name or uuid>"); return; }
    Uuid id = uuid_zero();
    std::string name = arg;
    std::string resolve_arg = arg;
    if (!uuid_parse(arg.c_str(), &id)) {
        if (!resolve_target(cl, &resolve_arg, &id)) {
            // keep zero uuid if not known, but store name
        } else {
            for (size_t i = 0; i < cl->known.size(); i++) {
                if (uuid_eq(cl->known[i].id, id)) {
                    name = cl->known[i].name;
                    break;
                }
            }
        }
    }
    bool found = false;
    for (size_t i = 0; i < cl->friends.size(); i++) {
        if ((!uuid_is_zero(id) && uuid_eq(cl->friends[i].id, id)) || lower(cl->friends[i].name) == lower(name)) {
            found = true;
            break;
        }
    }
    if (!found) {
        cl->friends.push_back({id, name, false});
        known_add(cl, id, name);
    }
    save_friends(cl);
    say_line("* added friend: %s", name.c_str());
}

static void cmd_friend_remove(Client* cl, const std::string& arg) {
    if (arg.empty()) { say_line("* usage: /friend remove <name or uuid>"); return; }
    Uuid id;
    std::string remove_arg = arg;
    bool has_id = uuid_parse(arg.c_str(), &id);
    if (!has_id) resolve_target(cl, &remove_arg, &id);
    bool removed = false;
    for (auto it = cl->friends.begin(); it != cl->friends.end(); ) {
        if ((has_id && uuid_eq(it->id, id)) || lower(it->name) == lower(remove_arg)) {
            say_line("* removed friend: %s", it->name.c_str());
            it = cl->friends.erase(it);
            removed = true;
        } else {
            it++;
        }
    }
    if (removed) save_friends(cl);
    else say_line("* friend not found: %s", remove_arg.c_str());
}

static void cmd_friend_list(Client* cl, const std::string& arg) {
    if (cl->friends.empty()) say_line("* no friends in friend list (use /friend add <name>)");
    else {
        std::sort(cl->friends.begin(), cl->friends.end(), FriendCompare());
        say_line("* friends (%zu):", cl->friends.size());
        for (size_t i = 0; i < cl->friends.size(); i++)
            say_line("  [%s] %s <%s>", cl->friends[i].online ? "online" : "offline",
                     clean(cl->friends[i].name).c_str(),
                     uuid_str(cl->friends[i].id).c_str());
    }
}

static const SubCommandDef G_FRIEND_SUBCOMMANDS[] = {
    { "add",    "/friend add <who>", cmd_friend_add },
    { "remove", "/friend remove <who>", cmd_friend_remove },
    { "del",    "/friend remove <who>", cmd_friend_remove },
    { "list",   "/friend list", cmd_friend_list },
};

static void cmd_friendlist(Client* cl, const std::string& arg) {
    std::string subcmd, subarg;
    split_word(arg, &subcmd, &subarg);
    subcmd = lower(subcmd);
    if (subcmd.empty()) {
        cmd_friend_list(cl, subarg);
        return;
    }
    for (size_t i = 0; i < sizeof(G_FRIEND_SUBCOMMANDS) / sizeof(G_FRIEND_SUBCOMMANDS[0]); i++) {
        if (subcmd == G_FRIEND_SUBCOMMANDS[i].name) {
            G_FRIEND_SUBCOMMANDS[i].handler(cl, subarg);
            return;
        }
    }
    cmd_friend_list(cl, arg);
}
static void cmd_ls(Client* cl, const std::string& arg) {
    std::string path_arg = arg;
    if (path_arg.empty()) {
        path_arg = cl->current_inv_path;
    }
    const InventoryFolder* folder = find_folder_by_path(cl, path_arg);
    if (!folder) {
        say_line("* inventory folder not found: %s", arg.c_str());
        return;
    }
    std::string fpath = get_inventory_folder_path(cl, folder->id);
    say_line("* contents of %s:", fpath.c_str());

    size_t count = 0;
    for (auto const& pair : cl->inventory_folders) {
        if (uuid_eq(pair.second.parent_id, folder->id)) {
            say_line("  [dir]  %s/", pair.second.name.c_str());
            count++;
        }
    }
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        const auto& item = cl->inventory_items[i];
        if (uuid_eq(item.folder_id, folder->id)) {
            say_line("  [item] %s (type: %s (%d), id: %s)",
                     clean(item.name).c_str(), asset_type_name(item.type), item.type, uuid_str(item.id).c_str());
            count++;
        }
    }
    if (count == 0) {
        say_line("  (empty)");
    }
}
static void cmd_cd(Client* cl, const std::string& arg) {
    std::string path_arg = trim(arg);
    if (path_arg.empty()) {
        path_arg = "/";
    }
    const InventoryFolder* folder = find_folder_by_path(cl, path_arg);
    if (!folder) {
        say_line("* inventory folder not found: %s", arg.c_str());
        return;
    }
    cl->current_inv_path = get_inventory_folder_path(cl, folder->id);
    say_line("* current inventory path: %s", cl->current_inv_path.c_str());
}
static void cmd_objseek(Client* cl, const std::string& arg) {
    if (arg.empty()) {
        say_line("* usage: /objseek <object_name or path>");
        return;
    }
    std::string query = lower(arg);
    size_t found_count = 0;
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        const auto& item = cl->inventory_items[i];
        std::string path = lower(get_inventory_item_path(cl, item));
        if (path.find(query) != std::string::npos || lower(item.name).find(query) != std::string::npos) {
            say_line("  %s -> path: %s (type: %s (%d), id: %s)",
                     clean(item.name).c_str(), get_inventory_item_path(cl, item).c_str(), asset_type_name(item.type), item.type, uuid_str(item.id).c_str());
            found_count++;
            if (found_count >= 20) {
                say_line("* (showing first 20 matches)");
                break;
            }
        }
    }
    if (found_count == 0) {
        say_line("* no inventory items matching '%s'", arg.c_str());
    }
}
static void cmd_attach(Client* cl, const std::string& arg) {
    if (arg.empty()) {
        say_line("* usage: /attach <object_name or path>");
        return;
    }
    const InventoryItem* target = find_inventory_item(cl, arg);
    if (!target) {
        say_line("* inventory item not found: %s", arg.c_str());
        return;
    }
    Buf b;
    put_uuid(b, cl->agent_id);
    put_uuid(b, cl->session_id);
    put_uuid(b, target->id);
    put_uuid(b, cl->agent_id);
    put_u8(b, 0);
    put_u32(b, 0);
    put_u32(b, 0);
    put_u32(b, 0);
    put_u32(b, 0);
    send_msg(&cl->cur, MSG_RezSingleAttachmentFromInv, b, true);
    say_line("* attaching '%s' (%s) at path: %s...", target->name.c_str(), uuid_str(target->id).c_str(), get_inventory_item_path(cl, *target).c_str());
}
static void cmd_detach(Client* cl, const std::string& arg) {
    if (arg.empty()) {
        say_line("* usage: /detach <object_name or path>");
        return;
    }
    const InventoryItem* target = find_inventory_item(cl, arg);
    if (!target) {
        say_line("* inventory item not found for detach: %s", arg.c_str());
        return;
    }
    Buf b;
    put_uuid(b, cl->agent_id);
    put_uuid(b, target->id);
    send_msg(&cl->cur, MSG_DetachAttachmentIntoInv, b, true);
    say_line("* detaching '%s' (%s) at path: %s...", target->name.c_str(), uuid_str(target->id).c_str(), get_inventory_item_path(cl, *target).c_str());
}
static void cmd_where(Client* cl, const std::string& arg) {
    say_line("* %s <%.0f, %.0f, %.0f>", clean(cl->cur.sim_name).c_str(), cl->pos[0], cl->pos[1], cl->pos[2]);
}
static void cmd_parcelmedia(Client* cl, const std::string& arg) {
    /* asks the sim; the answer is printed by on_parcel_properties (commands run as //parcelmedia
     * have g_captured_lines set, which is how we know to answer in local chat) */
    cl->parcel_report_to_chat = (g_captured_lines != nullptr);
    cl->parcel_report_deadline = now_s() + 3.0;
    cl->parcel_report_seq = send_parcel_request(cl);
}
static void cmd_quit(Client* cl, const std::string& arg) { client_logout(cl); }
static void cmd_help(Client* cl, const std::string& arg) { print_help(); }

static bool match_prefix(const std::string& str, const std::string& prefix) {
    if (str.size() < prefix.size()) return false;
    if (str.compare(0, prefix.size(), prefix) == 0) return true;
    if (lower(str).compare(0, prefix.size(), lower(prefix)) == 0) return true;
    return false;
}

static std::vector<std::string> complete_none(Client* cl, const std::string& prefix) {
    return {};
}

static std::vector<std::string> complete_landmark(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates;
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        if (match_prefix(cl->landmarks[i].name, prefix)) candidates.push_back(cl->landmarks[i].name);
        if (match_prefix(cl->landmarks[i].location, prefix)) candidates.push_back(cl->landmarks[i].location);
    }
    return candidates;
}

static std::vector<std::string> complete_friend(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates;
    for (size_t i = 0; i < cl->friends.size(); i++) {
        if (match_prefix(cl->friends[i].name, prefix)) candidates.push_back(cl->friends[i].name);
    }
    for (size_t i = 0; i < cl->known.size(); i++) {
        if (match_prefix(cl->known[i].name, prefix)) candidates.push_back(cl->known[i].name);
    }
    return candidates;
}

static std::vector<std::string> complete_inventory_item(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates;
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        const auto& item = cl->inventory_items[i];
        std::string name = item.name;
        std::string path = get_inventory_item_path(cl, item);
        std::string root_rel = (path.size() > 0 && path[0] == '/') ? path.substr(1) : path;

        if (prefix.empty()) {
            candidates.push_back(name);
            continue;
        }

        if (prefix[0] == '/') {
            if (match_prefix(path, prefix)) candidates.push_back(path);
        } else {
            if (match_prefix(name, prefix)) candidates.push_back(name);
            if (match_prefix(root_rel, prefix)) candidates.push_back(root_rel);
            if (!cl->current_inv_path.empty() && cl->current_inv_path != "/") {
                std::string base = cl->current_inv_path;
                if (base.back() == '/') base.pop_back();
                if (path.compare(0, base.size(), base) == 0 && path.size() > base.size() && path[base.size()] == '/') {
                    std::string rel = path.substr(base.size() + 1);
                    if (match_prefix(rel, prefix)) candidates.push_back(rel);
                }
            }
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    return candidates;
}

static std::vector<std::string> complete_folder(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates;
    for (auto const& pair : cl->inventory_folders) {
        std::string fpath = get_inventory_folder_path(cl, pair.second.id);
        std::string name = pair.second.name;
        std::string root_rel = (fpath.size() > 0 && fpath[0] == '/') ? fpath.substr(1) : fpath;

        if (prefix.empty()) {
            candidates.push_back(name);
            continue;
        }

        if (prefix[0] == '/') {
            if (match_prefix(fpath, prefix)) candidates.push_back(fpath);
        } else {
            if (match_prefix(name, prefix)) candidates.push_back(name);
            if (match_prefix(root_rel, prefix)) candidates.push_back(root_rel);
            if (!cl->current_inv_path.empty() && cl->current_inv_path != "/") {
                std::string base = cl->current_inv_path;
                if (base.back() == '/') base.pop_back();
                if (fpath.compare(0, base.size(), base) == 0 && fpath.size() > base.size() && fpath[base.size()] == '/') {
                    std::string rel = fpath.substr(base.size() + 1);
                    if (match_prefix(rel, prefix)) candidates.push_back(rel);
                }
            }
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    return candidates;
}

static std::vector<std::string> complete_lmark(Client* cl, const std::string& prefix) {
    static const char* subs[] = { "list", "add", "remove", "info", "fetch" };
    std::vector<std::string> candidates;
    for (size_t i = 0; i < sizeof(subs)/sizeof(subs[0]); i++) {
        if (match_prefix(subs[i], prefix)) candidates.push_back(subs[i]);
    }
    auto lms = complete_landmark(cl, prefix);
    candidates.insert(candidates.end(), lms.begin(), lms.end());
    return candidates;
}

static std::vector<std::string> complete_friendlist(Client* cl, const std::string& prefix) {
    static const char* subs[] = { "add", "remove" };
    std::vector<std::string> candidates;
    for (size_t i = 0; i < sizeof(subs)/sizeof(subs[0]); i++) {
        if (match_prefix(subs[i], prefix)) candidates.push_back(subs[i]);
    }
    auto frs = complete_friend(cl, prefix);
    candidates.insert(candidates.end(), frs.begin(), frs.end());
    return candidates;
}

typedef std::vector<std::string> (*CompleteFn)(Client* cl, const std::string& arg_prefix);

struct CommandDef {
    const char* name;
    const char* usage;
    void (*handler)(Client* cl, const std::string& arg);
    CompleteFn complete;
};

static const CommandDef G_COMMANDS[] = {
    { "/say",        "/say <text>",        cmd_say,        nullptr },
    { "/s",          "/say <text>",        cmd_say,        nullptr },
    { "/shout",      "/shout <text>",      cmd_shout,      nullptr },
    { "/whisper",    "/whisper <text>",    cmd_whisper,    nullptr },
    { "/im",         "/im <who> <text>",   cmd_im,         complete_friend },
    { "/r",          "/r <text>",          cmd_r,          nullptr },
    { "/tp",         "/tp Region [x y z]", cmd_tp,         complete_landmark },
    { "/lmark",      "/lmark [sub]",       cmd_lmark,      complete_lmark },
    { "/landmarks",  "/lmark [sub]",       cmd_lmark,      complete_lmark },
    { "/tpto",       "/tpto <who>",        cmd_tpto,       complete_friend },
    { "/tprequest",  "/tprequest <who>",   cmd_tprequest,  complete_friend },
    { "/tpcrowd",    "/tpcrowd",           cmd_tpcrowd,    nullptr },
    { "/tpcrowdnext", "/tpcrowdnext",      cmd_tpcrowdnext, nullptr },
    { "/lscrowds",   "/lscrowds",          cmd_lscrowds,   nullptr },
    { "/accept",     "/accept",            cmd_accept,     nullptr },
    { "/home",       "/home",              cmd_home,       nullptr },
    { "/who",        "/who",               cmd_who,        nullptr },
    { "/nearby",     "/nearby [dist]",     cmd_nearby,     nullptr },
    { "/friendlist", "/friendlist [sub]",  cmd_friendlist, complete_friendlist },
    { "/friends",    "/friendlist [sub]",  cmd_friendlist, complete_friendlist },
    { "/friend",     "/friendlist [sub]",  cmd_friendlist, complete_friendlist },
    { "/ls",         "/ls [path]",         cmd_ls,         complete_folder },
    { "/lsinv",      "/ls [path]",         cmd_ls,         complete_folder },
    { "/cd",         "/cd [path]",         cmd_cd,         complete_folder },
    { "/objseek",    "/objseek <name>",    cmd_objseek,    complete_inventory_item },
    { "/attach",     "/attach <name>",     cmd_attach,     complete_inventory_item },
    { "/detach",     "/detach <name>",     cmd_detach,     complete_inventory_item },
    { "/where",      "/where",             cmd_where,      nullptr },
    { "/parcelmedia", "/parcelmedia",      cmd_parcelmedia, nullptr },
    { "/media",      "/parcelmedia",       cmd_parcelmedia, nullptr },
    { "/quit",       "/quit",              cmd_quit,       nullptr },
    { "/exit",       "/quit",              cmd_quit,       nullptr },
    { "/help",       "/help",              cmd_help,       nullptr },
    { "/?",          "/help",              cmd_help,       nullptr }
};

void client_command(Client* cl, const std::string& raw)
{
    std::string line = trim(raw);
    if (line.empty()) return;
    if (line[0] != '/') { send_chat(cl, line, CHAT_NORMAL); return; }

    bool chat_output = false;
    if (line.size() >= 2 && line[0] == '/' && line[1] == '/') {
        chat_output = true;
        line = line.substr(1);
    }

    std::string cmd, arg;
    split_word(line, &cmd, &arg);
    cmd = lower(cmd);

    std::vector<std::string> captured;
    if (chat_output) {
        g_capturing_client = cl;
        g_captured_lines = &captured;
    }

    bool found = false;
    for (size_t i = 0; i < sizeof(G_COMMANDS) / sizeof(G_COMMANDS[0]); i++) {
        if (cmd == G_COMMANDS[i].name) {
            found = true;
            G_COMMANDS[i].handler(cl, arg);
            break;
        }
    }
    if (!found) {
        say_line("* unknown command %s (try /help)", cmd.c_str());
    }

    if (chat_output) {
        g_capturing_client = nullptr;
        g_captured_lines = nullptr;

        std::string current_chunk;
        for (size_t i = 0; i < captured.size(); i++) {
            std::string line_str = captured[i];
            while (line_str.size() > 1024) {
                std::string part = line_str.substr(0, 1024);
                line_str = line_str.substr(1024);
                if (!current_chunk.empty()) {
                    send_chat(cl, current_chunk, CHAT_NORMAL);
                    current_chunk.clear();
                }
                send_chat(cl, part, CHAT_NORMAL);
            }
            if (current_chunk.empty()) {
                current_chunk = line_str;
            } else {
                if (current_chunk.size() + 1 + line_str.size() <= 1024) {
                    current_chunk += "\n" + line_str;
                } else {
                    send_chat(cl, current_chunk, CHAT_NORMAL);
                    current_chunk = line_str;
                }
            }
        }
        if (!current_chunk.empty()) {
            send_chat(cl, current_chunk, CHAT_NORMAL);
        }
    }
}

std::vector<std::string> client_complete(Client* cl, const std::string& line, size_t cursor)
{
    /* "//cmd" is "/cmd" with the output said in local chat: complete the "/cmd" part and keep the
     * extra slash on command names (the caller replaces the whole word, slashes included) */
    if (cursor >= 2 && line.compare(0, 2, "//") == 0 && (line.size() < 3 || line[2] != '/')) {
        std::string rest = line.substr(1);
        std::vector<std::string> c = client_complete(cl, rest, cursor - 1);
        size_t sp = rest.find(' ');
        if (sp == std::string::npos || cursor - 1 <= sp) {
            for (size_t i = 0; i < c.size(); i++) c[i] = "/" + c[i];
        }
        return c;
    }

    size_t space_pos = line.find(' ');
    if (space_pos == std::string::npos || cursor <= space_pos) {
        std::vector<std::string> candidates;
        std::string prefix = line.substr(0, cursor);
        for (size_t i = 0; i < sizeof(G_COMMANDS) / sizeof(G_COMMANDS[0]); i++) {
            if (match_prefix(G_COMMANDS[i].name, prefix)) {
                candidates.push_back(G_COMMANDS[i].name);
            }
        }
        return candidates;
    }

    std::string cmd, arg_prefix;
    split_word(line.substr(0, cursor), &cmd, &arg_prefix);
    cmd = lower(cmd);

    for (size_t i = 0; i < sizeof(G_COMMANDS) / sizeof(G_COMMANDS[0]); i++) {
        if (cmd == G_COMMANDS[i].name && G_COMMANDS[i].complete) {
            return G_COMMANDS[i].complete(cl, arg_prefix);
        }
    }
    return {};
}
