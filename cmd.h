/* cmd.h - Slash commands, subcommands, tab-completion */
#ifndef CMD_H
#define CMD_H

#include "sl.h"

void client_command(Client* cl, const std::string& raw);
std::vector<std::string> client_complete(Client* cl, const std::string& line, size_t cursor);

#endif
