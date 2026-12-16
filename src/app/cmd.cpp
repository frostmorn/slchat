#include "app/cmd.h"

#include "app/aliases.h"
#include "app/core.h"
#include "app/invcmd.h"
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
#include <stdlib.h>
#include <string.h>

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

/* target of /im: uuid, "quoted name", or a word matched against names we have seen */
bool resolve_target(Client* cl, std::string* args, Uuid* out)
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
    if (text.empty()) { say_line("* usage: /im WHO TEXT"); return; }
    im_to(cl, to, text);
}
static void cmd_r(Client* cl, const std::string& arg) {
    if (!cl->have_last_im) { say_line("* nobody to reply to yet"); return; }
    if (arg.empty()) { say_line("* usage: /re TEXT"); return; }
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

/* ---- sub-commands: running, listing, completing ------------------------------------------------ */

/* "  /inv ls [PATH]  list ..." */
void say_subcommands(const char* command, const SubCommandDef* table, size_t n)
{
    std::vector<std::string> left;
    size_t width = 0;
    for (size_t i = 0; i < n; i++) {
        if (table[i].alias) continue;
        std::string l = std::string(command) + " " + table[i].name;
        if (table[i].usage && *table[i].usage) l += std::string(" ") + table[i].usage;
        width = std::max(width, l.size());
        left.push_back(l);
    }
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (table[i].alias) continue;
        say_line("  %-*s  %s", (int)width, left[k++].c_str(), table[i].help ? table[i].help : "");
    }
}

void dispatch_subcommands(Client* cl, const char* command, const SubCommandDef* table, size_t n,
                          const std::string& arg, CommandFn bare, CommandFn other)
{
    std::string word, rest;
    if (run_subcommand(cl, table, n, arg, &word, &rest)) return;
    if (word.empty() && bare) { bare(cl, rest); return; }
    if (!word.empty() && other) { other(cl, arg); return; }
    if (!word.empty()) say_line("* unknown %s command '%s'", command, clean(word).c_str());
    say_subcommands(command, table, n);
}

/* each candidate once, in the order they came */
static void unique_in_order(std::vector<std::string>* v)
{
    std::vector<std::string> out;
    for (size_t i = 0; i < v->size(); i++)
        if (std::find(out.begin(), out.end(), (*v)[i]) == out.end()) out.push_back((*v)[i]);
    v->swap(out);
}

std::vector<std::string> complete_with_subcommands(Client* cl, const SubCommandDef* table, size_t n,
                                                   const std::string& prefix, CompleteFn fallback)
{
    size_t a = prefix.find_first_not_of(" \t");
    size_t b = a == std::string::npos ? a : prefix.find_first_of(" \t", a);
    if (b == std::string::npos) {                                   /* still the first word */
        std::string first = a == std::string::npos ? "" : prefix;
        std::vector<std::string> candidates = complete_subcommands(table, n, first);
        if (fallback) {
            std::vector<std::string> more = fallback(cl, first);
            candidates.insert(candidates.end(), more.begin(), more.end());
        }
        unique_in_order(&candidates);                               /* (a landmark may be called "home") */
        return candidates;
    }
    size_t c = prefix.find_first_not_of(" \t", b);
    std::string head = prefix.substr(0, c == std::string::npos ? prefix.size() : c);   /* the sub-command and the blanks after it */
    std::string rest = prefix.substr(head.size());                  /* its arguments as typed, a trailing blank too */
    std::string sub = lower(prefix.substr(a, b - a));
    for (size_t i = 0; i < n; i++) {
        if (sub != table[i].name) continue;
        std::vector<std::string> candidates;
        if (table[i].complete) candidates = table[i].complete(cl, rest);
        for (size_t k = 0; k < candidates.size(); k++) candidates[k] = head + candidates[k];
        return candidates;
    }
    return fallback ? fallback(cl, prefix) : std::vector<std::string>();
}

