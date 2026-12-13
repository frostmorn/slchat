#include "session/login.h"

#include "base/codec.h"
#include "base/llsd.h"
#include "base/util.h"
#include "base/xml.h"
#include "config.h"
#include "session/landmarks.h"
#include "session/people.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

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

/* For the verbose log: the text with the value of XML-RPC member `key` blanked out. */
static std::string redact(std::string s, const char* key)
{
    std::string tag = std::string("<name>") + key + "</name>";
    for (size_t at = s.find(tag); at != std::string::npos; at = s.find(tag, at + tag.size())) {
        size_t a = s.find("<value>", at);
        if (a == std::string::npos) break;
        a += 7;
        size_t b = s.find("</value>", a);
        if (b == std::string::npos) { s.erase(a); break; }
        s.replace(a, b - a, "<string>(redacted)</string>");
    }
    return s;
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
        printf("[v] HTTP OUT [login] URL: %s\nBODY:\n%s\n", uri.c_str(),
               redact(redact(redact(body, "passwd"), "token"), "mfa_hash").c_str());
        fflush(stdout);
    }

    std::string resp;
    long status = 0;
    CURLcode rc = http_post_sync(uri, body, "text/xml", 90, &status, &resp);
    if (rc == CURLE_FAILED_INIT) { *reason = "internal"; *message = "curl init failed"; return false; }

    if (cl->verbose) {
        printf("[v] HTTP IN [login] status: %ld (curl: %d)\nRESP:\n%s\n", status, (int)rc,
               redact(resp, "mfa_hash").c_str());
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
    struct in_addr addr;
    if (inet_pton(AF_INET, ip.c_str(), &addr) != 1 || port <= 0) {
        *reason = "protocol"; *message = "login reply has bad sim_ip/sim_port: " + ip;
        return false;
    }
    struct sockaddr_in peer = circuit_peer(&addr, (uint16_t)port);
    cl->cur.peer     = peer;
    cl->cur.seed_cap = val_str(val_get(&v, "seed_capability"));
    cl->cur.handle   = ((uint64_t)val_int(val_get(&v, "region_x")) << 32) |
                        (uint64_t)val_int(val_get(&v, "region_y"));

    const Val* bl = val_first(&v, {"buddy-list", "buddy_list"});
    if (bl && bl->t == Val::ARR) {
        VLOG(cl, "login response buddy-list count: %zu", bl->vals.size());
        for (size_t i = 0; i < bl->vals.size(); i++) {
            const Val* b = &bl->vals[i];
            VLOG(cl, "buddy entry raw [%zu]: %s", i, val_dump(b).c_str());
            Uuid id;
            std::string name;
            bool online = false;
            if (parse_friend_entry(b, &id, &name, &online)) {
                friend_set(cl, id, name, online, true);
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
            root_f.parent_id = uuid_zero();
            root_f.name = "My Inventory";
            cl->inventory_folders[uuid_str(cl->inventory_root_id)] = root_f;
            VLOG(cl, "inventory root folder id: %s", uuid_str(cl->inventory_root_id).c_str());
        }
    }

    *message = val_str(val_get(&v, "message"));
    return true;
}
