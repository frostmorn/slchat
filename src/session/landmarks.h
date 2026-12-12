/* landmarks.h - saved landmarks: by hand (/lmark add) or found in the inventory */
#pragma once

#include "session/client.h"

const Landmark* find_landmark(const Client* cl, const std::string& query_raw);
/* Add a landmark, or update the one with this name (any case).  False when nothing changed. */
bool landmark_set(Client* cl, const std::string& name, const std::string& location, const Uuid& asset);
void load_landmarks(Client* cl);
void save_landmarks(Client* cl);