template <size_t N>
static void dispatch(Client* cl, const char* command, const SubCommandDef (&table)[N], const std::string& arg,
                     CommandFn bare = NULL, CommandFn other = NULL)
{
    dispatch_subcommands(cl, command, table, N, arg, bare, other);
}

/* ---- /chat, /im, /re -------------------------------------------------------------------------------- */

static const SubCommandDef G_CHAT_SUBCOMMANDS[] = {
    { "say",     cmd_say,     false, "TEXT", "speak in local chat",    NULL },
    { "whisper", cmd_whisper, false, "TEXT", "whisper in local chat",  NULL },
    { "shout",   cmd_shout,   false, "TEXT", "shout in local chat",    NULL },
};

static void cmd_chat(Client* cl, const std::string& arg) { dispatch(cl, "/chat", G_CHAT_SUBCOMMANDS, arg); }

/* ---- /tp ------------------------------------------------------------------------------------------- */

/* Teleport to the saved landmark called `name`; false when there is none. */
static bool teleport_to_landmark(Client* cl, const std::string& name)
{
    const Landmark* lm = find_landmark(cl, name);
    if (!lm) return false;
    Uuid lm_asset;
    if (uuid_parse(lm->location.c_str(), &lm_asset) && !uuid_is_zero(lm_asset)) {
        start_landmark_teleport(cl, lm_asset, lm->name);            /* one from the inventory: the asset says where */
        return true;
    }
    float pos[3];
    std::string region = parse_tp_args(lm->location, pos);
    say_line("* teleporting to landmark '%s' (%s)...", lm->name.c_str(), lm->location.c_str());
    if (region.empty()) say_line("* landmark '%s' has no region to go to", lm->name.c_str());
    else                start_teleport(cl, region, pos);
    return true;
}

/* "REGION [X Y Z]", and with landmark_too a saved landmark's name instead */
static void tp_to_region(Client* cl, const std::string& arg, bool landmark_too)
{
    std::string a = trim(arg);
    if (landmark_too && !a.empty() && teleport_to_landmark(cl, a)) return;
    float pos[3];
    std::string name = parse_tp_args(a, pos);
    if (name.empty()) { say_line("* usage: /tp REGION [X Y Z]   (or /tp to|req WHO, /tp accept, /tp home; /help tp)"); return; }
    start_teleport(cl, name, pos);
}
static void tp_region(Client* cl, const std::string& arg) { tp_to_region(cl, arg, false); }

/* who the whole argument names (not "who, then some text" as /im takes it) */
static bool resolve_person(Client* cl, const std::string& arg, Uuid* id) {
    std::string text = arg;
    return resolve_target(cl, &text, id);
}

static std::vector<std::string> complete_landmark(Client* cl, const std::string& prefix);
static std::vector<std::string> complete_landmark_name(Client* cl, const std::string& prefix);

static void tp_to(Client* cl, const std::string& arg) {
    if (arg.empty()) { say_line("* usage: /tp to WHO"); return; }
    Uuid target_id;
    if (!resolve_person(cl, arg, &target_id)) return;
    float target_pos[3] = {128, 128, 30};
    const RegionAvatar* ra = find_by_id(cl->region_avatars, target_id);
    if (ra) memcpy(target_pos, ra->pos, sizeof target_pos);
    start_teleport(cl, cl->cur.sim_name, target_pos);
    say_line("* teleporting to avatar at <%.0f, %.0f, %.0f>...", target_pos[0], target_pos[1], target_pos[2]);
}
static void tp_req(Client* cl, const std::string& arg) {
    if (arg.empty()) { say_line("* usage: /tp req WHO"); return; }
    Uuid target_id;
    if (!resolve_person(cl, arg, &target_id)) return;
    send_im(cl, target_id, "Teleport request", IM_TELEPORT_REQUEST);
    say_line("* sent teleport request to %s", uuid_str(target_id).c_str());
}
static void tp_accept(Client* cl, const std::string& arg) { teleport_accept_lure(cl); }
static void tp_home(Client* cl, const std::string& arg) { teleport_home(cl); }

