/* util.h - time and string helpers */
#pragma once

#include <stddef.h>
#include <stdio.h>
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

/* Input that arrives in pieces: add `data` to the unfinished line in *partial and move every complete
 * line (without its CR/LF) to *lines.  With nothing new, a line that has been unfinished for `idle`
 * seconds is taken as it is. */
void take_lines(const std::string& data, std::string* partial, double* partial_at, double now,
                double idle, std::vector<std::string>* lines);

std::string random_hex(size_t bytes);                     /* from /dev/urandom */

/* s as a piece of a file name: at most max of [A-Za-z0-9_-], everything else becomes '_' */
std::string file_name_part(const std::string& s, size_t max);

/* The lines of ~/.slchat/<filename> that are neither blank nor comments (#), trimmed.
 * False when the file cannot be opened. */
bool config_read_lines(const std::string& filename, std::vector<std::string>* lines);

/* ~/.slchat/<filename> (the directory is created when missing and kept owner-only; ./.slchat
 * without $HOME) */
std::string config_path(const std::string& filename);

/* ~/.slchat/<filename> emptied and opened for writing, readable by the owner only; NULL on failure */
FILE* config_open_write(const std::string& filename);
