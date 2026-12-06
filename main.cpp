/* main.cpp - slchat: text-only Second Life client (login, local chat, IM, teleport) */
#include "sl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <poll.h>
#include <termios.h>
#include <ncurses.h>

static volatile sig_atomic_t g_sigint = 0;

static void on_sigint(int)
{
    if (g_sigint) _exit(130);                           /* second ^C: leave at once */
    g_sigint = 1;
}

static bool read_secret(const char* prompt, std::string* out)
{
    fputs(prompt, stderr);
    fflush(stderr);
    struct termios old, quiet;
    bool tty = isatty(0) && tcgetattr(0, &old) == 0;
    if (tty) { quiet = old; quiet.c_lflag &= ~(tcflag_t)ECHO; tcsetattr(0, TCSANOW, &quiet); }
    char buf[512];
    char* r = fgets(buf, sizeof buf, stdin);
    if (tty) { tcsetattr(0, TCSANOW, &old); fputc('\n', stderr); }
    if (!r) return false;
    out->assign(buf);
    while (!out->empty() && ((*out)[out->size() - 1] == '\n' || (*out)[out->size() - 1] == '\r'))
        out->erase(out->size() - 1);
    return true;
}

static void usage()
{
    fputs(
"usage: slchat \"First Last\" [options]\n"
"  --login-uri URL   login endpoint (default: main grid)\n"
"  --aditi           use the beta grid (aditi) login endpoint\n"
"  --start S         last | home | uri:Region&x&y&z      (default: last)\n"
"  --agree-tos       tell the login server you have read/accepted the current\n"
"                    Terms of Service / critical message (needed once after updates)\n"
"  --mfa-hash H      MFA hash from an earlier login, to skip the token prompt\n"
"  -v                verbose protocol log\n"
"password: taken from $SL_PASSWORD, otherwise prompted (never put it on the command line)\n",
        stderr);
}

static WINDOW* g_chat_win = NULL;
static std::string g_input_buf;
static size_t g_input_cursor = 0;
static std::vector<std::string> g_input_history;
static int g_history_index = -1;
static std::string g_saved_input;
static std::vector<std::string> g_chat_history_lines;
static int g_scroll_offset = 0;

static void redraw_chat()
{
    if (!g_chat_win) return;
    int h, w;
    getmaxyx(stdscr, h, w);
    int win_h = h - 1;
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
    int h, w;
    getmaxyx(stdscr, h, w);
    move(h - 1, 0);
    clrtoeol();
    printw("> %s", g_input_buf.c_str());
    if (g_input_cursor > g_input_buf.size()) g_input_cursor = g_input_buf.size();
    move(h - 1, 2 + (int)g_input_cursor);
    refresh();
}

static void ncurses_output(const std::string& line)
{
    g_chat_history_lines.push_back(line);
    if (g_scroll_offset > 0) {
        g_scroll_offset++;
    }
    if (g_chat_win) {
        redraw_chat();
        redraw_input();
    } else {
        printf("%s\n", line.c_str());
        fflush(stdout);
    }
}