static const SubCommandDef G_TP_SUBCOMMANDS[] = {
    { "to",     tp_to,     false, "WHO",            "teleport to an avatar in this region",             complete_friend },
    { "req",    tp_req,    false, "WHO",            "ask an avatar for a teleport lure",                complete_friend },
    { "accept", tp_accept, false, "",               "accept the last teleport offer",                   NULL },
    { "home",   tp_home,   false, "",               "teleport to your home location",                   NULL },
    { "region", tp_region, false, "REGION [X Y Z]", "same as /tp REGION: for a region named like one of these", NULL },
};

/* /tp REGION [X Y Z] (also REGION/x/y/z, or a saved landmark's name) or a sub-command.  "home" and
 * "accept" only count when nothing follows: "Home Sweet Home" is a region. */
static void cmd_tp(Client* cl, const std::string& arg) {
    std::string word, rest;
    split_word(arg, &word, &rest);
    std::string w = lower(word);
    bool region_name = (w == "home" || w == "accept") && !rest.empty();
    if (!region_name && run_subcommand(cl, G_TP_SUBCOMMANDS, arg, &word, &rest)) return;
    tp_to_region(cl, arg, true);
}

/* ---- /crowd ---------------------------------------------------------------------------------------- */

/* Make sure cl->crowds is there to use: recomputed when `recompute` (and when empty), else kept as it
 * is, which /crowd next and go need to work on the list that /crowd ls showed.  False, after saying
 * why, when there are none. */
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

