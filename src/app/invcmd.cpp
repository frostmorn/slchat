#include "app/invcmd.h"

#include "base/output.h"
#include "base/util.h"
#include "proto/protocol.h"
#include "session/inv.h"
#include "session/rez.h"
#include "session/send.h"

#include <algorithm>
#include <cmath>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- reading the arguments --------------------------------------------------------------------- */

struct Tok { std::string text; size_t start; };

static std::vector<Tok> tokens(const std::string& s)
{
    std::vector<Tok> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && isspace((unsigned char)s[i])) i++;
        size_t e = i;
        while (e < s.size() && !isspace((unsigned char)s[e])) e++;
        if (e > i) { Tok t; t.text = s.substr(i, e - i); t.start = i; out.push_back(t); }
        i = e;
    }
    return out;
}

/* a number in a position, as typed: "128", "-3.5", or one of "<128," "128," "30>" */
static bool parse_coord(const std::string& tok, float* out)
{
    std::string t = tok;
    while (!t.empty() && t[0] == '<') t.erase(0, 1);
    while (!t.empty() && (t[t.size() - 1] == '>' || t[t.size() - 1] == ',')) t.erase(t.size() - 1);
    if (t.empty()) return false;
    char* end = NULL;
    double v = strtod(t.c_str(), &end);
    if (*end != 0 || !std::isfinite(v)) return false;
    *out = (float)v;
    return true;
}

/* A position at the end of s: three numbers, or "x,y,z", "<x, y, z>", "x/y/z" in one word.  *head
 * is what comes before it.  (Region coordinates, like everything the sim takes.) */
static bool split_position(const std::string& s, float pos[3], std::string* head)
{
    std::vector<Tok> t = tokens(s);
    if (t.empty()) return false;
    float v[3];
    const Tok& last = t.back();
    if (last.text.find_first_of(",/") != std::string::npos) {
        std::string w = last.text;
        std::replace(w.begin(), w.end(), '/', ',');
        std::vector<std::string> parts;
        size_t from = 0;
        for (;;) {
            size_t c = w.find(',', from);
            parts.push_back(w.substr(from, c == std::string::npos ? c : c - from));
            if (c == std::string::npos) break;
            from = c + 1;
        }
        if (parts.size() == 4 && parts[3].empty()) parts.pop_back();
        if (parts.size() == 3 && parse_coord(parts[0], &v[0]) && parse_coord(parts[1], &v[1]) && parse_coord(parts[2], &v[2])) {
            memcpy(pos, v, sizeof v);
            *head = trim(s.substr(0, last.start));
            return true;
        }
    }
    if (t.size() >= 3) {
        size_t n = t.size();
        if (parse_coord(t[n - 3].text, &v[0]) && parse_coord(t[n - 2].text, &v[1]) && parse_coord(t[n - 1].text, &v[2])) {
            memcpy(pos, v, sizeof v);
            *head = trim(s.substr(0, t[n - 3].start));
            return true;
        }
    }
    return false;
}

/* inside a region, and not somewhere absurd: the sim has the final say, this is for typing mistakes */
static bool position_ok(const float p[3])
{
    return p[0] >= 0 && p[0] <= 4096 && p[1] >= 0 && p[1] <= 4096 && p[2] >= -100 && p[2] <= 10000;
}

/* ---- finding the item ------------------------------------------------------------------------- */

/* The one item `query` names, or NULL after saying why not: nothing is called that, or several
 * things are (their paths are listed, so that one can be named in full). */
static const InventoryItem* item_or_say(Client* cl, const std::string& query)
{
    std::vector<const InventoryItem*> found = find_inventory_items(cl, query);
    if (found.size() == 1) return found[0];
    if (found.empty()) {
        if (cl->inventory_items.empty()) say_line("* the inventory is not loaded yet (it is fetched after login, /mark fetch asks again)");
        else say_line("* inventory item not found: %s", clean(query).c_str());
        return NULL;
    }
    say_line("* '%s' names %zu items, use a full path:", clean(query).c_str(), found.size());
    for (size_t i = 0; i < found.size() && i < 5; i++) say_line("  %s", clean(get_inventory_item_path(cl, *found[i])).c_str());
    if (found.size() > 5) say_line("  ... and %zu more", found.size() - 5);
    return NULL;
}

