/* recv.h - what the sim tells us over UDP: read a circuit and act on every message */
#pragma once

#include "session/client.h"

void client_recv(Client* cl, Circuit* c);
