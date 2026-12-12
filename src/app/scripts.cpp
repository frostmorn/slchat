#include "app/scripts.h"

#include "app/cmd.h"
#include "base/output.h"
#include "base/util.h"

#include <algorithm>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

/* a runaway writer on slpipein must not be able to fork without end */
static const size_t MAX_RUNNING_SCRIPTS = 32;

/* ~/.slchat/scripts; empty without $HOME (no relative fallback: this is where we run code from) */
static std::string scripts_dir()
{
    const char* home = getenv("HOME");
    if (!home || !*home) return "";
    return std::string(home) + "/.slchat/scripts";
}

void client_scan_scripts(Client* cl)
{
    cl->available_scripts.clear();
    std::string dir_path = scripts_dir();
    if (dir_path.empty()) return;

    struct stat st;
    if (stat(dir_path.c_str(), &st) != 0) {
        /* mkdir is not recursive and ~/.slchat does not exist before the first save */
        mkdir(dir_path.substr(0, dir_path.rfind('/')).c_str(), 0755);
        mkdir(dir_path.c_str(), 0700);
        return;
    }

    DIR* d = opendir(dir_path.c_str());
    if (!d) return;

    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        std::string name(ent->d_name);
        if (name == "." || name == "..") continue;
        std::string full_path = dir_path + "/" + name;
        if (stat(full_path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            if (access(full_path.c_str(), X_OK) == 0) {
                cl->available_scripts.push_back(name);
            }
        }
    }
    closedir(d);
    std::sort(cl->available_scripts.begin(), cl->available_scripts.end());
}

/* a script is a plain file name inside the scripts directory, never a path out of it */
static bool script_name_ok(const std::string& n)
{
    return !n.empty() && n != "." && n != ".." && n.find('/') == std::string::npos;
}

/* Starts ~/.slchat/scripts/<name> as a background job.
 *
 * The job gets: no stdin, stdout and stderr discarded (they would otherwise be drawn over the
 * ncurses screen; scripts talk to us through $SL_PIPE_IN / $SL_PIPE_OUT), default signal
 * handling, and a session/process group of its own so that /script kill reaches whatever the
 * script itself started.  posix_spawn rather than fork: everything is prepared here, and an
 * exec that fails (no shebang, ...) is reported instead of being a silent exit(127). */
