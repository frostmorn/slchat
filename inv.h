/* inv.h - Inventory crawling, landmarks, folder/item path resolution */
#ifndef INV_H
#define INV_H

#include "sl.h"

std::string get_inventory_folder_path(const Client* cl, const Uuid& folder_id);
std::string get_inventory_item_path(const Client* cl, const InventoryItem& item);
void inventory_fetch(Client* cl, const std::string& url);
void on_inventory(Client* cl, long status, const std::string& resp);

const InventoryFolder* find_folder_by_path(const Client* cl, const std::string& query_raw);
const Landmark* find_landmark(const Client* cl, const std::string& query_raw);
const InventoryItem* find_inventory_item(const Client* cl, const std::string& query_raw);

void load_friends(Client* cl);
void save_friends(Client* cl);
void load_landmarks(Client* cl);
void save_landmarks(Client* cl);

#endif
