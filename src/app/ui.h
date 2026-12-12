/* ui.h - the terminal UI (ncurses): a scrolling chat window above one input line */
#pragma once

#include "session/client.h"

void ui_start();                           /* take over the terminal; say_line() draws here from now on */
void ui_say(const std::string& line);      /* show a line, with a timestamp */
void ui_poll(Client* cl);                  /* wait up to 50 ms for a key and act on it */
void ui_stop();                            /* give the terminal back */
