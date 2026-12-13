/* pipes.h - the drop boxes: /tmp/slpipein_<name> turns appended lines into chat and commands,
 * /tmp/slpipeout_<name> receives everything the client says.  Meant for scripts and bots. */
#pragma once

#include "session/client.h"

#include <deque>

/* Lines from a pipe or a socket, as units to run one at a time with client_command(): a line starting
 * with / is a command on its own, the plain lines between commands become chat messages. */
void input_units(const std::vector<std::string>& lines, std::deque<std::string>* units);

void pipes_start(Client* cl);              /* create both files for this avatar and start mirroring output */
void client_check_pipe(Client* cl);        /* poll the input file; call from the main loop */