static void do_tab_completion(Client* cl)
{
    size_t start = g_input_cursor;
    while (start > 0 && g_input_buf[start - 1] != ' ') {
        start--;
    }
    std::string prefix = g_input_buf.substr(start, g_input_cursor - start);
    if (prefix.empty()) return;

    std::vector<std::string> candidates;
    if (prefix[0] == '/') {
        static const char* cmds[] = {
            "/say", "/shout", "/whisper", "/im", "/r", "/tp", "/tpto", "/tprequest", "/tpcrowd", "/accept",
            "/home", "/who", "/nearby", "/friendlist", "/friends", "/friend", "/lmark", "/lsinv", "/ls", "/cd", "/objseek",
            "/attach", "/detach", "/where", "/quit", "/help"
        };
        for (size_t i = 0; i < sizeof(cmds)/sizeof(cmds[0]); i++) {
            if (std::string(cmds[i]).compare(0, prefix.size(), prefix) == 0) {
                candidates.push_back(cmds[i]);
            }
        }
    }
    for (size_t i = 0; i < cl->known.size(); i++) {
        std::string name = cl->known[i].name;
        if (name.compare(0, prefix.size(), prefix) == 0 ||
            lower(name).compare(0, prefix.size(), lower(prefix)) == 0) {
            candidates.push_back(name);
        }
    }
    for (size_t i = 0; i < cl->friends.size(); i++) {
        std::string name = cl->friends[i].name;
        if (name.compare(0, prefix.size(), prefix) == 0 ||
            lower(name).compare(0, prefix.size(), lower(prefix)) == 0) {
            candidates.push_back(name);
        }
    }
    for (size_t i = 0; i < cl->landmarks.size(); i++) {
        std::string name = cl->landmarks[i].name;
        if (name.compare(0, prefix.size(), prefix) == 0 ||
            lower(name).compare(0, prefix.size(), lower(prefix)) == 0) {
            candidates.push_back(name);
        }
        std::string loc = cl->landmarks[i].location;
        if (loc.compare(0, prefix.size(), prefix) == 0 ||
            lower(loc).compare(0, prefix.size(), lower(loc)) == 0) {
            candidates.push_back(loc);
        }
    }
    for (auto const& pair : cl->inventory_folders) {
        std::string fpath = get_inventory_folder_path(cl, pair.second.id);
        if (fpath.compare(0, prefix.size(), prefix) == 0 ||
            lower(fpath).compare(0, prefix.size(), lower(prefix)) == 0) {
            candidates.push_back(fpath);
        }
    }
    for (size_t i = 0; i < cl->inventory_items.size(); i++) {
        std::string name = cl->inventory_items[i].name;
        if (name.compare(0, prefix.size(), prefix) == 0 ||
            lower(name).compare(0, prefix.size(), lower(prefix)) == 0) {
            candidates.push_back(name);
        }
        std::string path = get_inventory_item_path(cl, cl->inventory_items[i]);
        if (path.compare(0, prefix.size(), prefix) == 0 ||
            lower(path).compare(0, prefix.size(), lower(prefix)) == 0) {
            candidates.push_back(path);
        }
    }

    if (candidates.empty()) return;
    std::string match = candidates[0];
    g_input_buf.replace(start, g_input_cursor - start, match);
    g_input_cursor = start + match.size();
    redraw_input();
}

