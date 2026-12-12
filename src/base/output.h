/* output.h - everything the client says goes through say_line() */
#pragma once

#include <string>
#include <vector>

void say_line(const char* fmt, ...);              /* printf-style; one line, which may itself contain newlines */
void vlog(const char* fmt, ...);                  /* a line of the verbose protocol log: "[v] " + say_line */

/* Where a line goes, in this order:
 *   1. g_output_tee      if set: every line, whatever happens next (the slpipeout file)
 *   2. g_captured_lines  if set: collected there and shown nowhere else (//command)
 *   3. g_output_cb       if set: the terminal UI; otherwise stdout */
extern void (*g_output_tee)(const std::string& line);
extern std::vector<std::string>* g_captured_lines;
extern void (*g_output_cb)(const std::string& line);
