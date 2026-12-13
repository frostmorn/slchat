/* events.h - what happens in the session, as structured data.  Whoever wants it (the companion
 * channels of app/ipc) sets Client::on_event; without SL_ENABLE_IPC these all do nothing. */
#pragma once

#include "session/client.h"

#ifdef SL_ENABLE_IPC
/* "chat": source_type is 0 system, 1 agent, 2 object; chat_type is CHAT_* */
void event_chat(Client* cl, const Uuid& from_id, const std::string& from, int source_type,
                int chat_type, const std::string& text);
/* "im": kind is "message", "teleport_offer", "teleport_request", "object", ... */
void event_im(Client* cl, const char* kind, const Uuid& from_id, const std::string& from,
              const std::string& text);
void event_friend(Client* cl, const Uuid& id, const std::string& name, bool online);
#else
inline void event_chat(Client*, const Uuid&, const std::string&, int, int, const std::string&) {}
inline void event_im(Client*, const char*, const Uuid&, const std::string&, const std::string&) {}
inline void event_friend(Client*, const Uuid&, const std::string&, bool) {}
#endif
