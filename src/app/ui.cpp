#include "app/ui.h"

#include "app/cmd.h"
#include "base/output.h"

#include <ncurses.h>
#include <stdio.h>
#include <time.h>

static WINDOW* g_chat_win = NULL;
static std::string g_input_buf;
static size_t g_input_cursor = 0;
static std::vector<std::string> g_input_history;
static int g_history_index = -1;                        /* -1: not browsing the history */
static std::string g_saved_input;                       /* what was typed before browsing started */
static std::vector<std::string> g_chat_history_lines;
static int g_scroll_offset = 0;                         /* lines scrolled back from the bottom */

static int chat_height()
{
    int h, w;
    getmaxyx(stdscr, h, w);
    (void)w;
    return h - 1;                                       /* the last row is the input line */
}

static void redraw_chat()
{
    if (!g_chat_win) return;
    int win_h = chat_height();
    werase(g_chat_win);

    size_t total = g_chat_history_lines.size();
    int max_offset = (total > (size_t)win_h) ? (int)(total - win_h) : 0;
    if (g_scroll_offset < 0) g_scroll_offset = 0;
    if (g_scroll_offset > max_offset) g_scroll_offset = max_offset;

    int start_idx = (total > (size_t)win_h + g_scroll_offset) ? (int)(total - win_h - g_scroll_offset) : 0;
    int end_idx = start_idx + win_h;
    if (end_idx > (int)total) end_idx = (int)total;

    for (int i = start_idx; i < end_idx; i++) {
        wprintw(g_chat_win, "%s\n", g_chat_history_lines[i].c_str());
    }
    wrefresh(g_chat_win);
}

static void redraw_input()
{
    int input_row = chat_height();
    move(input_row, 0);
    clrtoeol();
    printw("> %s", g_input_buf.c_str());
    if (g_input_cursor > g_input_buf.size()) g_input_cursor = g_input_buf.size();
    move(input_row, 2 + (int)g_input_cursor);
    refresh();
}

static void redraw_all() { redraw_chat(); redraw_input(); }

static void make_chat_window()
{
    int h, w;
    getmaxyx(stdscr, h, w);
    g_chat_win = newwin(h - 1, w, 0, 0);
    scrollok(g_chat_win, TRUE);
    keypad(g_chat_win, TRUE);
}

/* "[HH:MM] " in local time, taken when the line is shown.  Done here and not in say_line() so that
 * the output of //commands, which is sent to local chat, does not get timestamps. */
static std::string time_prefix()
{
    time_t t = time(NULL);
    struct tm tmv;
    char buf[16];
    if (!localtime_r(&t, &tmv) || strftime(buf, sizeof buf, "[%H:%M] ", &tmv) == 0) return "";
    return buf;
}

void ui_say(const std::string& raw_line)
{
    std::string line = time_prefix() + raw_line;
    g_chat_history_lines.push_back(line);
    if (g_scroll_offset > 0) {
        g_scroll_offset++;                              /* stay where the reader is */
    }
    if (g_chat_win) {
        redraw_all();
    } else {
        printf("%s\n", line.c_str());
        fflush(stdout);
    }
}

void ui_start()
{
    g_output_cb = ui_say;                               /* lines said while starting up are printed plainly */

    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    make_chat_window();
}

void ui_stop()
{
    if (g_chat_win) {
        delwin(g_chat_win);
        g_chat_win = NULL;
    }
    g_output_cb = NULL;
    endwin();
}

/* ---- keys -------------------------------------------------------------------------------------- */

static void tab_complete(Client* cl)
{
    std::vector<std::string> candidates = client_complete(cl, g_input_buf, g_input_cursor);
    if (candidates.empty()) return;

    size_t start = g_input_cursor;                      /* the word being completed */
    while (start > 0 && g_input_buf[start - 1] != ' ') start--;
    g_input_buf.replace(start, g_input_cursor - start, candidates[0]);
    g_input_cursor = start + candidates[0].size();
    redraw_input();
}

static void submit_line(Client* cl)
{
    if (g_input_buf.empty()) return;
    std::string line = g_input_buf;
    g_input_history.push_back(line);
    g_history_index = -1;
    g_input_buf.clear();
    g_input_cursor = 0;
    redraw_all();
    client_command(cl, line);
}

static void history_older()
{
    if (g_input_history.empty()) return;
    if (g_history_index == -1) {
        g_saved_input = g_input_buf;
        g_history_index = (int)g_input_history.size() - 1;
    } else if (g_history_index > 0) {
        g_history_index--;
    }
    g_input_buf = g_input_history[g_history_index];
    g_input_cursor = g_input_buf.size();
    redraw_input();
}

static void history_newer()
{
    if (g_history_index == -1) return;
    g_history_index++;
    if (g_history_index >= (int)g_input_history.size()) {
        g_history_index = -1;
        g_input_buf = g_saved_input;
    } else {
        g_input_buf = g_input_history[g_history_index];
    }
    g_input_cursor = g_input_buf.size();
    redraw_input();
}

/* the offset is clamped by redraw_chat() */
static void scroll_page(int direction)
{
    g_scroll_offset += direction * chat_height();
    redraw_all();
}

static void handle_resize()
{
    endwin();
    refresh();
    clear();
    if (g_chat_win) delwin(g_chat_win);
    make_chat_window();
    touchwin(g_chat_win);
    redraw_all();
}

static void handle_key(Client* cl, int ch)
{
    if (ch == '\n' || ch == '\r') {
        submit_line(cl);
    } else if (ch == KEY_BACKSPACE || ch == 127 || ch == '\b' || ch == 8) {
        if (g_input_cursor > 0 && !g_input_buf.empty()) {
            g_input_buf.erase(g_input_cursor - 1, 1);
            g_input_cursor--;
            redraw_input();
        }
    } else if (ch == KEY_LEFT) {
        if (g_input_cursor > 0) { g_input_cursor--; redraw_input(); }
    } else if (ch == KEY_RIGHT) {
        if (g_input_cursor < g_input_buf.size()) { g_input_cursor++; redraw_input(); }
    } else if (ch == KEY_UP) {
        history_older();
    } else if (ch == KEY_DOWN) {
        history_newer();
    } else if (ch == KEY_PPAGE) {
        scroll_page(+1);
    } else if (ch == KEY_NPAGE) {
        scroll_page(-1);
    } else if (ch == '\t' || ch == 9) {
        tab_complete(cl);
    } else if (ch >= 32 && ch < 127) {
        g_input_buf.insert(g_input_cursor, 1, (char)ch);
        g_input_cursor++;
        redraw_input();
    } else if (ch == KEY_RESIZE) {
        handle_resize();
    }
}

void ui_poll(Client* cl)
{
    timeout(50);                                        /* getch() waits at most 50 ms: the main loop's tick */
    int ch = getch();
    if (ch != ERR) handle_key(cl, ch);
}
