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
#include <dirent.h>
#include <sys/wait.h>
#include <signal.h>
#include <spawn.h>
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

void save_friends(Client* cl)
{
    std::string path = get_config_path("slchat_friends.txt");
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return;
    for (size_t i = 0; i < cl->friends.size(); i++) {
        fprintf(f, "%s %d %s\n", uuid_str(cl->friends[i].id).c_str(), cl->friends[i].online ? 1 : 0, cl->friends[i].name.c_str());
    }
    fclose(f);
}

void load_friends(Client* cl)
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

void save_landmarks(Client* cl)
{
    std::string path = get_config_path("slchat_landmarks.txt");
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return;
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        fprintf(f, "%s | %s\n", cl->landmarks[i].name.c_str(), cl->landmarks[i].location.c_str());
    }
    fclose(f);
}

void load_landmarks(Client* cl)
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
    say_line("/script [name [args]]  run ~/.slchat/scripts/<name> in the background");
    say_line("/script list      running scripts: launch time, pid, name, args");
    say_line("/script kill <pid>  stop a running script (again: SIGKILL)");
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

/* ================================================================== */
/* scripts: ~/.slchat/scripts/<name> run as background jobs            */
/* ================================================================== */

extern char** environ;

/* a runaway writer on slpipein must not be able to fork without end */
static const size_t MAX_RUNNING_SCRIPTS = 32;

/* ~/.slchat/scripts; empty without $HOME (no relative fallback: this is where we run code from) */
static std::string scripts_dir()
{
    const char* home = getenv("HOME");
    if (!home || !*home) return "";
    return std::string(home) + "/.slchat/scripts";
}

void client_scan_scripts(Client* cl)
{
    cl->available_scripts.clear();
    std::string dir_path = scripts_dir();
    if (dir_path.empty()) return;

    struct stat st;
    if (stat(dir_path.c_str(), &st) != 0) {
        /* mkdir is not recursive and ~/.slchat does not exist before the first save */
        mkdir(dir_path.substr(0, dir_path.rfind('/')).c_str(), 0755);
        mkdir(dir_path.c_str(), 0700);
        return;
    }

    DIR* d = opendir(dir_path.c_str());
    if (!d) return;

    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        std::string name(ent->d_name);
        if (name == "." || name == "..") continue;
        std::string full_path = dir_path + "/" + name;
        if (stat(full_path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            if (access(full_path.c_str(), X_OK) == 0) {
                cl->available_scripts.push_back(name);
            }
        }
    }
    closedir(d);
    std::sort(cl->available_scripts.begin(), cl->available_scripts.end());
}

/* a script is a plain file name inside the scripts directory, never a path out of it */
static bool script_name_ok(const std::string& n)
{
    return !n.empty() && n != "." && n != ".." && n.find('/') == std::string::npos;
}

/* Starts ~/.slchat/scripts/<name> as a background job.
 *
 * The job gets: no stdin, stdout and stderr discarded (they would otherwise be drawn over the
 * ncurses screen; scripts talk to us through $SL_PIPE_IN / $SL_PIPE_OUT), default signal
 * handling, and a session/process group of its own so that /script kill reaches whatever the
 * script itself started.  posix_spawn rather than fork: everything is prepared here, and an
 * exec that fails (no shebang, ...) is reported instead of being a silent exit(127). */
