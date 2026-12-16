#include "session/inv.h"

#include "base/llsd.h"
#include "base/util.h"
#include "proto/protocol.h"
#include "session/landmarks.h"

#include <algorithm>
#include <string.h>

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
    http_start(&cl->http, &cl->inventory_req, "INVENTORY", http_status_cb<Client, on_inventory>, cl->inventory_url, body, 30);
}
/* FetchInventoryDescendents2 is not recursive: asking for the inventory root only lists the
 * *names* of its subfolders. Landmarks live inside Landmarks (and Favorites), so walk
 * root -> Landmarks/Favorites -> their subfolders, one batch per reply (see on_inventory). */
void inventory_fetch(Client* cl, const std::string& url)
{
    if (url.empty() || cl->inventory_req.active || !cl->inventory_pending.empty()) return;
    if (uuid_is_zero(cl->inventory_root_id)) {
        say_line("* inventory root folder unknown, cannot fetch landmarks");
        return;
    }
    cl->inventory_url = url;
    cl->inventory_seen.clear();
    cl->inventory_seen.insert(uuid_str(cl->inventory_root_id));
    cl->inventory_pending.push_back(cl->inventory_root_id);
    inventory_request_next(cl);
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
/* the folder whose full path is `path` (any case), or NULL */
static const InventoryFolder* folder_at_path(const Client* cl, const std::string& path)
{
    std::string want = lower(path);
    for (auto const& pair : cl->inventory_folders) {
        if (lower(get_inventory_folder_path(cl, pair.second.id)) == want) {
            return &pair.second;
        }
    }
    return nullptr;
}

const InventoryFolder* find_folder_by_path(const Client* cl, const std::string& query_raw)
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

    if (q[0] == '/') {
        return folder_at_path(cl, q);
    }

    if (!cl->current_inv_path.empty() && cl->current_inv_path != "/") {     /* relative to where we are */
        const InventoryFolder* f = folder_at_path(cl, cl->current_inv_path + "/" + q);
        if (f) return f;
    }
    const InventoryFolder* f = folder_at_path(cl, "/" + q);                   /* relative to the root */
    if (f) return f;

    std::string q_lower = lower(q);                                           /* or just a name, anywhere */
    for (auto const& pair : cl->inventory_folders) {
        if (lower(pair.second.name) == q_lower) {
            return &pair.second;
        }
    }
    return nullptr;
}
std::vector<const InventoryItem*> find_inventory_items(const Client* cl, const std::string& query_raw)
{
    std::vector<const InventoryItem*> found;
    std::string q = lower(trim(query_raw));
    if (q.empty()) return found;

    /* a path, as for folders: absolute, or else relative to where we are, or to the root */
    std::vector<std::string> paths;
    if (q[0] == '/') {
        paths.push_back(q);
    } else {
        if (!cl->current_inv_path.empty() && cl->current_inv_path != "/") paths.push_back(lower(cl->current_inv_path) + "/" + q);
        paths.push_back("/" + q);
    }
    for (size_t p = 0; p < paths.size() && found.empty(); p++) {
        for (size_t i = 0; i < cl->inventory_items.size(); i++) {
            if (lower(get_inventory_item_path(cl, cl->inventory_items[i])) == paths[p]) found.push_back(&cl->inventory_items[i]);
        }
    }
    if (!found.empty()) return found;
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        if (lower(cl->inventory_items[i].name) == q) found.push_back(&cl->inventory_items[i]);
    }
    return found;
}

const InventoryItem* find_inventory_item(const Client* cl, const std::string& query_raw)
{
    std::vector<const InventoryItem*> found = find_inventory_items(cl, query_raw);
    return found.empty() ? nullptr : found[0];
}

const InventoryFolder* find_trash_folder(const Client* cl)
{
    for (auto const& pair : cl->inventory_folders) {
        if (uuid_eq(pair.second.parent_id, cl->inventory_root_id) && lower(pair.second.name) == "trash") return &pair.second;
    }
    return nullptr;
}

bool inventory_in_trash(const Client* cl, const InventoryItem& item)
{
    const InventoryFolder* trash = find_trash_folder(cl);
    if (!trash) return false;
    Uuid cur = item.folder_id;
    for (int depth = 0; depth < 32 && !uuid_is_zero(cur); depth++) {      /* up to the root, with a loop guard */
        if (uuid_eq(cur, trash->id)) return true;
        auto it = cl->inventory_folders.find(uuid_str(cur));
        if (it == cl->inventory_folders.end()) break;
        cur = it->second.parent_id;
    }
    return false;
}

void inventory_forget_item(Client* cl, const Uuid& item_id)
{
    for (auto it = cl->inventory_items.begin(); it != cl->inventory_items.end(); ++it) {
        if (uuid_eq(it->id, item_id)) { cl->inventory_items.erase(it); return; }
    }
}

/* A sale type as grids spell it: a number, or "not", "orig", "copy", "contents" (LLSaleInfo). */
static int sale_type_of(const Val* v)
{
    if (!v) return SALE_NOT;
    if (v->t == Val::STR) {
        std::string s = lower(v->s);
        if (s.compare(0, 4, "orig") == 0) return SALE_ORIGINAL;
        if (s.compare(0, 4, "copy") == 0) return SALE_COPY;
        if (s.compare(0, 4, "cont") == 0) return SALE_CONTENTS;
        return SALE_NOT;
    }
    return (int)val_int(v, SALE_NOT);
}