static void crowd_ls(Client* cl, const std::string& arg) {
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

static void crowd_next(Client* cl, const std::string& arg) {
    if (prepare_crowds(cl, false)) teleport_to_crowd(cl, "next", (cl->current_crowd_index + 1) % cl->crowds.size());
}

static void crowd_go(Client* cl, const std::string& arg) {
    std::string a = trim(arg);
    if (a.empty()) {                                    /* the densest one, on a fresh count */
        if (prepare_crowds(cl, true)) teleport_to_crowd(cl, "densest", 0);
        return;
    }
    char* end = NULL;
    long n = strtol(a.c_str(), &end, 10);
    if (*end != 0 || n < 1) { say_line("* usage: /crowd go [INDEX]   (INDEX as /crowd ls numbers them)"); return; }
    if (!prepare_crowds(cl, false)) return;
    if ((size_t)n > cl->crowds.size()) {
        say_line("* there is no crowd %ld (%zu found, see /crowd ls)", n, cl->crowds.size());
        return;
    }
    teleport_to_crowd(cl, "chosen", (size_t)n - 1);
}

static const SubCommandDef G_CROWD_SUBCOMMANDS[] = {
    { "ls",   crowd_ls,   false, "",        "list the crowds in this region and who is in them", NULL },
    { "next", crowd_next, false, "",        "teleport to the next crowd of the list",            NULL },
    { "go",   crowd_go,   false, "[INDEX]", "teleport to crowd INDEX of /crowd ls (default: the densest)", NULL },
};

static void cmd_crowd(Client* cl, const std::string& arg) { dispatch(cl, "/crowd", G_CROWD_SUBCOMMANDS, arg, crowd_ls); }

/* ---- /who, /near, /loc ---------------------------------------------------------------------------- */

static void cmd_who(Client* cl, const std::string& arg) {
    if (cl->known.empty()) say_line("* nobody seen yet");
    for (size_t i = 0; i < cl->known.size(); i++)
        say_line("  %s  %s", uuid_str(cl->known[i].id).c_str(), clean(cl->known[i].name).c_str());
}
static void cmd_near(Client* cl, const std::string& arg) {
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
static void cmd_loc(Client* cl, const std::string& arg) {
    say_line("* %s <%.0f, %.0f, %.0f>", clean(cl->cur.sim_name).c_str(), cl->pos[0], cl->pos[1], cl->pos[2]);
}

/* ---- /land ----------------------------------------------------------------------------------------- */

static void land_media(Client* cl, const std::string& arg) {
    /* asks the sim; the answer is printed by on_parcel_properties (commands run as //land media
     * have g_captured_lines set, which is how we know to answer in local chat) */
    cl->parcel_report_to_chat = (g_captured_lines != nullptr);
    cl->parcel_report_deadline = now_s() + 3.0;
    cl->parcel_report_seq = send_parcel_request(cl);
}

static const SubCommandDef G_LAND_SUBCOMMANDS[] = {
    { "media", land_media, false, "", "show the media and music URLs of the parcel you are on", NULL },
};

static void cmd_land(Client* cl, const std::string& arg) { dispatch(cl, "/land", G_LAND_SUBCOMMANDS, arg); }

/* ---- /fr ------------------------------------------------------------------------------------------- */

/* the friend with this name (any case), or NULL */
static const Friend* find_friend_by_name(const Client* cl, const std::string& name)
{
    std::string want = lower(name);
    for (size_t i = 0; i < cl->friends.size(); i++)
        if (lower(cl->friends[i].name) == want) return &cl->friends[i];
    return NULL;
}

static void fr_add(Client* cl, const std::string& arg) {
    if (arg.empty()) { say_line("* usage: /fr add WHO"); return; }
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

static void fr_rm(Client* cl, const std::string& arg) {
    if (arg.empty()) { say_line("* usage: /fr rm WHO"); return; }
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

static void fr_ls(Client* cl, const std::string& arg) {
    if (cl->friends.empty()) say_line("* no friends in friend list (use /fr add WHO)");
    else {
        std::sort(cl->friends.begin(), cl->friends.end(), FriendCompare());
        say_line("* friends (%zu):", cl->friends.size());
        for (size_t i = 0; i < cl->friends.size(); i++)
            say_line("  [%s] %s <%s>", cl->friends[i].online ? "online" : "offline",
                     clean(cl->friends[i].name).c_str(),
                     uuid_str(cl->friends[i].id).c_str());
    }
}

static const SubCommandDef G_FR_SUBCOMMANDS[] = {
    { "ls",     fr_ls,  false, "",    "list friends and who is online", NULL },
    { "list",   fr_ls,  true,  NULL,  NULL,                             NULL },
    { "add",    fr_add, false, "WHO", "add a friend",                   complete_friend },
    { "rm",     fr_rm,  false, "WHO", "remove a friend",                complete_friend },
    { "remove", fr_rm,  true,  NULL,  NULL,                             NULL },
    { "del",    fr_rm,  true,  NULL,  NULL,                             NULL },
};

static void cmd_fr(Client* cl, const std::string& arg) { dispatch(cl, "/fr", G_FR_SUBCOMMANDS, arg, fr_ls); }

/* ---- /mark ------------------------------------------------------------------------------------------ */

static void mark_ls(Client* cl, const std::string& arg) {
    if (cl->landmarks.empty()) {
        say_line("* no saved landmarks (use /mark add NAME [Region/x/y/z])");
    } else {
        say_line("* saved landmarks (%zu):", cl->landmarks.size());
        for (size_t i = 0; i < cl->landmarks.size(); i++) {
            say_line("  %s -> %s", cl->landmarks[i].name.c_str(), cl->landmarks[i].location.c_str());
        }
    }
}

static void mark_add(Client* cl, const std::string& arg) {
    if (arg.empty()) {
        say_line("* usage: /mark add NAME [Region/x/y/z]");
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

static void mark_rm(Client* cl, const std::string& arg) {
    if (arg.empty()) {
        say_line("* usage: /mark rm NAME");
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

static void mark_go(Client* cl, const std::string& arg) {
    if (arg.empty()) { say_line("* usage: /mark go NAME"); return; }
    if (!teleport_to_landmark(cl, trim(arg))) say_line("* landmark not found: %s", clean(arg).c_str());
}

static void mark_info(Client* cl, const std::string& arg) {
    if (arg.empty()) {
        say_line("* usage: /mark info NAME");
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

static void mark_fetch(Client* cl, const std::string& arg) {
    if (cl->inventory_url.empty()) {
        say_line("* no inventory fetch capability available yet");
    } else {
        inventory_fetch(cl, cl->inventory_url);
        say_line("* fetching landmarks from inventory capability...");
    }
}

static const SubCommandDef G_MARK_SUBCOMMANDS[] = {
    { "ls",     mark_ls,    false, "",                    "list saved landmarks",                            NULL },
    { "list",   mark_ls,    true,  NULL,                  NULL,                                              NULL },
    { "add",    mark_add,   false, "NAME [Region/x/y/z]", "save the current location (or the one given) as NAME", NULL },
    { "rm",     mark_rm,    false, "NAME",                "delete a landmark",                               complete_landmark_name },
    { "remove", mark_rm,    true,  NULL,                  NULL,                                              NULL },
    { "del",    mark_rm,    true,  NULL,                  NULL,                                              NULL },
    { "go",     mark_go,    false, "NAME",                "teleport to a landmark",                          complete_landmark_name },
    { "info",   mark_info,  false, "NAME",                "show a landmark's location",                      complete_landmark_name },
    { "fetch",  mark_fetch, false, "",                    "fetch the landmarks of your inventory again",     NULL },
};

static void cmd_mark(Client* cl, const std::string& arg) { dispatch(cl, "/mark", G_MARK_SUBCOMMANDS, arg, mark_ls); }

/* ---- /obj (reserved) --------------------------------------------------------------------------------- */

/* The world objects: reserved so that the name and its verbs are taken (see docs/commands.md).  The
 * client does not track objects yet. */
static void obj_planned(Client* cl, const std::string& arg)
{
    say_line("* /obj is planned but not implemented yet (the client does not track world objects)");
}

static const SubCommandDef G_OBJ_SUBCOMMANDS[] = {
    { "ls",    obj_planned, false, "[DIST]",           "(planned) list nearby objects",                          NULL },
    { "info",  obj_planned, false, "OBJECT",           "(planned) properties and permissions of an object",      NULL },
    { "touch", obj_planned, false, "OBJECT",           "(planned) touch an object",                              NULL },
    { "sit",   obj_planned, false, "OBJECT",           "(planned) sit on an object",                             NULL },
    { "mv",    obj_planned, false, "OBJECT POSITION",  "(planned) move an object, if permitted",                 NULL },
    { "take",  obj_planned, false, "OBJECT",           "(planned) take an object into your inventory",           NULL },
    { "rm",    obj_planned, false, "OBJECT",           "(planned) delete an object from the world, after confirmation", NULL },
};

static void cmd_obj(Client* cl, const std::string& arg) { dispatch(cl, "/obj", G_OBJ_SUBCOMMANDS, arg); }

/* ---- the rest ----------------------------------------------------------------------------------------- */

static void cmd_quit(Client* cl, const std::string& arg) { client_logout(cl); }
static void cmd_help(Client* cl, const std::string& arg);

static std::vector<std::string> complete_landmark(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates;
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        if (match_prefix(cl->landmarks[i].name, prefix)) candidates.push_back(cl->landmarks[i].name);
        if (match_prefix(cl->landmarks[i].location, prefix)) candidates.push_back(cl->landmarks[i].location);
    }
    return candidates;
}

static std::vector<std::string> complete_landmark_name(Client* cl, const std::string& prefix) {
    std::vector<std::string> candidates;
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        if (match_prefix(cl->landmarks[i].name, prefix)) candidates.push_back(cl->landmarks[i].name);
    }
    return candidates;
}

std::vector<std::string> complete_friend(Client* cl, const std::string& prefix) {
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

/* ---- older spellings ---------------------------------------------------------------------------------- */

/* what the commands were called before: they still work, so that scripts, ~/.slchat/onload and
 * habits do, but nothing lists or completes them.  Where an old command is a new one with a
 * sub-command in front, it is that. */
static void legacy_ls(Client* cl, const std::string& arg)       { cmd_inv(cl, "ls " + arg); }
static void legacy_cd(Client* cl, const std::string& arg)       { cmd_inv(cl, "cd " + arg); }
static void legacy_objseek(Client* cl, const std::string& arg)  { cmd_inv(cl, "find " + arg); }
static void legacy_attach(Client* cl, const std::string& arg)   { cmd_inv(cl, "attach " + arg); }
static void legacy_detach(Client* cl, const std::string& arg)   { cmd_inv(cl, "detach " + arg); }
static void legacy_tpcrowd(Client* cl, const std::string& arg)  { crowd_go(cl, ""); }
/* "/friends" and "/friends <anything>" listed them */
static void legacy_friend(Client* cl, const std::string& arg)   { dispatch(cl, "/fr", G_FR_SUBCOMMANDS, arg, fr_ls, fr_ls); }

/* ---- the table ---------------------------------------------------------------------------------------- */

struct CommandDef {
    const char* name;
    const char* usage;          /* "/im WHO TEXT"; NULL for a command that is only its sub-commands (listed from the table) */
    const char* help;           /* what it does, in a line; NULL: an older spelling, whose `usage` is what replaced it */
    void (*handler)(Client* cl, const std::string& arg);
    CompleteFn  complete;       /* of the argument; of what the command takes without a sub-command, if it has some */
    const SubCommandDef* subs;
    size_t      nsubs;
};

#define NO_SUBS nullptr, 0
#define SUBS(table) table, COUNT_OF(table)

static const CommandDef G_COMMANDS[] = {
    /* communication */
    { "/chat",      NULL,                   "talk in local chat",                       cmd_chat,       NULL,             SUBS(G_CHAT_SUBCOMMANDS) },
    { "/im",        "/im WHO TEXT",         "send an instant message (WHO: uuid, \"quoted name\" or a name seen in chat)", cmd_im, complete_friend, NO_SUBS },
    { "/re",        "/re TEXT",             "reply to the last instant message",        cmd_r,          NULL,             NO_SUBS },
    /* teleporting and moving */
    { "/tp",        "/tp REGION [X Y Z]",   "teleport (REGION may be Region/x/y/z or a landmark); or a sub-command", cmd_tp, complete_landmark, SUBS(G_TP_SUBCOMMANDS) },
    { "/crowd",     NULL,                   "find and join groups of avatars",          cmd_crowd,      NULL,             SUBS(G_CROWD_SUBCOMMANDS) },
    /* people and places */
    { "/fr",        NULL,                   "friends",                                  cmd_fr,         NULL,             SUBS(G_FR_SUBCOMMANDS) },
    { "/who",       "/who",                 "everybody seen so far, with their ids",    cmd_who,        NULL,             NO_SUBS },
    { "/mark",      NULL,                   "landmarks and bookmarks",                  cmd_mark,       NULL,             SUBS(G_MARK_SUBCOMMANDS) },
    /* inventory and the world */
    { "/inv",       NULL,                   "your inventory, and putting its items into the world", cmd_inv, NULL,         G_INV_SUBCOMMANDS, G_INV_SUBCOMMANDS_COUNT },
    { "/obj",       NULL,                   "(planned) objects in the world",           cmd_obj,        NULL,             SUBS(G_OBJ_SUBCOMMANDS) },
    { "/loc",       "/loc",                 "your region and position",                 cmd_loc,        NULL,             NO_SUBS },
    { "/near",      "/near [DIST]",         "avatars around you (default 30 m, 0 = the whole region)", cmd_near, NULL,     NO_SUBS },
    { "/land",      NULL,                   "the parcel you are on",                    cmd_land,       NULL,             SUBS(G_LAND_SUBCOMMANDS) },
    /* the client */
    { "/alias",     "/alias [NAME [EXPANSION]]", "list, show or define a command shortcut", cmd_alias,  complete_alias,   NO_SUBS },
    { "/unalias",   "/unalias NAME",        "remove a shortcut",                        cmd_unalias,    complete_alias,   NO_SUBS },
    { "/scr",       "/scr [NAME [ARGS]] | ls | kill PID | scan", "run ~/.slchat/scripts/NAME in the background; list, stop or rescan them", cmd_script, complete_script, NO_SUBS },
#ifdef SL_ENABLE_IPC
    { "/ipc",       "/ipc [send PID|general TEXT]", "companion channels: sockets, pipes, status, peers", cmd_ipc, complete_ipc, NO_SUBS },
#endif
    { "/help",      "/help [COMMAND]",      "this list; or what a command and its sub-commands do", cmd_help, NULL,       NO_SUBS },
    { "/quit",      "/quit",                "log out and exit",                         cmd_quit,       NULL,             NO_SUBS },

    /* older spellings (see above): the usage says what to type instead */
    { "/say",       "/chat say TEXT",       NULL, cmd_say,        NULL,             NO_SUBS },
    { "/s",         "/chat say TEXT",       NULL, cmd_say,        NULL,             NO_SUBS },
    { "/shout",     "/chat shout TEXT",     NULL, cmd_shout,      NULL,             NO_SUBS },
    { "/whisper",   "/chat whisper TEXT",   NULL, cmd_whisper,    NULL,             NO_SUBS },
    { "/r",         "/re TEXT",             NULL, cmd_r,          NULL,             NO_SUBS },
    { "/tpto",      "/tp to WHO",           NULL, tp_to,          complete_friend,  NO_SUBS },
    { "/tprequest", "/tp req WHO",          NULL, tp_req,         complete_friend,  NO_SUBS },
    { "/accept",    "/tp accept",           NULL, tp_accept,      NULL,             NO_SUBS },
    { "/home",      "/tp home",             NULL, tp_home,        NULL,             NO_SUBS },
    { "/tpcrowd",   "/crowd go",            NULL, legacy_tpcrowd, NULL,             NO_SUBS },
    { "/tpcrowdnext", "/crowd next",        NULL, crowd_next,     NULL,             NO_SUBS },
    { "/lscrowds",  "/crowd ls",            NULL, crowd_ls,       NULL,             NO_SUBS },
    { "/friendlist", "/fr",                 NULL, legacy_friend,         complete_friend,  SUBS(G_FR_SUBCOMMANDS) },
    { "/friends",   "/fr",                  NULL, legacy_friend,         complete_friend,  SUBS(G_FR_SUBCOMMANDS) },
    { "/friend",    "/fr",                  NULL, legacy_friend,         complete_friend,  SUBS(G_FR_SUBCOMMANDS) },
    { "/lmark",     "/mark",                NULL, cmd_mark,       NULL,             SUBS(G_MARK_SUBCOMMANDS) },
    { "/landmarks", "/mark",                NULL, cmd_mark,       NULL,             SUBS(G_MARK_SUBCOMMANDS) },
    { "/ls",        "/inv ls",              NULL, legacy_ls,      NULL,             NO_SUBS },
    { "/lsinv",     "/inv ls",              NULL, legacy_ls,      NULL,             NO_SUBS },
    { "/cd",        "/inv cd",              NULL, legacy_cd,      NULL,             NO_SUBS },
    { "/objseek",   "/inv find",            NULL, legacy_objseek, NULL,             NO_SUBS },
    { "/attach",    "/inv attach",          NULL, legacy_attach,  NULL,             NO_SUBS },
    { "/detach",    "/inv detach",          NULL, legacy_detach,  NULL,             NO_SUBS },
    { "/nearby",    "/near",                NULL, cmd_near,       NULL,             NO_SUBS },
    { "/where",     "/loc",                 NULL, cmd_loc,        NULL,             NO_SUBS },
    { "/parcelmedia", "/land media",        NULL, land_media,     NULL,             NO_SUBS },
    { "/media",     "/land media",          NULL, land_media,     NULL,             NO_SUBS },
    { "/script",    "/scr",                 NULL, cmd_script,     complete_script,  NO_SUBS },
    { "/exit",      "/quit",                NULL, cmd_quit,       NULL,             NO_SUBS },
    { "/?",         "/help",                NULL, cmd_help,       NULL,             NO_SUBS },
};

static const CommandDef* find_command(const std::string& verb)
{
    for (size_t i = 0; i < COUNT_OF(G_COMMANDS); i++)
        if (verb == G_COMMANDS[i].name) return &G_COMMANDS[i];
    return NULL;
}

bool client_is_command(const std::string& verb) { return find_command(verb) != NULL; }

/* "/inv ls|cd|find|..." for a command that is only its sub-commands */
static std::string usage_of(const CommandDef& def)
{
    if (def.usage) return def.usage;
    std::string u = def.name;
    const char* sep = " ";
    for (size_t i = 0; i < def.nsubs; i++) {
        if (def.subs[i].alias) continue;
        u += sep;
        u += def.subs[i].name;
        sep = "|";
    }
    return u;
}

static void cmd_help(Client* cl, const std::string& arg)
{
    std::string want = lower(trim(arg));
    if (!want.empty()) {
        if (want[0] != '/') want = "/" + want;
        const CommandDef* def = find_command(want);
        if (!def) { say_line("* no command %s (try /help)", clean(want).c_str()); return; }
        if (!def->help) { say_line("* %s is the old spelling of %s", def->name, def->usage); return; }
        say_line("%s", usage_of(*def).c_str());
        say_line("  %s", def->help);
        if (def->subs) say_subcommands(def->name, def->subs, def->nsubs);
        return;
    }
    say_line("plain text   say in local chat");
    say_line("//COMMAND    run a command and say its output in local chat");
    size_t width = 0;
    for (size_t i = 0; i < COUNT_OF(G_COMMANDS); i++)
        if (G_COMMANDS[i].help) width = std::max(width, usage_of(G_COMMANDS[i]).size());
    width = std::min<size_t>(width, 34);
    for (size_t i = 0; i < COUNT_OF(G_COMMANDS); i++)
        if (G_COMMANDS[i].help) say_line("%-*s  %s", (int)width, usage_of(G_COMMANDS[i]).c_str(), G_COMMANDS[i].help);
    say_line("/help COMMAND lists the sub-commands of one (/help inv); older names (/lsinv, /tpto, ...) still work");
}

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

/* What the UI puts in place of the word being typed: the candidates of a completion function
 * complete all of arg_prefix, so the words typed before the last one are cut off them. */
static void cut_to_last_word(const std::string& arg_prefix, std::vector<std::string>* candidates)
{
    size_t sp = arg_prefix.find_last_of(' ');
    if (sp == std::string::npos) return;
    std::string typed = arg_prefix.substr(0, sp + 1);
    std::vector<std::string> cut;
    for (size_t i = 0; i < candidates->size(); i++) {
        if (match_prefix((*candidates)[i], typed)) cut.push_back((*candidates)[i].substr(typed.size()));
    }
    candidates->swap(cut);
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
        for (size_t i = 0; i < COUNT_OF(G_COMMANDS); i++) {
            if (G_COMMANDS[i].help && match_prefix(G_COMMANDS[i].name, prefix)) {    /* not the older spellings */
                candidates.push_back(G_COMMANDS[i].name);
            }
        }
        for (std::map<std::string, std::string>::const_iterator it = cl->aliases.begin(); it != cl->aliases.end(); ++it) {
            if (match_prefix("/" + it->first, prefix)) candidates.push_back("/" + it->first);
        }
        return candidates;
    }

    std::string cmd, arg_prefix;
    std::string typed = line.substr(0, cursor);
    split_word(typed, &cmd, &arg_prefix);
    if (!arg_prefix.empty() && isspace((unsigned char)typed[typed.size() - 1])) arg_prefix += ' ';   /* "/inv cd " asks for what follows "cd" */
    cmd = lower(cmd);

    const CommandDef* def = find_command(cmd);
    if (!def) return {};
    std::vector<std::string> candidates;
    if (def->subs) candidates = complete_with_subcommands(cl, def->subs, def->nsubs, arg_prefix, def->complete);
    else if (def->complete) candidates = def->complete(cl, arg_prefix);
    cut_to_last_word(arg_prefix, &candidates);
    return candidates;
}
