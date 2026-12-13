#include "session/events.h"
#ifdef SL_ENABLE_IPC

#include "base/llsd.h"
#include "proto/protocol.h"

static Val event_from(const char* type, const Uuid& from_id, const std::string& from)
{
    Val e = val_map();
    val_put(&e, "type", val_of_str(type));
    val_put(&e, "from_id", val_of_str(uuid_str(from_id)));
    val_put(&e, "from", val_of_str(from));
    return e;
}

void event_chat(Client* cl, const Uuid& from_id, const std::string& from, int source_type,
                int chat_type, const std::string& text)
{
    if (!cl->on_event) return;
    Val e = event_from("chat", from_id, from);
    val_put(&e, "source", val_of_str(source_type == 1 ? "agent" : source_type == 2 ? "object" : "system"));
    val_put(&e, "volume", val_of_str(chat_type == CHAT_WHISPER ? "whisper" :
                                     chat_type == CHAT_SHOUT ? "shout" : "normal"));
    val_put(&e, "text", val_of_str(text));
    cl->on_event(cl, e);
}

void event_im(Client* cl, const char* kind, const Uuid& from_id, const std::string& from,
              const std::string& text)
{
    if (!cl->on_event) return;
    Val e = event_from("im", from_id, from);
    val_put(&e, "kind", val_of_str(kind));
    val_put(&e, "text", val_of_str(text));
    cl->on_event(cl, e);
}

void event_friend(Client* cl, const Uuid& id, const std::string& name, bool online)
{
    if (!cl->on_event) return;
    Val e = val_map();
    val_put(&e, "type", val_of_str("friend"));
    val_put(&e, "id", val_of_str(uuid_str(id)));
    val_put(&e, "name", val_of_str(name));
    val_put(&e, "online", val_of_bool(online));
    cl->on_event(cl, e);
}

#endif
