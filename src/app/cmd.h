/* cmd.h - slash commands and tab completion */
#pragma once

#include "session/client.h"

void client_command(Client* cl, const std::string& raw);
std::vector<std::string> client_complete(Client* cl, const std::string& line, size_t cursor);
bool client_is_command(const std::string& verb);           /* "/name": a built-in command? */

/* One entry of a sub-command table (/lmark add, /script kill, ...).  An alias works but is not
 * offered by completion. */
struct SubCommandDef {
    const char* name;
    void (*handler)(Client* cl, const std::string& arg);
    bool alias;
};

/* Run the sub-command named by the first word of `arg` (any case) with the rest of the line.
 * Returns false when there is no such sub-command, with *word the first word as typed (empty when
 * there was none) and *rest what follows it, so the caller can choose its default. */
bool run_subcommand(Client* cl, const SubCommandDef* table, size_t n, const std::string& arg,
                    std::string* word, std::string* rest);
template <size_t N>
bool run_subcommand(Client* cl, const SubCommandDef (&table)[N], const std::string& arg,
                    std::string* word, std::string* rest)
{
    return run_subcommand(cl, table, N, arg, word, rest);
}

/* the sub-commands (not their aliases) that start with prefix */
std::vector<std::string> complete_subcommands(const SubCommandDef* table, size_t n, const std::string& prefix);
template <size_t N>
std::vector<std::string> complete_subcommands(const SubCommandDef (&table)[N], const std::string& prefix)
{
    return complete_subcommands(table, N, prefix);
}