/* "ITEM [POSITION]": the whole text is tried as an item first (names contain blanks and digits),
 * then without a position at its end */
static void split_item_position(const Client* cl, const std::string& arg, std::string* item, float pos[3], bool* have_pos)
{
    *have_pos = false;
    *item = trim(arg);
    if (!find_inventory_items(cl, *item).empty()) return;
    std::string head;
    float p[3];
    if (split_position(*item, p, &head) && !head.empty()) {
        memcpy(pos, p, sizeof p);
        *have_pos = true;
        *item = head;
    }
}

/* "ITEM [POINT]": likewise, the point being up to four words ("right upper arm") at the end */
static void split_item_point(const Client* cl, const std::string& arg, std::string* item, int* point)
{
    *point = 0;
    *item = trim(arg);
    if (!find_inventory_items(cl, *item).empty()) return;
    std::vector<Tok> t = tokens(*item);
    for (size_t k = std::min<size_t>(4, t.size() - (t.empty() ? 0 : 1)); k >= 1; k--) {
        std::string suffix = (*item).substr(t[t.size() - k].start);
        int id = attachment_point_by_name(suffix);
        if (id > 0) {
            *point = id;
            *item = trim((*item).substr(0, t[t.size() - k].start));
            return;
        }
    }
}

/* ---- ls, cd, find ------------------------------------------------------------------------------- */

/* the folder a command argument names, or NULL after saying so */
static const InventoryFolder* folder_or_say(Client* cl, const std::string& path, const std::string& arg)
{
    const InventoryFolder* folder = find_folder_by_path(cl, path);
    if (!folder) say_line("* inventory folder not found: %s", clean(arg).c_str());
    return folder;
}

/* "type: landmark (3), id: <uuid>" */
static std::string item_info(const InventoryItem& item)
{
    char buf[160];
    snprintf(buf, sizeof buf, "type: %s (%d), id: %s", asset_type_name(item.type), item.type, uuid_str(item.id).c_str());
    return buf;
}

static void inv_ls(Client* cl, const std::string& arg)
{
    const InventoryFolder* folder = folder_or_say(cl, arg.empty() ? cl->current_inv_path : arg, arg);
    if (!folder) return;
    std::string fpath = get_inventory_folder_path(cl, folder->id);
    say_line("* contents of %s:", clean(fpath).c_str());

    size_t count = 0;
    for (auto const& pair : cl->inventory_folders) {
        if (uuid_eq(pair.second.parent_id, folder->id)) {
            say_line("  [dir]  %s/", clean(pair.second.name).c_str());
            count++;
        }
    }
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        const InventoryItem& item = cl->inventory_items[i];
        if (uuid_eq(item.folder_id, folder->id)) {
            say_line("  [item] %s (%s)", clean(item.name).c_str(), item_info(item).c_str());
            count++;
        }
    }
    if (count == 0) say_line("  (empty)");
}

static void inv_cd(Client* cl, const std::string& arg)
{
    std::string path_arg = trim(arg);
    if (path_arg.empty()) path_arg = "/";
    const InventoryFolder* folder = folder_or_say(cl, path_arg, arg);
    if (!folder) return;
    cl->current_inv_path = get_inventory_folder_path(cl, folder->id);
    say_line("* current inventory path: %s", clean(cl->current_inv_path).c_str());
}

static void inv_find(Client* cl, const std::string& arg)
{
    if (arg.empty()) { say_line("* usage: /inv find NAME"); return; }
    std::string query = lower(arg);
    size_t found_count = 0;
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        const InventoryItem& item = cl->inventory_items[i];
        std::string path = lower(get_inventory_item_path(cl, item));
        if (path.find(query) != std::string::npos || lower(item.name).find(query) != std::string::npos) {
            say_line("  %s -> path: %s (%s)", clean(item.name).c_str(),
                     clean(get_inventory_item_path(cl, item)).c_str(), item_info(item).c_str());
            found_count++;
            if (found_count >= 20) {
                say_line("* (showing first 20 matches)");
                break;
            }
        }
    }
    if (found_count == 0) say_line("* no inventory items matching '%s'", clean(arg).c_str());
}

/* ---- rez ------------------------------------------------------------------------------------------ */

