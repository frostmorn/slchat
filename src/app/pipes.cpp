#include "app/pipes.h"

#include "app/cmd.h"
#include "base/output.h"
#include "base/util.h"
#include "session/send.h"

#include <algorithm>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static Client* g_pipe_client = NULL;       /* whose slpipeout the output tee writes to */

/* the output tee: append everything said to slpipeout */
static void pipe_out_write(const std::string& text)
{
    Client* cl = g_pipe_client;
    if (!cl || cl->pipe_out_path.empty()) return;
    /* O_NOFOLLOW + 0600: never write through a symlink, never create a world-readable copy of our chat */
    int fd = open(cl->pipe_out_path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE* f = fdopen(fd, "ab");
    if (!f) { close(fd); return; }

    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string part;
        if (nl == std::string::npos) {
            part = text.substr(pos);
            pos = text.size();
        } else {
            part = text.substr(pos, nl - pos);
            pos = nl + 1;
        }
        if (!part.empty() && part[part.size() - 1] == '\r') {
            part.resize(part.size() - 1);
        }

        while (part.size() > 1024) {
            std::string sub = part.substr(0, 1024);
            part = part.substr(1024);
            fwrite(sub.data(), 1, sub.size(), f);
            fwrite("\n", 1, 1, f);
        }

        if (!part.empty()) {
            fwrite(part.data(), 1, part.size(), f);
            fwrite("\n", 1, 1, f);
        } else if (nl != std::string::npos) {
            fwrite("\n", 1, 1, f);
        }
    }
    fflush(f);
    fclose(f);
}

void pipes_start(Client* cl)
{

    std::string av = cl->first + "_" + cl->last;
    for (size_t i = 0; i < av.size(); i++) {
        if (av[i] == ' ' || av[i] == '.') av[i] = '_';
    }
    g_pipe_client = cl;
    g_output_tee = pipe_out_write;

    cl->pipe_path = "/tmp/slpipein_" + av;
    /* fresh and empty (old lines are not replayed); 0600 + O_NOFOLLOW so nobody else can speak
     * through our avatar or point the path at one of our files */
    int pfd = open(cl->pipe_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    int perr = errno;
    cl->pipe_leftover.clear();
    cl->pipe_leftover_at = 0;
    cl->pipe_warned = false;
    if (pfd >= 0) {
        close(pfd);
        say_line("* pipe input monitor active: %s", cl->pipe_path.c_str());
    } else {
        say_line("* pipe input disabled, cannot create %s: %s", cl->pipe_path.c_str(), strerror(perr));
        cl->pipe_path.clear();
    }

    /* slpipeout: everything shown (see say_line) is appended here.  Same precautions as the input
     * file, and 0600 matters even more: this file carries IMs */
    cl->pipe_out_path = "/tmp/slpipeout_" + av;
    int ofd = open(cl->pipe_out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    int oerr = errno;
    if (ofd >= 0) {
        close(ofd);
        say_line("* pipe output monitor active: %s", cl->pipe_out_path.c_str());
    } else {
        say_line("* pipe output disabled, cannot create %s: %s", cl->pipe_out_path.c_str(), strerror(oerr));
        cl->pipe_out_path.clear();
    }
}

/* send_chat() keeps at most this many bytes of a chat message and drops the rest, so the pipe must
 * never hand it more: pieces are cut here, and a piece never ends inside a UTF-8 character. */
/* Say a run of plain pipe lines: handled like typed input, one message at a time. */
static void pipe_say(Client* cl, std::vector<std::string>* plain)
{
    std::vector<std::string> messages = pack_lines(*plain, CHAT_MAX_BYTES);
    plain->clear();
    for (size_t i = 0; i < messages.size(); i++) {
        std::string text = trim(messages[i]);
        if (!text.empty()) client_command(cl, text);
    }
}

/* Lines taken from the pipe file, handled like typed input.  A line starting with / is a command and
 * runs on its own (whole: cutting it would turn its tail into chat).  The plain lines between
 * commands become chat, several lines to a message while they fit (see pack_lines). */
static void pipe_dispatch(Client* cl, const std::vector<std::string>& lines)
{
    std::vector<std::string> plain;
    for (size_t i = 0; i < lines.size(); i++) {
        if (lines[i].empty() || lines[i][0] != '/') {
            plain.push_back(lines[i]);
            continue;
        }
        pipe_say(cl, &plain);
        std::string command = trim(lines[i]);
        if (!command.empty()) client_command(cl, command);
    }
    pipe_say(cl, &plain);
}

/* How long a line without a newline may sit in the pipe before it is sent anyway.  A writer that
 * produces a line in pieces (a bot streaming text, printf, echo -n) is not cut in the middle. */
static const double PIPE_IDLE_FLUSH = 0.5;

/* slpipein: lines written to /tmp/slpipein_<First>_<Last> are handled as if they were typed.
 *
 * The file is a drop box: everything in it is consumed and the file is emptied again.  Following
 * it by offset (like tail -f) cannot tell "appended" apart from "overwritten with something at
 * least as long" (echo msg > file), from an identical rewrite, or from rm + recreate when the
 * inode gets reused, so such messages were lost or cut in the middle. */
void client_check_pipe(Client* cl)
{
    if (cl->pipe_path.empty()) return;

    std::string data;
    struct stat st;
    if (stat(cl->pipe_path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        int fd = open(cl->pipe_path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            if (!cl->pipe_warned) {
                cl->pipe_warned = true;
                say_line("* cannot use %s: %s", cl->pipe_path.c_str(), strerror(errno));
            }
            return;
        }
        const size_t cap = 1u << 20;                    /* a runaway writer must not stall the UI */
        char buf[4096];
        for (;;) {
            ssize_t n;
            while ((n = read(fd, buf, sizeof buf)) > 0 && data.size() < cap) data.append(buf, (size_t)n);
            struct stat st2;
            /* more may have been appended while we read: go round again until the size is stable */
            if (n < 0 || data.size() >= cap || fstat(fd, &st2) != 0 || (size_t)st2.st_size <= data.size()) break;
        }
        /* empty it before acting on the data, so a failure here cannot make us repeat the lines */
        if (ftruncate(fd, 0) != 0) {
            if (!cl->pipe_warned) {
                cl->pipe_warned = true;
                say_line("* cannot empty %s: %s", cl->pipe_path.c_str(), strerror(errno));
            }
            close(fd);
            return;
        }
        close(fd);
        /* a writer that kept its own file offset across our truncate leaves a hole of NULs */
        data.erase(std::remove(data.begin(), data.end(), '\0'), data.end());
    }

    double now = now_s();
    std::vector<std::string> lines;
    if (!data.empty()) {
        std::string chunk = cl->pipe_leftover + data;
        cl->pipe_leftover.clear();
        size_t pos = 0;
        for (;;) {
            size_t nl = chunk.find('\n', pos);
            if (nl == std::string::npos) { cl->pipe_leftover = chunk.substr(pos); break; }
            std::string line = chunk.substr(pos, nl - pos);
            if (!line.empty() && line[line.size() - 1] == '\r') line.resize(line.size() - 1);
            lines.push_back(line);
            pos = nl + 1;
        }
        cl->pipe_leftover_at = now;
    } else if (!cl->pipe_leftover.empty() && now - cl->pipe_leftover_at >= PIPE_IDLE_FLUSH) {
        std::string line = cl->pipe_leftover;
        cl->pipe_leftover.clear();
        if (!line.empty() && line[line.size() - 1] == '\r') line.resize(line.size() - 1);
        lines.push_back(line);
    }
    if (!lines.empty()) pipe_dispatch(cl, lines);
}
