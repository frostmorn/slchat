/* aliases.h - /alias: your own command shortcuts, kept in ~/.slchat/slchat_aliases.txt */
#pragma once

#include "session/client.h"

void aliases_load(Client* cl);
/* If `verb` ("/name", lower case) is an alias, *line becomes its expansion followed by `arg`. */
bool alias_expand(const Client* cl, const std::string& verb, const std::string& arg, std::string* line);

void cmd_alias(Client* cl, const std::string& arg);        /* list, show or define */
void cmd_unalias(Client* cl, const std::string& arg);
std::vector<std::string> complete_alias(Client* cl, const std::string& prefix);
