#include "session/caps.h"

#include "base/llsd.h"
#include "base/util.h"
#include "session/inv.h"
#include "session/parcel.h"
#include "session/people.h"
#include "session/teleport.h"

#include <stdio.h>
#include <string.h>

/* the capabilities a voice companion signals with */
static const char* const G_VOICE_CAPS[] = {
    "ParcelVoiceInfoRequest", "ProvisionVoiceAccountRequest", "VoiceSignalingRequest" };

/* the completion handlers, started by the requests below */
static void on_seed(Client* cl, long status, const std::string& resp);
static void on_friends(Client* cl, long status, const std::string& resp);
static void on_names(Client* cl, long status, const std::string& resp);
static void on_eq(Client* cl, CURLcode rc, long status, const std::string& resp);

void seed_fetch(Client* cl, const std::string& url)
{
    if (url.empty()) return;
    http_start(&cl->http, &cl->seed, "SEED", http_status_cb<Client, on_seed>, url,
               "<llsd><array><string>EventQueueGet</string><string>Friends</string><string>BuddyList</string><string>GetFriendList</string><string>MapAgentFriends</string><string>AvatarNameLookup</string><string>GetDisplayNames</string><string>FetchInventoryDescendents</string><string>FetchInventoryDescendents2</string><string>FetchInventory</string><string>FetchInventory2</string><string>ParcelVoiceInfoRequest</string><string>ProvisionVoiceAccountRequest</string><string>VoiceSignalingRequest</string></array></llsd>", 30);
}
void friends_fetch(Client* cl, const std::string& url)
{
    if (url.empty() || cl->friends_req.active) return;
    http_start(&cl->http, &cl->friends_req, "FRIENDS", http_status_cb<Client, on_friends>, url, "<llsd><map/></llsd>", 30);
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
        http_start(&cl->http, &cl->names_req, "NAMES", http_status_cb<Client, on_names>, full_url, "", 30, true);
    } else {
        std::string body = "<llsd><map><key>agents</key><array>";
        for (size_t i = 0; i < ids.size(); i++) {
            body += "<uuid>" + uuid_str(ids[i]) + "</uuid>";
        }
        body += "</array></map></llsd>";
        http_start(&cl->http, &cl->names_req, "NAMES", http_status_cb<Client, on_names>, url, body, 30, false);
    }
}
static void avatar_names_fetch(Client* cl, const std::string& url, bool use_ids)
{
    std::vector<Uuid> ids;
    for (size_t i = 0; i < cl->friends.size(); i++) {
        ids.push_back(cl->friends[i].id);
    }
    for (size_t i = 0; i < cl->region_avatars.size(); i++) {
        if (!uuid_in(ids, cl->region_avatars[i].id)) ids.push_back(cl->region_avatars[i].id);
    }
    avatar_names_fetch_ids(cl, url, use_ids, ids);
}
void check_and_fetch_names(Client* cl)
{
    if (cl->names_url.empty() || cl->names_req.active) return;
    std::vector<Uuid> unknown_ids;
    for (size_t i = 0; i < cl->region_avatars.size(); i++) {
        const RegionAvatar& ra = cl->region_avatars[i];
        if (ra.name == uuid_str(ra.id) && !uuid_in(unknown_ids, ra.id)) unknown_ids.push_back(ra.id);
    }
    if (!unknown_ids.empty()) {
        avatar_names_fetch_ids(cl, cl->names_url, cl->names_use_ids, unknown_ids);
    }
}
static void parse_and_update_agent_info(Client* cl, const Val* info, size_t* updated)
{
    if (!info || info->t != Val::MAP) return;
    Uuid id;
    if (!uuid_parse(val_first_str(info, {"id", "agent_id", "agent-id"}).c_str(), &id)) return;

    std::string first = val_first_str(info, {"first_name", "first-name", "FirstName"});
    std::string last = val_first_str(info, {"last_name", "last-name", "LastName"});
    std::string username = val_first_str(info, {"username", "account_name"});
    std::string display = val_str(val_get(info, "display_name"));

    std::string name;
    if (!first.empty()) name = first + (last.empty() ? "" : " " + last);
    else if (!username.empty()) name = username;
    else if (!display.empty()) name = display;

    if (!name.empty()) {
        Friend* fr = find_by_id(cl->friends, id);
        if (fr) {
            fr->name = name;
            (*updated)++;
        }
        RegionAvatar* ra = find_by_id(cl->region_avatars, id);
        if (ra) {
            ra->name = name;
            (*updated)++;
            if (ra->is_new) {
                ra->is_new = false;
                say_line("* %s appeared in the region", clean(ra->name).c_str());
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
            agents = val_first(&v, {"agents", "display_names"});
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
            list = val_first(&v, {"friends", "BuddyList", "result", "Array"});
        }
        if (list && list->t == Val::ARR) {
            size_t added = 0;
            size_t updated = 0;
            for (size_t i = 0; i < list->vals.size(); i++) {
                Uuid id;
                std::string name;
                bool online = false, known = false;
                if (!parse_friend_entry(&list->vals[i], &id, &name, &online, &known)) continue;
                FriendChange change = friend_set(cl, id, name, online, known);
                if (change == FRIEND_ADDED) added++;
                else if (change == FRIEND_UPDATED) updated++;
            }
            if (added > 0 || updated > 0) {
                save_friends(cl);
                if (added > 0) say_line("* loaded %zu new friends from capability", added);
            }
        }
    }
}
void eq_poll(Client* cl)
{
    if (cl->eq_url.empty() || cl->eq.active) return;
    std::string body = "<llsd><map><key>ack</key>";
    if (cl->eq_have_ack) { char t[40]; snprintf(t, sizeof t, "<integer>%lld</integer>", (long long)cl->eq_ack); body += t; }
    else body += "<undef/>";
    body += "<key>done</key><boolean>false</boolean></map></llsd>";
    http_start(&cl->http, &cl->eq, "EQ", http_full_cb<Client, on_eq>, cl->eq_url, body, 90);
}
/* LLSD has no unsigned type: the grid sends a U32 as 4 bytes, most significant first */
static uint32_t val_u32(const Val* v)
{
    if (v && v->t == Val::BIN && v->s.size() == 4) {
        const unsigned char* b = (const unsigned char*)v->s.data();
        return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    }
    return (uint32_t)val_int(v);
}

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
                                 (int32_t)val_int(val_get(pd, "LocalID"), -1),
                                 val_u32(val_get(pd, "ParcelFlags")),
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
        cl->voice_caps.clear();
        for (size_t i = 0; i < sizeof G_VOICE_CAPS / sizeof G_VOICE_CAPS[0]; i++) {
            std::string cap_url = val_str(val_get(&v, G_VOICE_CAPS[i]));
            if (!cap_url.empty()) cl->voice_caps[G_VOICE_CAPS[i]] = cap_url;
        }
        std::string url = val_str(val_get(&v, "EventQueueGet"));
        if (!url.empty()) {
            cl->eq_url = url;
            cl->eq_have_ack = false;
            cl->eq_fails = 0;
            VLOG(cl, "event queue: %s", url.c_str());
            eq_poll(cl);
            ok = true;
        }
        std::string friends_url = val_first_str(&v, {"Friends", "BuddyList", "GetFriendList", "MapAgentFriends", "AvatarPickerSearch"});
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
        std::string inv_url = val_first_str(&v, {"FetchInventoryDescendents2", "FetchInventoryDescendents"});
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

#ifdef SL_ENABLE_IPC
static const size_t MAX_CAP_CALLS = 16;

static void on_cap(void* ctx, const HttpResult& r)
{
    Client* cl = (Client*)ctx;
    for (std::list<CapCall>::iterator it = cl->cap_calls.begin(); it != cl->cap_calls.end(); ++it) {
        if (&it->req != r.req) continue;
        Val e = val_map();
        val_put(&e, "type", val_of_str("cap_result"));
        val_put(&e, "token", val_of_int(it->token));
        val_put(&e, "cap", val_of_str(it->cap));
        val_put(&e, "status", val_of_int(r.ok_status()));
        Val body;
        if (r.rc != CURLE_OK)                 val_put(&e, "error", val_of_str(curl_easy_strerror(r.rc)));
        else if (llsd_parse(r.body, &body))   val_put(&e, "body", body);
        else                                  val_put(&e, "raw", val_of_str(r.body));
        cl->cap_calls.erase(it);
        if (cl->on_event) cl->on_event(cl, e);
        return;
    }
}

bool cap_call(Client* cl, const std::string& cap, const std::string& llsd_body, uint32_t token,
              std::string* error)
{
    std::map<std::string, std::string>::const_iterator url = cl->voice_caps.find(cap);
    if (url == cl->voice_caps.end()) { *error = "capability not available in this region"; return false; }
    if (cl->cap_calls.size() >= MAX_CAP_CALLS) { *error = "too many requests in flight"; return false; }
    cl->cap_calls.push_back(CapCall());
    CapCall& c = cl->cap_calls.back();          /* a list: the HttpReq does not move */
    c.token = token;
    c.cap = cap;
    http_start(&cl->http, &c.req, "CAP", on_cap, url->second, llsd_body, 30);
    if (!c.req.active) {
        cl->cap_calls.pop_back();
        *error = "could not start the request";
        return false;
    }
    return true;
}

void cap_cancel_all(Client* cl)
{
    for (std::list<CapCall>::iterator it = cl->cap_calls.begin(); it != cl->cap_calls.end(); ++it)
        http_cancel(&cl->http, &it->req);
    cl->cap_calls.clear();
}
#endif
