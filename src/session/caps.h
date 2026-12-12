/* caps.h - what the sim offers over http: the seed capability and the capabilities it lists
 * (event queue, friends, display names), and the handling of event queue events */
#pragma once

#include "session/client.h"

void seed_fetch(Client* cl, const std::string& url);       /* the first step: ask for the capabilities */
void friends_fetch(Client* cl, const std::string& url);
void check_and_fetch_names(Client* cl);                    /* look up region avatars whose name we do not know */
void eq_poll(Client* cl);                                  /* (re)start the long poll */
