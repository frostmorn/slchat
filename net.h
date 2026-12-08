/* net.h - UDP packets, circuits, HTTP pumps, event queue, chat/im handlers */
#ifndef NET_H
#define NET_H

#include "sl.h"

bool circuit_init(Circuit* c, const struct sockaddr_in* peer);
void circuit_close(Circuit* c);
void send_msg(Circuit* c, uint32_t key, const Buf& body, bool reliable);
void flush_acks(Circuit* c);
void resend_due(Client* cl, Circuit* c, double t);
void agent_block(Client* cl, Buf& b);
void send_agent_update(Client* cl, Circuit* c);
void send_handshake(Client* cl, Circuit* c);
void seed_fetch(Client* cl, const std::string& url);
void friends_fetch(Client* cl, const std::string& url);
void parcel_say(Client* cl, const std::vector<std::string>& lines);
void eq_poll(Client* cl);
void tp_reset(Client* cl);
void friends_notify(Client* cl, Rd* r, bool online);

void http_start(Client* cl, HttpReq* r, int kind, const std::string& url, const std::string& body, long timeout, bool is_get = false);
void http_cancel(Client* cl, HttpReq* r);
void check_and_fetch_names(Client* cl);

void client_recv(Client* cl, Circuit* c);
void http_pump(Client* cl);
void send_chat(Client* cl, const std::string& text, int type);
void send_im(Client* cl, const Uuid& to, const std::string& text);
int32_t send_parcel_request(Client* cl);
void start_teleport(Client* cl, const std::string& region, const float pos[3]);
void start_landmark_teleport(Client* cl, const Uuid& asset_id, const std::string& name);

#endif
