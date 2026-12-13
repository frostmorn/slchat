/* caps.h - what the sim offers over http: the seed capability and the capabilities it lists
 * (event queue, friends, display names), and the handling of event queue events */
#pragma once

#include "session/client.h"

void seed_fetch(Client* cl, const std::string& url);       /* the first step: ask for the capabilities */
void friends_fetch(Client* cl, const std::string& url);
void check_and_fetch_names(Client* cl);                    /* look up region avatars whose name we do not know */
void eq_poll(Client* cl);                                  /* (re)start the long poll */

#ifdef SL_ENABLE_IPC
/* POST an LLSD body to one of cl->voice_caps.  The answer arrives as a "cap_result" event carrying
 * `token`.  False, with the reason in *error, when the request could not be made. */
bool cap_call(Client* cl, const std::string& cap, const std::string& llsd_body, uint32_t token,
              std::string* error);
void cap_cancel_all(Client* cl);
#endif