static void script_launch(Client* cl, const std::string& name, const std::string& args)
{
    std::string dir = scripts_dir();
    if (dir.empty()) {
        say_line("* error: HOME environment variable not set");
        return;
    }
    if (!script_name_ok(name)) {
        say_line("* invalid script name: %s", name.c_str());
        return;
    }
    std::string path = dir + "/" + name;
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || access(path.c_str(), X_OK) != 0) {
        say_line("* script not found or not executable: %s", name.c_str());
        return;
    }
    if (cl->running_scripts.size() >= MAX_RUNNING_SCRIPTS) {
        say_line("* too many scripts running (%zu), see /script list", cl->running_scripts.size());
        return;
    }

    /* argv: whitespace separated words, no quoting */
    std::vector<std::string> av;
    av.push_back(path);
    for (std::string rest = args; !rest.empty(); ) {
        std::string w, next;
        split_word(rest, &w, &next);
        if (!w.empty()) av.push_back(w);
        rest = next;
    }
    std::vector<char*> argv;
    for (size_t i = 0; i < av.size(); i++) argv.push_back((char*)av[i].c_str());
    argv.push_back(nullptr);

    /* environment: ours, plus what a script needs to know about the session */
    char loc[256];
    snprintf(loc, sizeof loc, "%s %.1f %.1f %.1f", cl->cur.sim_name.c_str(), cl->pos[0], cl->pos[1], cl->pos[2]);
    std::vector<std::string> own;
    own.push_back("SL_NAME=" + cl->first + (cl->last.empty() ? "" : " " + cl->last));
    own.push_back("SL_AGENT_ID=" + uuid_str(cl->agent_id));
    own.push_back("SL_SESSION_ID=" + uuid_str(cl->session_id));
    own.push_back("SL_SIM=" + cl->cur.sim_name);
    own.push_back("SL_LOCATION=" + std::string(loc));
    own.push_back("SL_PIPE_IN=" + cl->pipe_path);       /* the real paths: see client_connect, they are */
    own.push_back("SL_PIPE_OUT=" + cl->pipe_out_path);  /* not simply First_Last                        */
    std::vector<char*> envp;
    for (char** e = environ; e && *e; e++) {
        bool skip = strncmp(*e, "SL_PASSWORD=", 12) == 0;   /* the account password is not for scripts */
        for (size_t i = 0; i < own.size() && !skip; i++)
            skip = strncmp(*e, own[i].c_str(), own[i].find('=') + 1) == 0;
        if (!skip) envp.push_back(*e);
    }
    for (size_t i = 0; i < own.size(); i++) envp.push_back((char*)own[i].c_str());
    envp.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);

    /* we ignore SIGPIPE and handle SIGINT; an ignored signal stays ignored across exec */
    sigset_t no_sigs, dfl_sigs;
    sigemptyset(&no_sigs);
    sigemptyset(&dfl_sigs);
    sigaddset(&dfl_sigs, SIGPIPE);
    sigaddset(&dfl_sigs, SIGINT);
    sigaddset(&dfl_sigs, SIGCHLD);
    int flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#ifdef POSIX_SPAWN_SETSID
    flags |= POSIX_SPAWN_SETSID;        /* new session: also no controlling terminal; pgid == pid */
#else
    flags |= POSIX_SPAWN_SETPGROUP;     /* pgroup 0: a new group led by the child */
#endif
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigmask(&attr, &no_sigs);
    posix_spawnattr_setsigdefault(&attr, &dfl_sigs);
    posix_spawnattr_setflags(&attr, (short)flags);

    pid_t pid = 0;
    int rc = posix_spawn(&pid, path.c_str(), &fa, &attr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        say_line("* failed to start script %s: %s", name.c_str(), strerror(rc));
        return;
    }

    char hms[16];
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(hms, sizeof hms, "%H:%M:%S", &tmv);

    RunningScript rs;
    rs.pid = pid;
    rs.name = name;
    rs.args = args;
    rs.launch_time = hms;
    cl->running_scripts.push_back(rs);
    say_line("* started %s [pid %d]", name.c_str(), (int)pid);
}

/* Forgets the scripts that have finished.  Called every tick, and before anything that looks at
 * a pid: a finished script is only gone once we have waited for it, and until then its pid cannot
 * be reused by another process, which is what makes /script kill safe. */
void client_reap_scripts(Client* cl)
{
    for (size_t i = 0; i < cl->running_scripts.size(); ) {
        RunningScript rs = cl->running_scripts[i];
        int status = 0;
        pid_t r = waitpid(rs.pid, &status, WNOHANG);
        if (r == 0) { i++; continue; }              /* still running */
        if (r == rs.pid) {
            if (WIFEXITED(status))
                say_line("* script %s [%d] exited (%d)", rs.name.c_str(), (int)rs.pid, WEXITSTATUS(status));
            else if (WIFSIGNALED(status))
                say_line("* script %s [%d] killed by signal %d (%s)", rs.name.c_str(), (int)rs.pid,
                         WTERMSIG(status), strsignal(WTERMSIG(status)));
        }
        /* r < 0: not our child any more; either way it is not running as far as we can tell */
        cl->running_scripts.erase(cl->running_scripts.begin() + i);
    }
}

/* on exit: the scripts are jobs of this session, they do not outlive it */
void client_kill_scripts(Client* cl)
{
    for (size_t i = 0; i < cl->running_scripts.size(); i++)
        kill(-cl->running_scripts[i].pid, SIGTERM);
    cl->running_scripts.clear();
}