static void say_rez_where(Client* cl, const float pos[3], bool defaulted)
{
    say_line("  at <%.1f, %.1f, %.1f> in %s%s", pos[0], pos[1], pos[2], clean(cl->cur.sim_name).c_str(),
             defaulted ? " (2 m ahead of you; give a POSITION to choose)" : "");
}

/* /inv rez prim [SHAPE] [scale=S | scale=X,Y,Z] [material=NAME] [POSITION] */
static void rez_prim(Client* cl, const std::string& arg)
{
    float pos[3];
    bool have_pos = false;
    std::string head = trim(arg);
    std::string before_pos;
    if (split_position(head, pos, &before_pos)) { have_pos = true; head = before_pos; }

    PrimShape shape;
    prim_shape_by_name("box", &shape);
    PrimSpec spec = prim_spec(shape);
    std::string shape_name = "box", material_name = "wood";
    bool shape_given = false;

    std::vector<Tok> t = tokens(head);
    for (size_t i = 0; i < t.size(); i++) {
        std::string w = lower(t[i].text);
        if (w.compare(0, 6, "scale=") == 0) {
            std::vector<float> v;
            std::string rest = w.substr(6);
            for (size_t from = 0; ; ) {
                size_t c = rest.find(',', from);
                float f;
                if (!parse_coord(rest.substr(from, c == std::string::npos ? c : c - from), &f)) { v.clear(); v.push_back(-1); v.push_back(-1); break; }
                v.push_back(f);
                if (c == std::string::npos) break;
                from = c + 1;
            }
            if (v.size() == 1) { v.push_back(v[0]); v.push_back(v[0]); }
            bool ok = v.size() == 3;
            for (size_t k = 0; ok && k < v.size(); k++) ok = v[k] >= 0.01f && v[k] <= 64.0f;
            if (!ok) { say_line("* scale= takes a size or X,Y,Z, each from 0.01 to 64 m"); return; }
            for (int k = 0; k < 3; k++) spec.scale[k] = v[k];
        } else if (w.compare(0, 9, "material=") == 0) {
            int m = material_by_name(w.substr(9));
            if (m < 0) {
                std::string names;
                std::vector<std::string> all = material_names();
                for (size_t k = 0; k < all.size(); k++) names += (k ? " " : "") + all[k];
                say_line("* unknown material '%s' (%s)", clean(w.substr(9)).c_str(), names.c_str());
                return;
            }
            spec.material = m;
            material_name = w.substr(9);
        } else if (!shape_given && prim_shape_by_name(w, &shape)) {
            spec.shape = shape;
            shape_name = w;
            shape_given = true;
        } else {
            std::string names;
            std::vector<std::string> all = prim_shape_names();
            for (size_t k = 0; k < all.size(); k++) names += (k ? " " : "") + all[k];
            say_line("* don't know '%s': a prim takes a shape (%s), scale=, material= and a position", clean(t[i].text).c_str(), names.c_str());
            return;
        }
    }
    if (have_pos && !position_ok(pos)) { say_line("* that position is not inside a region"); return; }
    if (!have_pos) rez_default_position(cl, pos);

    say_line("* rezzing a %s %s prim, %.2f x %.2f x %.2f m", material_name.c_str(), shape_name.c_str(),
             spec.scale[0], spec.scale[1], spec.scale[2]);
    say_rez_where(cl, pos, !have_pos);
    send_rez_prim(cl, spec, pos);
}

static void inv_rez(Client* cl, const std::string& arg)
{
    std::string a = trim(arg);
    if (a.empty()) {
        say_line("* usage: /inv rez ITEM [POSITION]   or   /inv rez prim [SHAPE] [scale=..] [material=..] [POSITION]");
        return;
    }
    std::string word, rest;
    split_word(a, &word, &rest);
    if (lower(word) == "prim") { rez_prim(cl, rest); return; }   /* (an item of that name: use its full path) */

    std::string query;
    float pos[3];
    bool have_pos;
    split_item_position(cl, a, &query, pos, &have_pos);
    const InventoryItem* item = item_or_say(cl, query);
    if (!item) return;
    if (item->type != AT_OBJECT) {
        say_line("* '%s' is %s, not an object: only objects can be rezzed", clean(item->name).c_str(), asset_type_name(item->type));
        return;
    }
    if (have_pos && !position_ok(pos)) { say_line("* that position is not inside a region"); return; }
    if (!have_pos) rez_default_position(cl, pos);

    say_line("* rezzing '%s' (%s)", clean(item->name).c_str(), clean(get_inventory_item_path(cl, *item)).c_str());
    say_rez_where(cl, pos, !have_pos);
    if (!(item->owner_mask & PERM_COPY)) say_line("  (no copy: it leaves your inventory)");
    send_rez_item(cl, *item, pos);
}

