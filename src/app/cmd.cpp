#include "app/cmd.h"

#include "app/aliases.h"
#include "app/core.h"
#include "app/ipc.h"
#include "app/scripts.h"
#include "base/output.h"
#include "base/util.h"
#include "proto/protocol.h"
#include "session/inv.h"
#include "session/landmarks.h"
#include "session/parcel.h"
#include "session/people.h"
#include "session/send.h"
#include "session/teleport.h"

#include <algorithm>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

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
    say_line("/script [name [args]]  run ~/.slchat/scripts/<name> in the background");
    say_line("/script list      running scripts: launch time, pid, name, args");
    say_line("/script kill <pid>  stop a running script (again: SIGKILL)");
#ifdef SL_ENABLE_IPC
    say_line("/ipc              companion channels: sockets, pipes, status, peers");
    say_line("/ipc send <pid|general> <text>  control command to a companion");
#endif
    say_line("/alias [name [expansion]]  list, show or define a shortcut");
    say_line("/unalias <name>   remove a shortcut");
    say_line("/quit             log out");
}

static void cmd_say(Client* cl, const std::string& arg) { if (!arg.empty()) send_chat(cl, arg, CHAT_NORMAL); }
static void cmd_shout(Client* cl, const std::string& arg) { if (!arg.empty()) send_chat(cl, arg, CHAT_SHOUT); }
static void cmd_whisper(Client* cl, const std::string& arg) { if (!arg.empty()) send_chat(cl, arg, CHAT_WHISPER); }
/* send an IM and echo it */
static void im_to(Client* cl, const Uuid& to, const std::string& text) {
    send_im(cl, to, text);
    say_line("[IM to %s] %s", uuid_str(to).c_str(), clean(text).c_str());
}
static void cmd_im(Client* cl, const std::string& arg) {
    Uuid to;
    std::string text = arg;
    if (!resolve_target(cl, &text, &to)) return;
    if (text.empty()) { say_line("* usage: /im <who> <text>"); return; }
    im_to(cl, to, text);
}
static void cmd_r(Client* cl, const std::string& arg) {
    if (!cl->have_last_im) { say_line("* nobody to reply to yet"); return; }
    if (arg.empty()) { say_line("* usage: /r <text>"); return; }
    im_to(cl, cl->last_im_from, arg);
}
bool run_subcommand(Client* cl, const SubCommandDef* table, size_t n, const std::string& arg,
                    std::string* word, std::string* rest)
{
    split_word(arg, word, rest);
    std::string sub = lower(*word);
    for (size_t i = 0; i < n; i++) {
        if (sub == table[i].name) {
            table[i].handler(cl, *rest);
            return true;
        }
    }
    return false;
}

