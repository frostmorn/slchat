/* core.h - Client lifecycle, init, tick, shutdown, logout, login, and helpers */
#ifndef CORE_H
#define CORE_H

#include "sl.h"

double now_s();
std::string lower(std::string s);
std::string trim(const std::string& s);
std::string clean(const std::string& s);
std::string unquote(const std::string& s);
std::string utf8_trunc(const std::string& s, size_t max);
void say_line(const char* fmt, ...);

#define VLOG(cl, ...) do { if ((cl)->verbose) { printf("[v] "); say_line(__VA_ARGS__); } } while (0)

void known_add(Client* cl, const Uuid& id, const std::string& name);
void region_avatar_update(Client* cl, const Uuid& id, const std::string& name, const float pos[3]);

bool parse_friend_entry(const Val* b, Uuid* id_out, std::string* name_out, bool* online_out, bool* online_known = nullptr);

bool client_login(Client* cl, const std::string& uri, const std::string& user,
                    const std::string& password, const std::string& start,
                    bool agree_tos, const std::string& mfa_token,
                    const std::string& mfa_hash, std::string* reason,
                    std::string* message, std::string* new_mfa_hash);
void client_connect(Client* cl);
void client_check_pipe(Client* cl);
void client_tick(Client* cl);
void client_logout(Client* cl);
void client_shutdown(Client* cl);

extern std::vector<std::string>* g_captured_lines;
extern Client* g_capturing_client;

#endif