/* the fields of an item that are only repeated to the sim (see InventoryItem) */
static void item_details(const Val* it, InventoryItem* out)
{
    out->desc = val_str(val_get(it, "desc"));
    out->inv_type = (int)val_int(val_get(it, "inv_type"), -1);
    out->flags = (uint32_t)val_int(val_get(it, "flags"), 0);
    out->created_at = (int32_t)val_int(val_get(it, "created_at"), 0);

    const Val* perms = val_get(it, "permissions");
    if (perms) {
        out->base_mask       = (uint32_t)val_int(val_get(perms, "base_mask"), PERM_ALL);
        out->owner_mask      = (uint32_t)val_int(val_get(perms, "owner_mask"), PERM_ALL);
        out->group_mask      = (uint32_t)val_int(val_get(perms, "group_mask"), 0);
        out->everyone_mask   = (uint32_t)val_int(val_get(perms, "everyone_mask"), 0);
        out->next_owner_mask = (uint32_t)val_int(val_get(perms, "next_owner_mask"), PERM_ALL);
        out->creator_id = val_uuid(perms, "creator_id");
        out->owner_id   = val_uuid(perms, "owner_id");
        out->group_id   = val_uuid(perms, "group_id");
    }
    const Val* sale = val_get(it, "sale_info");
    if (sale) {
        out->sale_type  = sale_type_of(val_get(sale, "sale_type"));
        out->sale_price = (int32_t)val_int(val_get(sale, "sale_price"), 0);
    }
}

/* One FetchInventoryDescendents2 reply: {folders: [{categories: [...], items: [...]}, ...]}.
 * Queues subfolders and populates inventory tree (folders and items). */
static void inventory_parse_reply(Client* cl, const Val* root, size_t* changed)
{
    const Val* folders = val_get(root, "folders");
    if (!folders || folders->t != Val::ARR) return;
    for (size_t i = 0; i < folders->vals.size(); i++) {
        const Val* f = &folders->vals[i];
        Uuid parent_folder_id = val_uuid(f, "folder_id");

        /* the reply lists the children of a folder, never the folder itself: the root would
         * otherwise be unknown, and "/" could not be listed */
        if (uuid_eq(parent_folder_id, cl->inventory_root_id) && !uuid_is_zero(parent_folder_id)
            && cl->inventory_folders.find(uuid_str(parent_folder_id)) == cl->inventory_folders.end()) {
            InventoryFolder root;
            root.id = parent_folder_id;
            root.parent_id = uuid_zero();
            root.name = "";
            cl->inventory_folders[uuid_str(parent_folder_id)] = root;
        }

        const Val* cats = val_get(f, "categories");
        for (size_t k = 0; cats && cats->t == Val::ARR && k < cats->vals.size(); k++) {
            const Val* c = &cats->vals[k];
            const Val* idv = val_first(c, {"category_id", "folder_id"});
            Uuid id;
            if (!idv || !uuid_parse(val_str(idv).c_str(), &id)) continue;
            std::string name = val_str(val_get(c, "name"));

            Uuid p_id = parent_folder_id;
            val_get_uuid(c, "parent_id", &p_id);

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
            Uuid item_id;
            if (!val_get_uuid(it, "item_id", &item_id)) continue;

            std::string name = val_str(val_get(it, "name"));
            if (name.empty()) name = "Item";
            int type = val_int(val_get(it, "type"), -1);
            int inv_type = val_int(val_get(it, "inv_type"), -1);
            Uuid asset_id = val_uuid(it, "asset_id");

            Uuid f_id = parent_folder_id;
            val_get_uuid(it, "folder_id", &f_id);

            InventoryItem inv_item;
            InventoryItem* known_item = find_by_id(cl->inventory_items, item_id);
            if (known_item) inv_item = *known_item;
            inv_item.id = item_id;
            inv_item.folder_id = f_id;
            inv_item.name = name;
            inv_item.type = type;
            inv_item.asset_id = asset_id;
            item_details(it, &inv_item);
            if (known_item) *known_item = inv_item;
            else            cl->inventory_items.push_back(inv_item);

            if (type == AT_LANDMARK || inv_type == AT_LANDMARK) {
                if (!uuid_is_zero(asset_id)) {
                    if (landmark_set(cl, name, uuid_str(asset_id), asset_id)) (*changed)++;
                }
            }
        }
    }
}
void on_inventory(Client* cl, long status, const std::string& resp)
{
    VLOG(cl, "inventory response status %ld, len %zu, resp: %s", status, resp.size(), resp.c_str());
    Val v;
    if (status != 200 || !llsd_parse(resp, &v)) {
        cl->inventory_pending.clear();                  /* give up on this crawl, /lmark fetch retries */
        if (status == 200) say_line("* landmark fetch failed (unparseable reply)");
        else               say_line("* landmark fetch failed (HTTP %ld)", status);
        return;
    }
    size_t changed = 0;
    inventory_parse_reply(cl, &v, &changed);
    if (changed > 0) {
        save_landmarks(cl);
        VLOG(cl, "loaded %zu new/updated landmarks from inventory capability (total: %zu)", changed, cl->landmarks.size());
    }
    if (!cl->inventory_pending.empty()) inventory_request_next(cl);
    else cl->inventory_done = true;
}