std::vector<std::string> complete_subcommands(const SubCommandDef* table, size_t n, const std::string& prefix)
{
    std::vector<std::string> candidates;
    for (size_t i = 0; i < n; i++) {
        if (!table[i].alias && match_prefix(table[i].name, prefix)) candidates.push_back(table[i].name);
    }
    return candidates;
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
    landmark_set(cl, lm_name, lm_loc, uuid_zero());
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

static const SubCommandDef G_LMARK_SUBCOMMANDS[] = {
    { "list",   cmd_lmark_list,   false },
    { "add",    cmd_lmark_add,    false },
    { "remove", cmd_lmark_remove, false },
    { "del",    cmd_lmark_remove, true },
    { "info",   cmd_lmark_info,   false },
    { "fetch",  cmd_lmark_fetch,  false },
};

static void cmd_lmark(Client* cl, const std::string& arg) {
    std::string word, rest;
    if (run_subcommand(cl, G_LMARK_SUBCOMMANDS, arg, &word, &rest)) return;
    if (word.empty()) cmd_lmark_list(cl, rest);
    else say_line("* usage: /lmark [list|add|remove|fetch] ...");
}
/* who the whole argument names (not "who, then some text" as /im takes it) */
static bool resolve_person(Client* cl, const std::string& arg, Uuid* id) {
    std::string text = arg;
    return resolve_target(cl, &text, id);
}
static void cmd_tpto(Client* cl, const std::string& arg) {
    Uuid target_id;
    if (!resolve_person(cl, arg, &target_id)) return;
    float target_pos[3] = {128, 128, 30};
    const RegionAvatar* ra = find_by_id(cl->region_avatars, target_id);
    if (ra) memcpy(target_pos, ra->pos, sizeof target_pos);
    start_teleport(cl, cl->cur.sim_name, target_pos);
    say_line("* teleporting to avatar at <%.0f, %.0f, %.0f>...", target_pos[0], target_pos[1], target_pos[2]);
}
static void cmd_tprequest(Client* cl, const std::string& arg) {
    Uuid target_id;
    if (!resolve_person(cl, arg, &target_id)) return;
    send_im(cl, target_id, "Teleport request", IM_TELEPORT_REQUEST);
    say_line("* sent teleport request to %s", uuid_str(target_id).c_str());
}

/* Make sure cl->crowds is there to use: recomputed when `recompute` (and when empty), else kept as it
 * is, which /tpcrowdnext needs to cycle through one list.  False, after saying why, when there are none. */
static bool prepare_crowds(Client* cl, bool recompute) {
    if (cl->region_avatars.empty()) {
        say_line("* no avatars tracked in region yet");
        return false;
    }
    if (recompute || cl->crowds.empty()) compute_crowds(cl);
    if (cl->crowds.empty()) {
        say_line("* no crowd clusters found in region");
        return false;
    }
    return true;
}

static void teleport_to_crowd(Client* cl, const char* which, size_t index) {
    cl->current_crowd_index = index;
    const CrowdCluster& cc = cl->crowds[index];
    say_line("* %s crowd (%zu/%zu) in region '%s' at <%.1f, %.1f, %.1f> (%d avatars)",
             which, index + 1, cl->crowds.size(), clean(cl->cur.sim_name).c_str(), cc.pos[0], cc.pos[1], cc.pos[2], cc.count);
    start_teleport(cl, cl->cur.sim_name, cc.pos);
}

static void cmd_lscrowds(Client* cl, const std::string& arg) {
    if (!prepare_crowds(cl, true)) return;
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
    if (prepare_crowds(cl, true)) teleport_to_crowd(cl, "densest", 0);
}

static void cmd_tpcrowdnext(Client* cl, const std::string& arg) {
    if (prepare_crowds(cl, false)) teleport_to_crowd(cl, "next", (cl->current_crowd_index + 1) % cl->crowds.size());
}
static void cmd_accept(Client* cl, const std::string& arg) { teleport_accept_lure(cl); }
static void cmd_home(Client* cl, const std::string& arg) { teleport_home(cl); }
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
/* the friend with this name (any case), or NULL */
static const Friend* find_friend_by_name(const Client* cl, const std::string& name)
{
    std::string want = lower(name);
    for (size_t i = 0; i < cl->friends.size(); i++)
        if (lower(cl->friends[i].name) == want) return &cl->friends[i];
    return NULL;
}

static void cmd_friend_add(Client* cl, const std::string& arg) {
    if (arg.empty()) { say_line("* usage: /friend add <name or uuid>"); return; }
    Uuid id = uuid_zero();
    std::string name = arg;
    if (!uuid_parse(arg.c_str(), &id)) {
        if (resolve_person(cl, arg, &id)) {
            const Known* k = find_by_id(cl->known, id);
            if (k) name = k->name;
        }                                               /* else: a zero id and the typed name; resolve_target said why */
    }
    bool have = (!uuid_is_zero(id) && find_by_id(cl->friends, id)) || find_friend_by_name(cl, name);
    if (!have) friend_set(cl, id, name, false, false);
    save_friends(cl);
    say_line("* added friend: %s", name.c_str());
}

static void cmd_friend_remove(Client* cl, const std::string& arg) {
    if (arg.empty()) { say_line("* usage: /friend remove <name or uuid>"); return; }
    Uuid id = uuid_zero();
    if (!uuid_parse(arg.c_str(), &id) && !find_friend_by_name(cl, arg)) {
        resolve_person(cl, arg, &id);                   /* a name we know, by prefix; it says so if it cannot tell who */
    }
    std::string name = lower(arg);
    bool removed = false;
    for (std::vector<Friend>::iterator it = cl->friends.begin(); it != cl->friends.end(); ) {
        if ((!uuid_is_zero(id) && uuid_eq(it->id, id)) || lower(it->name) == name) {
            say_line("* removed friend: %s", it->name.c_str());
            it = cl->friends.erase(it);
            removed = true;
        } else {
            ++it;
        }
    }
    if (removed) save_friends(cl);
    else say_line("* friend not found: %s", arg.c_str());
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
    { "add",    cmd_friend_add,    false },
    { "remove", cmd_friend_remove, false },
    { "del",    cmd_friend_remove, true },
    { "list",   cmd_friend_list,   false },
};

static void cmd_friendlist(Client* cl, const std::string& arg) {
    std::string word, rest;
    if (run_subcommand(cl, G_FRIEND_SUBCOMMANDS, arg, &word, &rest)) return;
    cmd_friend_list(cl, word.empty() ? rest : arg);     /* "/friends" and "/friends <anything>" list them */
}
/* the folder a command argument names, or NULL after saying so */
static const InventoryFolder* folder_or_say(Client* cl, const std::string& path, const std::string& arg) {
    const InventoryFolder* folder = find_folder_by_path(cl, path);
    if (!folder) say_line("* inventory folder not found: %s", arg.c_str());
    return folder;
}
/* "type: landmark (3), id: <uuid>" */
static std::string item_info(const InventoryItem& item) {
    char buf[160];
    snprintf(buf, sizeof buf, "type: %s (%d), id: %s", asset_type_name(item.type), item.type, uuid_str(item.id).c_str());
    return buf;
}
static void cmd_ls(Client* cl, const std::string& arg) {
    const InventoryFolder* folder = folder_or_say(cl, arg.empty() ? cl->current_inv_path : arg, arg);
    if (!folder) return;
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
            say_line("  [item] %s (%s)", clean(item.name).c_str(), item_info(item).c_str());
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
    const InventoryFolder* folder = folder_or_say(cl, path_arg, arg);
    if (!folder) return;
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
            say_line("  %s -> path: %s (%s)",
                     clean(item.name).c_str(), get_inventory_item_path(cl, item).c_str(), item_info(item).c_str());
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
/* /attach and /detach: find the inventory item, send the message, say what was done */
static void attach_or_detach(Client* cl, const std::string& arg, bool attach) {
    if (arg.empty()) {
        say_line(attach ? "* usage: /attach <object_name or path>" : "* usage: /detach <object_name or path>");
        return;
    }
    const InventoryItem* item = find_inventory_item(cl, arg);
    if (!item) {
        say_line(attach ? "* inventory item not found: %s" : "* inventory item not found for detach: %s", arg.c_str());
        return;
    }
    if (attach) send_attach(cl, item->id);
    else        send_detach(cl, item->id);
    say_line("* %s '%s' (%s) at path: %s...", attach ? "attaching" : "detaching", item->name.c_str(),
             uuid_str(item->id).c_str(), get_inventory_item_path(cl, *item).c_str());
}
static void cmd_attach(Client* cl, const std::string& arg) { attach_or_detach(cl, arg, true); }
static void cmd_detach(Client* cl, const std::string& arg) { attach_or_detach(cl, arg, false); }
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
    if (!prefix.empty()) {                              /* by id too, once something is typed */
        for (size_t i = 0; i < cl->friends.size(); i++) {
            std::string id = uuid_str(cl->friends[i].id);
            if (!uuid_is_zero(cl->friends[i].id) && match_prefix(id, prefix)) candidates.push_back(id);
        }
    }
    return candidates;
}

/* The completions of an inventory item or folder, given its name and its full path: the name, the
 * path from the root, or the path from the current folder, according to how the prefix starts. */
static void complete_path(const Client* cl, const std::string& name, const std::string& path,
                          const std::string& prefix, std::vector<std::string>* out)
{
    if (prefix.empty()) { out->push_back(name); return; }
    if (prefix[0] == '/') {
        if (match_prefix(path, prefix)) out->push_back(path);
        return;
    }
    std::string root_rel = (!path.empty() && path[0] == '/') ? path.substr(1) : path;
    if (match_prefix(name, prefix)) out->push_back(name);
    if (match_prefix(root_rel, prefix)) out->push_back(root_rel);
    if (!cl->current_inv_path.empty() && cl->current_inv_path != "/") {
        std::string base = cl->current_inv_path;
        if (base.back() == '/') base.pop_back();
        if (path.compare(0, base.size(), base) == 0 && path.size() > base.size() && path[base.size()] == '/') {
            std::string rel = path.substr(base.size() + 1);
            if (match_prefix(rel, prefix)) out->push_back(rel);
        }
    }
}

static std::vector<std::string> sorted_unique(std::vector<std::string> v)
{
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

static std::vector<std::string> complete_inventory_item(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates;
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        const InventoryItem& item = cl->inventory_items[i];
        complete_path(cl, item.name, get_inventory_item_path(cl, item), prefix, &candidates);
    }
    return sorted_unique(candidates);
}

static std::vector<std::string> complete_folder(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates;
    for (auto const& pair : cl->inventory_folders) {
        complete_path(cl, pair.second.name, get_inventory_folder_path(cl, pair.second.id), prefix, &candidates);
    }
    return sorted_unique(candidates);
}

static std::vector<std::string> complete_lmark(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates = complete_subcommands(G_LMARK_SUBCOMMANDS, prefix);
    std::vector<std::string> lms = complete_landmark(cl, prefix);
    candidates.insert(candidates.end(), lms.begin(), lms.end());
    return candidates;
}

static std::vector<std::string> complete_friendlist(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates = complete_subcommands(G_FRIEND_SUBCOMMANDS, prefix);
    std::vector<std::string> frs = complete_friend(cl, prefix);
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
    { "/script",     "/script <name>|list|kill|scan", cmd_script, complete_script },
#ifdef SL_ENABLE_IPC
    { "/ipc",        "/ipc [send <pid|general> <text>]", cmd_ipc, complete_ipc },
#endif
    { "/alias",      "/alias [name [expansion]]", cmd_alias, complete_alias },
    { "/unalias",    "/unalias <name>",    cmd_unalias,    complete_alias },
    { "/quit",       "/quit",              cmd_quit,       nullptr },
    { "/exit",       "/quit",              cmd_quit,       nullptr },
    { "/help",       "/help",              cmd_help,       nullptr },
    { "/?",          "/help",              cmd_help,       nullptr }
};

static const CommandDef* find_command(const std::string& verb)
{
    for (size_t i = 0; i < sizeof(G_COMMANDS) / sizeof(G_COMMANDS[0]); i++)
        if (verb == G_COMMANDS[i].name) return &G_COMMANDS[i];
    return NULL;
}

bool client_is_command(const std::string& verb) { return find_command(verb) != NULL; }

/* aliases may use aliases, but not for ever */
static const int MAX_ALIAS_DEPTH = 8;

void client_command(Client* cl, const std::string& raw)
{
#ifdef SL_ENABLE_IPC
    /* what is said while a command runs is its output: it goes back to whoever issued it */
    struct InCommand {
        Client* cl;
        InCommand(Client* c) : cl(c) { cl->in_command++; }
        ~InCommand() { cl->in_command--; }
    } in_command(cl);
#endif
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

    const CommandDef* def = find_command(cmd);
    std::string expanded;
    if (!def && alias_expand(cl, cmd, arg, &expanded)) {
        if (cl->alias_depth >= MAX_ALIAS_DEPTH) {
            say_line("* alias %s expands into itself", cmd.c_str());
            return;
        }
        /* "//name" means the same for an alias as for a command; plain text is chat either way */
        if (chat_output && expanded.compare(0, 1, "/") == 0 && expanded.compare(0, 2, "//") != 0)
            expanded = "/" + expanded;
        cl->alias_depth++;
        client_command(cl, expanded);
        cl->alias_depth--;
        return;
    }

    std::vector<std::string> captured;
    if (chat_output) {
        g_captured_lines = &captured;
    }

    if (def) def->handler(cl, arg);
    else     say_line("* unknown command %s (try /help)", cmd.c_str());

    if (chat_output) {
        g_captured_lines = nullptr;

        send_chat_lines(cl, captured);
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
        for (std::map<std::string, std::string>::const_iterator it = cl->aliases.begin(); it != cl->aliases.end(); ++it) {
            if (match_prefix("/" + it->first, prefix)) candidates.push_back("/" + it->first);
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