int main(int argc, char** argv)
{
    std::string user, uri = "https://login.agni.lindenlab.com/cgi-bin/login.cgi";
    std::string start = "last", mfa_hash;
    bool agree = false;
    int verbose = 0;

    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if      (a == "--login-uri" && i + 1 < argc) uri = argv[++i];
        else if (a == "--aditi")     uri = "https://login.aditi.lindenlab.com/cgi-bin/login.cgi";
        else if (a == "--start" && i + 1 < argc)     start = argv[++i];
        else if (a == "--mfa-hash" && i + 1 < argc)  mfa_hash = argv[++i];
        else if (a == "--agree-tos") agree = true;
        else if (a == "-v")          verbose = 1;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a[0] != '-' && user.empty()) user = a;
        else { usage(); return 2; }
    }
    if (user.empty()) { usage(); return 2; }

    std::string password;
    const char* envpw = getenv("SL_PASSWORD");
    if (envpw) password = envpw;
    else if (!read_secret("password: ", &password)) return 2;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_sigint);
    curl_global_init(CURL_GLOBAL_DEFAULT);

    Client* cl = new Client();
    cl->verbose = verbose;

    /* ---- login, with MFA retry ---- */
    std::string token;
    for (int attempt = 0; ; attempt++) {
        std::string reason, message, new_hash;
        if (client_login(cl, uri, user, password, start, agree, token, mfa_hash,
                         &reason, &message, &new_hash)) {
            if (!new_hash.empty() && new_hash != mfa_hash)
                fprintf(stderr, "note: server issued an MFA hash; pass --mfa-hash %s to skip the token next time\n",
                        new_hash.c_str());
            if (!message.empty()) fprintf(stderr, "%s\n", message.c_str());
            break;
        }
        if (!new_hash.empty()) mfa_hash = new_hash;
        if (reason == "mfa_challenge" && attempt < 3) {
            fprintf(stderr, "%s\n", message.empty() ? "MFA token required" : message.c_str());
            if (!read_secret("MFA token: ", &token)) return 1;
            continue;
        }
        if (reason == "tos" || reason == "critical") {
            fprintf(stderr, "login refused: you must first read and accept the %s.\n%s\n"
                            "After reading it, run again with --agree-tos.\n",
                    reason == "tos" ? "Terms of Service" : "critical message", message.c_str());
            return 1;
        }
        fprintf(stderr, "login failed (%s): %s\n", reason.c_str(), message.c_str());
        return 1;
    }

    g_output_cb = ncurses_output;

    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);

    int h, w;
    getmaxyx(stdscr, h, w);
    g_chat_win = newwin(h - 1, w, 0, 0);
    scrollok(g_chat_win, TRUE);
    keypad(g_chat_win, TRUE);

    ncurses_output("logged in as " + cl->first + " " + cl->last + " (" + uuid_str(cl->agent_id) + ")");
    ncurses_output("type /help for commands, /quit to log out");

    client_connect(cl);

    /* ---- main loop: ncurses input + udp sockets, http is pumped from client_tick ---- */
    while (!cl->done) {
        if (g_sigint && !cl->logging_out) client_logout(cl);

        struct pollfd pf[2];
        int n = 0;
        if (cl->cur.open) { pf[n].fd = cl->cur.fd; pf[n].events = POLLIN; pf[n].revents = 0; n++; }
        if (cl->nxt.open) { pf[n].fd = cl->nxt.fd; pf[n].events = POLLIN; pf[n].revents = 0; n++; }

        timeout(50);
        int ch = getch();
        if (ch != ERR) {
            if (ch == '\n' || ch == '\r') {
                if (!g_input_buf.empty()) {
                    std::string line = g_input_buf;
                    g_input_history.push_back(line);
                    g_history_index = -1;
                    g_input_buf.clear();
                    g_input_cursor = 0;
                    redraw_chat();
                    redraw_input();
                    client_command(cl, line);
                }
            }
            else if (ch == KEY_BACKSPACE || ch == 127 || ch == '\b' || ch == 8) {
                if (g_input_cursor > 0 && !g_input_buf.empty()) {
                    g_input_buf.erase(g_input_cursor - 1, 1);
                    g_input_cursor--;
                    redraw_input();
                }
            }
            else if (ch == KEY_LEFT) {
                if (g_input_cursor > 0) {
                    g_input_cursor--;
                    redraw_input();
                }
            }
            else if (ch == KEY_RIGHT) {
                if (g_input_cursor < g_input_buf.size()) {
                    g_input_cursor++;
                    redraw_input();
                }
            }
            else if (ch == KEY_UP) {
                if (!g_input_history.empty()) {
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
            }
            else if (ch == KEY_DOWN) {
                if (g_history_index != -1) {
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
            }
            else if (ch == KEY_PPAGE) { // Page Up
                int h, w;
                getmaxyx(stdscr, h, w);
                int win_h = h - 1;
                g_scroll_offset += win_h;
                size_t total = g_chat_history_lines.size();
                int max_offset = (total > (size_t)win_h) ? (int)(total - win_h) : 0;
                if (g_scroll_offset > max_offset) g_scroll_offset = max_offset;
                redraw_chat();
                redraw_input();
            }
            else if (ch == KEY_NPAGE) { // Page Down
                int h, w;
                getmaxyx(stdscr, h, w);
                int win_h = h - 1;
                g_scroll_offset -= win_h;
                if (g_scroll_offset < 0) g_scroll_offset = 0;
                redraw_chat();
                redraw_input();
            }
            else if (ch == '\t' || ch == 9) {
                do_tab_completion(cl);
            }
            else if (ch >= 32 && ch < 127) {
                g_input_buf.insert(g_input_cursor, 1, (char)ch);
                g_input_cursor++;
                redraw_input();
            }
            else if (ch == KEY_RESIZE) {
                endwin();
                refresh();
                clear();
                getmaxyx(stdscr, h, w);
                if (g_chat_win) delwin(g_chat_win);
                g_chat_win = newwin(h - 1, w, 0, 0);
                scrollok(g_chat_win, TRUE);
                keypad(g_chat_win, TRUE);
                touchwin(g_chat_win);
                redraw_chat();
                redraw_input();
            }
        }

        poll(pf, (nfds_t)n, 0);
        client_recv(cl, &cl->cur);
        client_recv(cl, &cl->nxt);
        client_tick(cl);
    }

    if (g_chat_win) {
        delwin(g_chat_win);
        g_chat_win = NULL;
    }
    g_output_cb = NULL;
    endwin();

    client_shutdown(cl);
    delete cl;
    curl_global_cleanup();
    return 0;
}