static void script_launch(Client* cl, const std::string& name, const std::string& args)
{
    std::string dir = scripts_dir();
    if (dir.empty()) {
        say_line("* error: HOME environment variable not set");
        return;
    }
    if (!script_name_ok(name)) {
        say_line("* invalid script name: %s", name.c_str());
        return;
    }
    std::string path = dir + "/" + name;
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || access(path.c_str(), X_OK) != 0) {
        say_line("* script not found or not executable: %s", name.c_str());
        return;
    }
    if (cl->running_scripts.size() >= MAX_RUNNING_SCRIPTS) {
        say_line("* too many scripts running (%zu), see /script list", cl->running_scripts.size());
        return;
    }

    /* argv: whitespace separated words, no quoting */
    std::vector<std::string> av;
    av.push_back(path);
    for (std::string rest = args; !rest.empty(); ) {
        std::string w, next;
        split_word(rest, &w, &next);
        if (!w.empty()) av.push_back(w);
        rest = next;
    }
    std::vector<char*> argv;
    for (size_t i = 0; i < av.size(); i++) argv.push_back((char*)av[i].c_str());
    argv.push_back(nullptr);

    /* environment: ours, plus what a script needs to know about the session */
    char loc[256];
    snprintf(loc, sizeof loc, "%s %.1f %.1f %.1f", cl->cur.sim_name.c_str(), cl->pos[0], cl->pos[1], cl->pos[2]);
    std::vector<std::string> own;
    own.push_back("SL_NAME=" + cl->first + (cl->last.empty() ? "" : " " + cl->last));
    own.push_back("SL_AGENT_ID=" + uuid_str(cl->agent_id));
    own.push_back("SL_SESSION_ID=" + uuid_str(cl->session_id));
    own.push_back("SL_SIM=" + cl->cur.sim_name);
    own.push_back("SL_LOCATION=" + std::string(loc));
    own.push_back("SL_PIPE_IN=" + cl->pipe_path);       /* the real paths: see client_connect, they are */
    own.push_back("SL_PIPE_OUT=" + cl->pipe_out_path);  /* not simply First_Last                        */
    std::vector<char*> envp;
    for (char** e = environ; e && *e; e++) {
        bool skip = strncmp(*e, "SL_PASSWORD=", 12) == 0;   /* the account password is not for scripts */
        for (size_t i = 0; i < own.size() && !skip; i++)
            skip = strncmp(*e, own[i].c_str(), own[i].find('=') + 1) == 0;
        if (!skip) envp.push_back(*e);
    }
    for (size_t i = 0; i < own.size(); i++) envp.push_back((char*)own[i].c_str());
    envp.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);

    /* we ignore SIGPIPE and handle SIGINT; an ignored signal stays ignored across exec */
    sigset_t no_sigs, dfl_sigs;
    sigemptyset(&no_sigs);
    sigemptyset(&dfl_sigs);
    sigaddset(&dfl_sigs, SIGPIPE);
    sigaddset(&dfl_sigs, SIGINT);
    sigaddset(&dfl_sigs, SIGCHLD);
    int flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#ifdef POSIX_SPAWN_SETSID
    flags |= POSIX_SPAWN_SETSID;        /* new session: also no controlling terminal; pgid == pid */
#else
    flags |= POSIX_SPAWN_SETPGROUP;     /* pgroup 0: a new group led by the child */
#endif
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigmask(&attr, &no_sigs);
    posix_spawnattr_setsigdefault(&attr, &dfl_sigs);
    posix_spawnattr_setflags(&attr, (short)flags);

    pid_t pid = 0;
    int rc = posix_spawn(&pid, path.c_str(), &fa, &attr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        say_line("* failed to start script %s: %s", name.c_str(), strerror(rc));
        return;
    }

    char hms[16];
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(hms, sizeof hms, "%H:%M:%S", &tmv);

    RunningScript rs;
    rs.pid = pid;
    rs.name = name;
    rs.args = args;
    rs.launch_time = hms;
    cl->running_scripts.push_back(rs);
    say_line("* started %s [pid %d]", name.c_str(), (int)pid);
}

/* Forgets the scripts that have finished.  Called every tick, and before anything that looks at
 * a pid: a finished script is only gone once we have waited for it, and until then its pid cannot
 * be reused by another process, which is what makes /script kill safe. */
void client_reap_scripts(Client* cl)
{
    for (size_t i = 0; i < cl->running_scripts.size(); ) {
        RunningScript rs = cl->running_scripts[i];
        int status = 0;
        pid_t r = waitpid(rs.pid, &status, WNOHANG);
        if (r == 0) { i++; continue; }              /* still running */
        if (r == rs.pid) {
            if (WIFEXITED(status))
                say_line("* script %s [%d] exited (%d)", rs.name.c_str(), (int)rs.pid, WEXITSTATUS(status));
            else if (WIFSIGNALED(status))
                say_line("* script %s [%d] killed by signal %d (%s)", rs.name.c_str(), (int)rs.pid,
                         WTERMSIG(status), strsignal(WTERMSIG(status)));
        }
        /* r < 0: not our child any more; either way it is not running as far as we can tell */
        cl->running_scripts.erase(cl->running_scripts.begin() + i);
    }
}

/* on exit: the scripts are jobs of this session, they do not outlive it */
void client_kill_scripts(Client* cl)
{
    for (size_t i = 0; i < cl->running_scripts.size(); i++)
        kill(-cl->running_scripts[i].pid, SIGTERM);
    cl->running_scripts.clear();
}

