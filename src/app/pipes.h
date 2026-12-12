/* pipes.h - the drop boxes: /tmp/slpipein_<name> turns appended lines into chat and commands,
 * /tmp/slpipeout_<name> receives everything the client says.  Meant for scripts and bots. */
#pragma once

#include "session/client.h"

void pipes_start(Client* cl);              /* create both files for this avatar and start mirroring output */
void client_check_pipe(Client* cl);        /* poll the input file; call from the main loop */
