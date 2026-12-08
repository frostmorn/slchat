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

size_t wr_cb(char* p, size_t sz, size_t n, void* ud)
{
    std::string* s = (std::string*)ud;
    s->append(p, sz * n);
    return sz * n;
}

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

Client* g_capturing_client = nullptr;
std::vector<std::string>* g_captured_lines = nullptr;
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

void say_line(const char* fmt, ...)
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


/* remote text may contain terminal escapes: neutralise control bytes */
std::string clean(const std::string& s)
{
    std::string o = s;
    for (size_t i = 0; i < o.size(); i++) {
        unsigned char c = (unsigned char)o[i];
        if ((c < 0x20 && c != '\n') || c == 0x7f) o[i] = '?';
    }
    return o;
}

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

std::string unquote(const std::string& s)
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
std::string utf8_trunc(const std::string& s, size_t max)
{
    if (s.size() <= max) return s;
    size_t n = max;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return s.substr(0, n);
}

void known_add(Client* cl, const Uuid& id, const std::string& name)
{
    if (name.empty() || uuid_is_zero(id)) return;
    for (size_t i = 0; i < cl->known.size(); i++)
        if (uuid_eq(cl->known[i].id, id)) { cl->known[i].name = name; return; }
    if (cl->known.size() >= 500) cl->known.erase(cl->known.begin());
    Known k; k.id = id; k.name = name;
    cl->known.push_back(k);
}

void check_and_fetch_names(Client* cl);

void region_avatar_update(Client* cl, const Uuid& id, const std::string& name, const float pos[3])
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

void load_friends(Client* cl);
void save_friends(Client* cl);
void load_landmarks(Client* cl);
void save_landmarks(Client* cl);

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

bool parse_friend_entry(const Val* b, Uuid* id_out, std::string* name_out, bool* online_out,
                               bool* online_known)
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
    client_scan_scripts(cl);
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
    client_reap_scripts(cl);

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
    client_kill_scripts(cl);
    if (cl->multi) {
        http_cancel(cl, &cl->seed);
        http_cancel(cl, &cl->eq);
        curl_multi_cleanup(cl->multi);
        cl->multi = NULL;
    }
    circuit_close(&cl->cur);
    circuit_close(&cl->nxt);
}

