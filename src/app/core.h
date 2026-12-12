/* core.h - the life of a session after login: connect, tick, logout, shutdown */
#pragma once

#include "session/client.h"

void client_connect(Client* cl);           /* open the circuit, start the capabilities, the pipes and the scripts */
void client_tick(Client* cl);              /* timers, http, pipes, resends: call a few times a second */
void client_logout(Client* cl);            /* ask the sim to log us out; done is set when it does (or after 5 s) */
void client_shutdown(Client* cl);          /* release everything */
