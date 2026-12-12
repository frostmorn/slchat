#include "session/landmarks.h"

#include "base/util.h"

#include <stdio.h>
#include <string.h>

void save_landmarks(Client* cl)
{
    std::string path = config_path("slchat_landmarks.txt");
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return;
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        fprintf(f, "%s | %s\n", cl->landmarks[i].name.c_str(), cl->landmarks[i].location.c_str());
    }
    fclose(f);
}

void load_landmarks(Client* cl)
{
    std::vector<std::string> lines;
    if (!config_read_lines("slchat_landmarks.txt", &lines)) {
        VLOG(cl, "slchat_landmarks.txt not found");
        return;
    }
    size_t count = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        const std::string& line = lines[i];
        size_t pipe = line.find(" | ");
        if (pipe == std::string::npos) continue;
        std::string name = trim(line.substr(0, pipe));
        std::string loc = trim(line.substr(pipe + 3));
        if (!name.empty() && !loc.empty() && landmark_set(cl, name, loc, uuid_zero())) count++;
    }
    VLOG(cl, "loaded %zu landmarks from slchat_landmarks.txt (total: %zu)", count, cl->landmarks.size());
}

bool landmark_set(Client* cl, const std::string& name, const std::string& location, const Uuid& asset)
{
    std::string want = lower(name);
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        Landmark& lm = cl->landmarks[i];
        if (lower(lm.name) != want) continue;
        bool changed = lm.name != name || lm.location != location || !uuid_eq(lm.asset_id, asset);
        lm.name = name;
        lm.location = location;
        lm.asset_id = asset;
        return changed;
    }
    Landmark lm;
    lm.name = name;
    lm.location = location;
    lm.asset_id = asset;
    cl->landmarks.push_back(lm);
    return true;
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
