/* cmd.h - slash commands and tab completion.
 *
 * Commands have short names (/inv, /fr, /tp), and the commands that do several things take a
 * sub-command that is a conventional Unix verb (ls, rm, add, mv, ...): /inv rez, /fr add, /mark go.
 * Older spellings (/lsinv, /tpto, /friend remove, ...) still work, but are not listed or completed.
 * See docs/commands.md. */
#pragma once

#include "session/client.h"

void client_command(Client* cl, const std::string& raw);
std::vector<std::string> client_complete(Client* cl, const std::string& line, size_t cursor);
bool client_is_command(const std::string& verb);           /* "/name": a built-in command? */

/* Completes the argument of a command or sub-command.  Each candidate completes the whole of
 * arg_prefix (everything typed after the command word), however many words that is; client_complete
 * cuts them down to what replaces the word being typed. */
typedef std::vector<std::string> (*CompleteFn)(Client* cl, const std::string& arg_prefix);

/* One entry of a sub-command table (/mark add, /inv rez, /scr kill, ...).  An alias works but is
 * neither completed nor listed by /help. */
struct SubCommandDef {
    const char* name;
    void (*handler)(Client* cl, const std::string& arg);
    bool        alias;
    const char* usage;          /* its arguments as /help shows them: "ITEM [POSITION]"; NULL for an alias */
    const char* help;           /* what it does, in a line; NULL for an alias */
    CompleteFn  complete;       /* of its arguments; may be NULL */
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

/* Completion of "<sub-command> <its arguments>": the sub-commands while the first word is being
 * typed (together with what `fallback` offers, for a command that also takes something without a
 * sub-command), afterwards the completions of that sub-command's arguments with it in front.  A
 * first word that is not a sub-command goes to `fallback`, whole. */
std::vector<std::string> complete_with_subcommands(Client* cl, const SubCommandDef* table, size_t n,
                                                   const std::string& prefix, CompleteFn fallback);

/* "/inv ls [PATH]   list ..." for each sub-command (not the aliases): what /help <command> shows */
void say_subcommands(const char* command, const SubCommandDef* table, size_t n);

/* who a command line starts with: a uuid, a "quoted name", or a name seen in chat and IM (one word
 * or two); *args becomes what follows.  False, after saying why, when it names nobody. */
bool resolve_target(Client* cl, std::string* args, Uuid* out);

/* Run the sub-command named by the first word of `arg`.  Without a word `bare` runs (with the
 * empty rest), when there is one; with a word that is no sub-command, `other` runs (with the whole
 * argument), when there is one.  Failing those, the sub-commands of `command` ("/inv") are listed. */
typedef void (*CommandFn)(Client* cl, const std::string& arg);
void dispatch_subcommands(Client* cl, const char* command, const SubCommandDef* table, size_t n,
                          const std::string& arg, CommandFn bare, CommandFn other);

/* names of friends and of people seen, and their ids once something is typed */
std::vector<std::string> complete_friend(Client* cl, const std::string& prefix);