/* /script  - what could be started */
static void cmd_script_available(Client* cl, const std::string& arg)
{
    client_scan_scripts(cl);
    say_line("* usage: /script <name> [args] | list | kill <pid> | scan");
    if (cl->available_scripts.empty()) {
        say_line("* no executable scripts found in ~/.slchat/scripts");
    } else {
        say_line("* available scripts in ~/.slchat/scripts:");
        for (size_t i = 0; i < cl->available_scripts.size(); i++) {
            say_line("  %s", cl->available_scripts[i].c_str());
        }
    }
}

static void cmd_script_scan(Client* cl, const std::string& arg)
{
    client_scan_scripts(cl);
    say_line("* scanned ~/.slchat/scripts: found %zu script(s)", cl->available_scripts.size());
}

/* /script list  - what is running now: <launch time> <pid> <script> <args> */
static void cmd_script_list(Client* cl, const std::string& arg)
{
    client_reap_scripts(cl);
    if (cl->running_scripts.empty()) {
        say_line("* no scripts running");
        return;
    }
    say_line("* running scripts (%zu):", cl->running_scripts.size());
    for (size_t i = 0; i < cl->running_scripts.size(); i++) {
        const RunningScript& rs = cl->running_scripts[i];
        say_line("  %s  %-7d  %s%s%s", rs.launch_time.c_str(), (int)rs.pid, rs.name.c_str(),
                 rs.args.empty() ? "" : " ", clean(rs.args).c_str());
    }
}

/* /script kill <pid>  - SIGTERM to the script and everything it started; a second kill of the
 * same script is SIGKILL, for one that ignores SIGTERM.  Only pids of our own running scripts
 * are ever signalled. */
static void cmd_script_kill(Client* cl, const std::string& arg)
{
    client_reap_scripts(cl);
    char* end = nullptr;
    long v = strtol(arg.c_str(), &end, 10);
    if (arg.empty() || *end != '\0' || v <= 0) {
        say_line("* usage: /script kill <pid>");
        return;
    }
    for (size_t i = 0; i < cl->running_scripts.size(); i++) {
        RunningScript& rs = cl->running_scripts[i];
        if ((long)rs.pid != v) continue;
        int sig = rs.term_sent ? SIGKILL : SIGTERM;
        if (kill(-rs.pid, sig) != 0) {
            say_line("* cannot signal %s [%d]: %s", rs.name.c_str(), (int)rs.pid, strerror(errno));
        } else {
            rs.term_sent = true;
            say_line("* sent %s to %s [%d]%s", sig == SIGKILL ? "SIGKILL" : "SIGTERM", rs.name.c_str(),
                     (int)rs.pid, sig == SIGKILL ? "" : " (kill again for SIGKILL)");
        }
        return;
    }
    say_line("* no running script with pid %ld (see /script list)", v);
}

static const SubCommandDef G_SCRIPT_SUBCOMMANDS[] = {
    { "list", "/script list",       cmd_script_list },
    { "kill", "/script kill <pid>", cmd_script_kill },
    { "scan", "/script scan",       cmd_script_scan },
};

static void cmd_script(Client* cl, const std::string& arg)
{
    std::string word, rest;
    split_word(arg, &word, &rest);
    if (word.empty()) {
        cmd_script_available(cl, rest);
        return;
    }
    std::string sub = lower(word);
    for (size_t i = 0; i < sizeof(G_SCRIPT_SUBCOMMANDS) / sizeof(G_SCRIPT_SUBCOMMANDS[0]); i++) {
        if (sub == G_SCRIPT_SUBCOMMANDS[i].name) {
            G_SCRIPT_SUBCOMMANDS[i].handler(cl, rest);
            return;
        }
    }
    script_launch(cl, word, rest);      /* not lowercased: file names are case-sensitive */
}

static std::vector<std::string> complete_script(Client* cl, const std::string& prefix)
{
    static const char* subs[] = { "scan", "list", "kill" };
    std::vector<std::string> candidates;
    for (size_t i = 0; i < sizeof(subs)/sizeof(subs[0]); i++) {
        if (match_prefix(subs[i], prefix)) candidates.push_back(subs[i]);
    }
    client_scan_scripts(cl);
    for (size_t i = 0; i < cl->available_scripts.size(); i++) {
        if (match_prefix(cl->available_scripts[i], prefix)) {
            candidates.push_back(cl->available_scripts[i]);
        }
    }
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