/* /script  - what could be started */
static void cmd_script_available(Client* cl, const std::string& arg)
{
    client_scan_scripts(cl);
    say_line("* usage: /script <name> [args] | list | kill <pid> | scan");
    if (cl->available_scripts.empty()) {
        say_line("* no executable scripts found in ~/.slchat/scripts");
    } else {
        say_line("* available scripts in ~/.slchat/scripts:");
        for (size_t i = 0; i < cl->available_scripts.size(); i++) {
            say_line("  %s", cl->available_scripts[i].c_str());
        }
    }
}

static void cmd_script_scan(Client* cl, const std::string& arg)
{
    client_scan_scripts(cl);
    say_line("* scanned ~/.slchat/scripts: found %zu script(s)", cl->available_scripts.size());
}

/* /script list  - what is running now: <launch time> <pid> <script> <args> */
static void cmd_script_list(Client* cl, const std::string& arg)
{
    client_reap_scripts(cl);
    if (cl->running_scripts.empty()) {
        say_line("* no scripts running");
        return;
    }
    say_line("* running scripts (%zu):", cl->running_scripts.size());
    for (size_t i = 0; i < cl->running_scripts.size(); i++) {
        const RunningScript& rs = cl->running_scripts[i];
        say_line("  %s  %-7d  %s%s%s", rs.launch_time.c_str(), (int)rs.pid, rs.name.c_str(),
                 rs.args.empty() ? "" : " ", clean(rs.args).c_str());
    }
}

/* /script kill <pid>  - SIGTERM to the script and everything it started; a second kill of the
 * same script is SIGKILL, for one that ignores SIGTERM.  Only pids of our own running scripts
 * are ever signalled. */
static void cmd_script_kill(Client* cl, const std::string& arg)
{
    client_reap_scripts(cl);
    char* end = nullptr;
    long v = strtol(arg.c_str(), &end, 10);
    if (arg.empty() || *end != '\0' || v <= 0) {
        say_line("* usage: /script kill <pid>");
        return;
    }
    for (size_t i = 0; i < cl->running_scripts.size(); i++) {
        RunningScript& rs = cl->running_scripts[i];
        if ((long)rs.pid != v) continue;
        int sig = rs.term_sent ? SIGKILL : SIGTERM;
        if (kill(-rs.pid, sig) != 0) {
            say_line("* cannot signal %s [%d]: %s", rs.name.c_str(), (int)rs.pid, strerror(errno));
        } else {
            rs.term_sent = true;
            say_line("* sent %s to %s [%d]%s", sig == SIGKILL ? "SIGKILL" : "SIGTERM", rs.name.c_str(),
                     (int)rs.pid, sig == SIGKILL ? "" : " (kill again for SIGKILL)");
        }
        return;
    }
    say_line("* no running script with pid %ld (see /script list)", v);
}

static const SubCommandDef G_SCRIPT_SUBCOMMANDS[] = {
    { "scan", cmd_script_scan, false },
    { "list", cmd_script_list, false },
    { "kill", cmd_script_kill, false },
};

void cmd_script(Client* cl, const std::string& arg)
{
    std::string word, rest;
    if (run_subcommand(cl, G_SCRIPT_SUBCOMMANDS, arg, &word, &rest)) return;
    if (word.empty()) cmd_script_available(cl, rest);
    else script_launch(cl, word, rest);                 /* not lowercased: file names are case-sensitive */
}

std::vector<std::string> complete_script(Client* cl, const std::string& prefix)
{
    std::vector<std::string> candidates = complete_subcommands(G_SCRIPT_SUBCOMMANDS, prefix);
    client_scan_scripts(cl);
    for (size_t i = 0; i < cl->available_scripts.size(); i++) {
        if (match_prefix(cl->available_scripts[i], prefix)) {
            candidates.push_back(cl->available_scripts[i]);
        }
    }
    return candidates;
}
