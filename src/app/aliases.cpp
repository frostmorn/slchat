#include "app/aliases.h"

#include "app/cmd.h"
#include "base/output.h"
#include "base/util.h"

/* aliases are kept without the slash, in lower case, as command verbs are compared */
static std::string alias_key(const std::string& name)
{
    return lower(!name.empty() && name[0] == '/' ? name.substr(1) : name);
}

static bool alias_name_ok(const std::string& key)
{
    return !key.empty() && key.size() <= 64 && key[0] != '#' && key.find('/') == std::string::npos;
}

static void aliases_save(Client* cl)
{
    FILE* f = config_open_write("slchat_aliases.txt");
    if (!f) { say_line("* cannot save aliases"); return; }
    for (std::map<std::string, std::string>::const_iterator it = cl->aliases.begin(); it != cl->aliases.end(); ++it)
        fprintf(f, "%s %s\n", it->first.c_str(), it->second.c_str());
    fclose(f);
}

void aliases_load(Client* cl)
{
    std::vector<std::string> lines;
    if (!config_read_lines("slchat_aliases.txt", &lines)) return;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string name, expansion;
        split_word(lines[i], &name, &expansion);
        std::string key = alias_key(name);
        if (alias_name_ok(key) && !expansion.empty()) cl->aliases[key] = expansion;
    }
}

bool alias_expand(const Client* cl, const std::string& verb, const std::string& arg, std::string* line)
{
    if (verb.size() < 2 || verb[0] != '/') return false;
    std::map<std::string, std::string>::const_iterator it = cl->aliases.find(verb.substr(1));
    if (it == cl->aliases.end()) return false;
    *line = it->second + (arg.empty() ? "" : " " + arg);
    return true;
}

void cmd_alias(Client* cl, const std::string& arg)
{
    std::string name, expansion;
    split_word(arg, &name, &expansion);
    std::string key = alias_key(name);
    if (name.empty()) {
        if (cl->aliases.empty()) say_line("* no aliases (use /alias <name> <expansion>)");
        else say_line("* aliases (%zu):", cl->aliases.size());
        for (std::map<std::string, std::string>::const_iterator it = cl->aliases.begin(); it != cl->aliases.end(); ++it)
            say_line("  /%s -> %s", it->first.c_str(), it->second.c_str());
        return;
    }
    if (expansion.empty()) {
        std::map<std::string, std::string>::const_iterator it = cl->aliases.find(key);
        if (it == cl->aliases.end()) say_line("* no alias /%s", clean(key).c_str());
        else say_line("  /%s -> %s", key.c_str(), it->second.c_str());
        return;
    }
    if (!alias_name_ok(key)) { say_line("* invalid alias name: %s", clean(name).c_str()); return; }
    if (client_is_command("/" + key)) { say_line("* /%s is a built-in command", key.c_str()); return; }
    cl->aliases[key] = expansion;
    aliases_save(cl);
    say_line("* alias /%s -> %s", key.c_str(), expansion.c_str());
}

void cmd_unalias(Client* cl, const std::string& arg)
{
    std::string key = alias_key(trim(arg));
    if (key.empty()) { say_line("* usage: /unalias <name>"); return; }
    if (!cl->aliases.erase(key)) { say_line("* no alias /%s", clean(key).c_str()); return; }
    aliases_save(cl);
    say_line("* removed alias /%s", key.c_str());
}

std::vector<std::string> complete_alias(Client* cl, const std::string& prefix)
{
    std::vector<std::string> candidates;
    for (std::map<std::string, std::string>::const_iterator it = cl->aliases.begin(); it != cl->aliases.end(); ++it)
        if (match_prefix(it->first, prefix)) candidates.push_back(it->first);
    return candidates;
}