/* ---- attach, detach, give, rm --------------------------------------------------------------------- */

static void inv_attach(Client* cl, const std::string& arg)
{
    if (arg.empty()) { say_line("* usage: /inv attach ITEM [POINT]   (POINT: chest, skull, left_hand, ... or 1-55)"); return; }
    std::string query;
    int point;
    split_item_point(cl, arg, &query, &point);
    const InventoryItem* item = item_or_say(cl, query);
    if (!item) return;
    if (item->type != AT_OBJECT) {
        say_line("* '%s' is %s, not an object: only objects can be attached", clean(item->name).c_str(), asset_type_name(item->type));
        return;
    }
    send_attach(cl, *item, point);
    say_line("* attaching '%s' (%s) to %s", clean(item->name).c_str(), uuid_str(item->id).c_str(),
             point ? attachment_point_name(point) : "the point it was made for");
}

static void inv_detach(Client* cl, const std::string& arg)
{
    if (arg.empty()) { say_line("* usage: /inv detach ITEM"); return; }
    const InventoryItem* item = item_or_say(cl, arg);
    if (!item) return;
    send_detach(cl, item->id);
    say_line("* detaching '%s' (%s)", clean(item->name).c_str(), uuid_str(item->id).c_str());
}

static void inv_give(Client* cl, const std::string& arg)
{
    if (arg.empty()) { say_line("* usage: /inv give WHO ITEM"); return; }
    Uuid to;
    std::string query = arg;
    if (!resolve_target(cl, &query, &to)) return;
    if (query.empty()) { say_line("* usage: /inv give WHO ITEM"); return; }
    const InventoryItem* item = item_or_say(cl, query);
    if (!item) return;
    if (!(item->owner_mask & PERM_TRANSFER)) {
        say_line("* you cannot give away '%s': it has no transfer permission", clean(item->name).c_str());
        return;
    }
    send_give_item(cl, to, *item);
    say_line("* offered '%s' to %s", clean(item->name).c_str(), uuid_str(to).c_str());
    if (!(item->owner_mask & PERM_COPY)) say_line("  (no copy: it leaves your inventory when they accept)");
}

/* An item goes to the Trash first, as in the viewer; removing one that is already there deletes it
 * for good.  Our copy of the inventory is changed at once: the sim does not tell us. */
static void inv_rm(Client* cl, const std::string& arg)
{
    if (arg.empty()) { say_line("* usage: /inv rm ITEM"); return; }
    const InventoryItem* found = item_or_say(cl, arg);
    if (!found) return;
    InventoryItem item = *found;                        /* what we forget below is what `found` points to */
    if (inventory_in_trash(cl, item)) {
        send_purge_item(cl, item.id);
        inventory_forget_item(cl, item.id);
        say_line("* deleted '%s' for good", clean(item.name).c_str());
        return;
    }
    const InventoryFolder* trash = find_trash_folder(cl);
    if (!trash) {
        say_line("* cannot find the Trash folder, so nothing was deleted");
        return;
    }
    send_move_item(cl, item.id, trash->id);
    InventoryItem* mine = find_by_id(cl->inventory_items, item.id);
    if (mine) mine->folder_id = trash->id;
    say_line("* moved '%s' to the Trash (rm it again to delete it for good)", clean(item.name).c_str());
}

/* ---- completion ----------------------------------------------------------------------------------- */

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

static std::vector<std::string> complete_inventory_item(Client* cl, const std::string& prefix)
{
    std::vector<std::string> candidates;
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        const InventoryItem& item = cl->inventory_items[i];
        complete_path(cl, item.name, get_inventory_item_path(cl, item), prefix, &candidates);
    }
    return sorted_unique(candidates);
}

