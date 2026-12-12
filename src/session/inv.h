/* inv.h - the inventory: crawling it over http, and finding folders and items by path */
#pragma once

#include "session/client.h"

void inventory_fetch(Client* cl, const std::string& url);              /* start the crawl at the root */
void on_inventory(Client* cl, long status, const std::string& resp);   /* one FetchInventoryDescendents2 reply */

std::string get_inventory_folder_path(const Client* cl, const Uuid& folder_id);
std::string get_inventory_item_path(const Client* cl, const InventoryItem& item);
const InventoryFolder* find_folder_by_path(const Client* cl, const std::string& query_raw);
const InventoryItem*   find_inventory_item(const Client* cl, const std::string& query_raw);
