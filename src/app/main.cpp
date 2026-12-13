/* main.cpp - slchat: text-only Second Life client (login, local chat, IM, teleport) */
#include "app/core.h"
#include "app/ui.h"
#include "base/uuid.h"
#include "session/login.h"
#include "session/recv.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

static volatile sig_atomic_t g_sigint = 0;

static void on_sigint(int)
{
    if (g_sigint) _exit(130);                           /* second ^C: leave at once */
    g_sigint = 1;
}

#ifdef SL_ENABLE_IPC
static void on_term(int) { g_sigint = 1; }
#endif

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

struct Options {
    std::string user;
    std::string uri;
    std::string start;
    std::string mfa_hash;
    bool        agree;
    int         verbose;
    Options() : uri("https://login.agni.lindenlab.com/cgi-bin/login.cgi"), start("last"), agree(false), verbose(0) {}
};

/* -1: carry on, otherwise the exit status */
static int parse_args(int argc, char** argv, Options* o)
{
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if      (a == "--login-uri" && i + 1 < argc) o->uri = argv[++i];
        else if (a == "--aditi")     o->uri = "https://login.aditi.lindenlab.com/cgi-bin/login.cgi";
        else if (a == "--start" && i + 1 < argc)     o->start = argv[++i];
        else if (a == "--mfa-hash" && i + 1 < argc)  o->mfa_hash = argv[++i];
        else if (a == "--agree-tos") o->agree = true;
        else if (a == "-v")          o->verbose = 1;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a[0] != '-' && o->user.empty()) o->user = a;
        else { usage(); return 2; }
    }
    if (o->user.empty()) { usage(); return 2; }
    return -1;
}

/* log in, asking for an MFA token when the server wants one; 0 on success, else the exit status */
static int do_login(Client* cl, Options* o, const std::string& password)
{
    std::string token;
    for (int attempt = 0; ; attempt++) {
        std::string reason, message, new_hash;
        if (client_login(cl, o->uri, o->user, password, o->start, o->agree, token, o->mfa_hash,
                         &reason, &message, &new_hash)) {
            if (!new_hash.empty() && new_hash != o->mfa_hash)
                fprintf(stderr, "note: server issued an MFA hash; pass --mfa-hash %s to skip the token next time\n",
                        new_hash.c_str());
            if (!message.empty()) fprintf(stderr, "%s\n", message.c_str());
            return 0;
        }
        if (!new_hash.empty()) o->mfa_hash = new_hash;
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
}

int main(int argc, char** argv)
{
    Options opt;
    int rc = parse_args(argc, argv, &opt);
    if (rc >= 0) return rc;

    std::string password;
    const char* envpw = getenv("SL_PASSWORD");
    if (envpw) password = envpw;
    else if (!read_secret("password: ", &password)) return 2;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_sigint);
#ifdef SL_ENABLE_IPC
    /* log out and unlink our sockets and pipes on these too (unless nohup already ignores one) */
    if (signal(SIGTERM, on_term) == SIG_IGN) signal(SIGTERM, SIG_IGN);
    if (signal(SIGHUP, on_term) == SIG_IGN) signal(SIGHUP, SIG_IGN);
#endif
    curl_global_init(CURL_GLOBAL_DEFAULT);

    Client* cl = new Client();
    cl->verbose = opt.verbose;

    rc = do_login(cl, &opt, password);
    if (rc != 0) return rc;

    ui_start();
    ui_say("logged in as " + cl->first + " " + cl->last + " (" + uuid_str(cl->agent_id) + ")");
    ui_say("type /help for commands, /quit to log out");

    client_connect(cl);

    /* ---- main loop: keyboard, udp sockets and timers; http is pumped from client_tick ---- */
    while (!cl->done) {
        if (g_sigint && !cl->logging_out) client_logout(cl);
        ui_poll(cl);
        client_recv(cl, &cl->cur);
        client_recv(cl, &cl->nxt);
        client_tick(cl);
    }

    ui_stop();
    client_shutdown(cl);
    delete cl;
    curl_global_cleanup();
    return 0;
}
