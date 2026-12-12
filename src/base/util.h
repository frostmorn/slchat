/* util.h - time and string helpers */
#pragma once

#include <stddef.h>
#include <string>
#include <vector>

double now_s();                                           /* monotonic seconds */

std::string lower(std::string s);
std::string trim(const std::string& s);
std::string unquote(const std::string& s);
std::string clean(const std::string& s);                  /* neutralise terminal escapes in remote text */
std::string utf8_trunc(const std::string& s, size_t max); /* cut to max bytes, never inside a character */

/* Pack lines into messages of at most max bytes (max > 0; local chat takes 1023): lines are joined with
 * newlines while they fit, a line that does not fit starts the next message, and a line longer than
 * max is cut into pieces that never end inside a UTF-8 character. */
std::vector<std::string> pack_lines(const std::vector<std::string>& lines, size_t max);

/* "first rest of the line" -> word = first, rest = the remainder with leading blanks dropped */
void split_word(const std::string& s, std::string* word, std::string* rest);

/* does str start with prefix?  (exactly, or ignoring case) */
bool match_prefix(const std::string& str, const std::string& prefix);

/* The lines of ~/.slchat/<filename> that are neither blank nor comments (#), trimmed.
 * False when the file cannot be opened. */
bool config_read_lines(const std::string& filename, std::vector<std::string>* lines);

/* ~/.slchat/<filename> (the directory is created when missing; ./.slchat without $HOME) */
std::string config_path(const std::string& filename);
