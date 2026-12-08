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

static size_t wr_cb(char* p, size_t sz, size_t n, void* ud)
{
    std::string* s = (std::string*)ud;
    s->append(p, sz * n);
    return sz * n;
}

void friends_notify(Client* cl, Rd* r, bool online)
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

const Landmark* find_landmark(const Client* cl, const std::string& query_raw)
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

const InventoryItem* find_inventory_item(const Client* cl, const std::string& query_raw)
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

void on_inventory(Client* cl, long status, const std::string& resp)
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

