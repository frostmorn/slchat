#include "session/people.h"

#include "base/util.h"
#include "session/caps.h"
#include "session/events.h"

#include <algorithm>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

void known_add(Client* cl, const Uuid& id, const std::string& name)
{
    if (name.empty() || uuid_is_zero(id)) return;
    Known* k = find_by_id(cl->known, id);
    if (k) { k->name = name; return; }
    if (cl->known.size() >= 500) cl->known.erase(cl->known.begin());
    Known n; n.id = id; n.name = name;
    cl->known.push_back(n);
}

void region_avatar_update(Client* cl, const Uuid& id, const std::string& name, const float pos[3])
{
    if (uuid_is_zero(id)) return;
    if (!name.empty()) {
        known_add(cl, id, name);
    }
    RegionAvatar* ra = find_by_id(cl->region_avatars, id);
    if (ra) {
        if (!name.empty()) ra->name = name;
        if (pos) memcpy(ra->pos, pos, sizeof ra->pos);
    } else {
        RegionAvatar n;
        n.id = id;
        n.name = name.empty() ? uuid_str(id) : name;
        if (pos) memcpy(n.pos, pos, sizeof n.pos);
        else { n.pos[0] = 128; n.pos[1] = 128; n.pos[2] = 30; }
        n.is_new = true;
        cl->region_avatars.push_back(n);
    }
    check_and_fetch_names(cl);
}

bool parse_friend_entry(const Val* b, Uuid* id_out, std::string* name_out, bool* online_out,
                               bool* online_known)
{
    if (!b || b->t != Val::MAP) return false;

    std::string id_str = val_first_str(b, {"buddy_id", "buddy-id", "id", "AgentID", "agent_id", "agent-id", "friend_id", "friend-id"});
    Uuid id;
    if (!uuid_parse(id_str.c_str(), &id)) return false;
    *id_out = id;

    std::string name = val_first_str(b, {"buddy_name", "buddy-name", "name", "display_name", "display-name",
                                         "FullName", "full_name", "full-name"});
    if (name.empty()) {
        std::string first = val_first_str(b, {"first_name", "first-name", "FirstName"});
        std::string last  = val_first_str(b, {"last_name", "last-name", "LastName"});
        if (!first.empty()) name = first + (last.empty() ? "" : " " + last);
    }
    if (name.empty()) name = uuid_str(id);
    *name_out = name;

    bool online = false;
    const Val* on_v = val_first(b, {"online", "Online", "is_online", "is-online"});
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

FriendChange friend_set(Client* cl, const Uuid& id, const std::string& name, bool online, bool online_known)
{
    Friend* f = uuid_is_zero(id) ? NULL : find_by_id(cl->friends, id);
    if (!f) {
        Friend n; n.id = id; n.name = name; n.online = online;
        cl->friends.push_back(n);
        known_add(cl, id, name);
        return FRIEND_ADDED;
    }
    FriendChange change = FRIEND_UNCHANGED;
    if (online_known && f->online != online) { f->online = online; change = FRIEND_UPDATED; }
    if (!name.empty() && name != uuid_str(id) && f->name != name) { f->name = name; change = FRIEND_UPDATED; }
    return change;
}

/* OnlineNotification / OfflineNotification have a Variable AgentBlock, so the body is
 * [count:u8][AgentID * count]: the sim batches every friend whose state changed (all the online
 * friends in one message right after login).  Only a real change is announced. */
void friends_notify(Client* cl, Rd* r, bool online)
{
    int n = rd_u8(r);
    for (int k = 0; k < n && !r->err; k++) {
        Uuid id = rd_uuid(r);
        if (r->err) break;
        Friend* f = find_by_id(cl->friends, id);
        if (f && f->online != online) {
            f->online = online;
            say_line("* %s %s", clean(f->name).c_str(), online ? "came online" : "went offline");
            event_friend(cl, id, f->name, online);
        }
    }
}

void save_friends(Client* cl)
{
    FILE* f = config_open_write("slchat_friends.txt");
    if (!f) return;
    for (size_t i = 0; i < cl->friends.size(); i++) {
        fprintf(f, "%s %d %s\n", uuid_str(cl->friends[i].id).c_str(), cl->friends[i].online ? 1 : 0, cl->friends[i].name.c_str());
    }
    fclose(f);
}

void load_friends(Client* cl)
{
    std::vector<std::string> lines;
    if (!config_read_lines("slchat_friends.txt", &lines)) {
        VLOG(cl, "slchat_friends.txt not found");
        return;
    }
    size_t count = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        const std::string& line = lines[i];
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
            if (friend_set(cl, id, name, false, false) == FRIEND_ADDED) count++;
            VLOG(cl, "friend [file]: %s (%s)", name.c_str(), uuid_str(id).c_str());
        }
    }
    VLOG(cl, "loaded %zu friends from slchat_friends.txt (total friends: %zu)", count, cl->friends.size());
}

void compute_crowds(Client* cl) {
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