static std::vector<std::string> complete_folder(Client* cl, const std::string& prefix)
{
    std::vector<std::string> candidates;
    for (auto const& pair : cl->inventory_folders) {
        if (uuid_eq(pair.second.id, cl->inventory_root_id)) continue;      /* "/" has no name to offer */
        complete_path(cl, pair.second.name, get_inventory_folder_path(cl, pair.second.id), prefix, &candidates);
    }
    return sorted_unique(candidates);
}

/* what is being typed is the last word of `prefix`: the candidates (from `options`) that start with it, each with the words before it in front */
static void complete_last_word(const std::string& prefix, const std::vector<std::string>& options, std::vector<std::string>* out)
{
    size_t sp = prefix.find_last_of(' ');
    std::string head = sp == std::string::npos ? "" : prefix.substr(0, sp + 1);
    std::string last = sp == std::string::npos ? prefix : prefix.substr(sp + 1);
    for (size_t i = 0; i < options.size(); i++)
        if (match_prefix(options[i], last)) out->push_back(head + options[i]);
}

static std::vector<std::string> complete_rez(Client* cl, const std::string& prefix)
{
    std::string word, rest;
    split_word(prefix, &word, &rest);
    if (lower(word) == "prim" && prefix.find(' ') != std::string::npos) {      /* "prim " and on: shapes and options */
        std::vector<std::string> options = prim_shape_names(), out;
        options.push_back("scale=");
        options.push_back("material=");
        std::vector<std::string> mats = material_names();
        for (size_t i = 0; i < mats.size(); i++) options.push_back("material=" + mats[i]);
        complete_last_word(prefix, options, &out);
        return out;
    }
    std::vector<std::string> c = complete_inventory_item(cl, prefix);
    if (prefix.find(' ') == std::string::npos && match_prefix("prim", prefix)) c.push_back("prim");
    return c;
}

static std::vector<std::string> complete_attach(Client* cl, const std::string& prefix)
{
    std::vector<std::string> c = complete_inventory_item(cl, prefix);
    size_t sp = prefix.find_last_of(' ');
    if (sp != std::string::npos && !find_inventory_items(cl, trim(prefix.substr(0, sp))).empty())
        complete_last_word(prefix, attachment_point_names(), &c);                 /* ITEM is typed: its POINT */
    return c;
}

static std::vector<std::string> complete_give(Client* cl, const std::string& prefix)
{
    size_t sp = prefix.find(' ');
    if (sp == std::string::npos) return complete_friend(cl, prefix);
    std::string head = prefix.substr(0, sp + 1), rest = prefix.substr(sp + 1);    /* WHO, then ITEM */
    std::vector<std::string> c = complete_inventory_item(cl, rest);
    for (size_t i = 0; i < c.size(); i++) c[i] = head + c[i];
    return c;
}

/* ---- the command ----------------------------------------------------------------------------------- */

const SubCommandDef G_INV_SUBCOMMANDS[] = {
    { "ls",     inv_ls,     false, "[PATH]",          "list a folder (default: the current one)",               complete_folder },
    { "cd",     inv_cd,     false, "PATH",            "change the current inventory folder",                    complete_folder },
    { "find",   inv_find,   false, "NAME",            "search the inventory; shows the full paths",             complete_inventory_item },
    { "rez",    inv_rez,    false, "ITEM [POSITION]", "rez an object into the world; \"prim [SHAPE]\" makes a new prim", complete_rez },
    { "attach", inv_attach, false, "ITEM [POINT]",    "wear an object (POINT: chest, left_hand, ... or 1-55)",  complete_attach },
    { "detach", inv_detach, false, "ITEM",            "take an attached object off",                            complete_inventory_item },
    { "give",   inv_give,   false, "WHO ITEM",        "offer an item to another avatar",                        complete_give },
    { "rm",     inv_rm,     false, "ITEM",            "delete an item (to the Trash; from there, for good)",    complete_inventory_item },
};
const size_t G_INV_SUBCOMMANDS_COUNT = sizeof(G_INV_SUBCOMMANDS) / sizeof(G_INV_SUBCOMMANDS[0]);

void cmd_inv(Client* cl, const std::string& arg)
{
    dispatch_subcommands(cl, "/inv", G_INV_SUBCOMMANDS, G_INV_SUBCOMMANDS_COUNT, arg, NULL, NULL);
}
