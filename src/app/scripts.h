/* scripts.h - /script: executables in ~/.slchat/scripts run as background jobs */
#pragma once

#include "session/client.h"

void client_scan_scripts(Client* cl);      /* list ~/.slchat/scripts (creating it when missing) */
void client_reap_scripts(Client* cl);      /* forget scripts that have finished */
void client_kill_scripts(Client* cl);      /* SIGTERM all running scripts (on exit) */

void cmd_script(Client* cl, const std::string& arg);
std::vector<std::string> complete_script(Client* cl, const std::string& prefix);
