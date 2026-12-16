/* The wire protocol on the socket is one JSON object per line; see the Readme. */
#include "app/ipc.h"
#ifdef SL_ENABLE_IPC

#include "app/cmd.h"
#include "app/pipes.h"
#include "base/json.h"
#include "base/output.h"
#include "base/util.h"
#include "proto/ipc.h"
#include "session/caps.h"
#include "session/parcel.h"

#include <algorithm>
#include <list>
#include <stdio.h>
#include <stdlib.h>

static const double PIPE_IDLE      = 0.5;   /* as for the drop box */
static const size_t MAX_PENDING    = 256;   /* commands queued before a socket is left unread */
static const int    UNITS_PER_TICK = 8;     /* per channel, so that no script starves the others */

/* one command or chat message waiting to run */
struct Unit {
    std::string text;
    uint32_t    peer = 0;                   /* 0: it came through the pipe */
    bool        has_id = false;             /* answer with "done" when it has run */
    Val         id;
};

struct IpcChannel {
    IpcEndpoint ep;
    std::string script;                     /* empty for the general channel */
    pid_t       pid = 0;
    bool        closing = false;            /* the script has ended ... */
    bool        drained = false;            /* ... and what it left behind has been read */

    /* command context: swapped into Client while this channel's commands run */
    std::string inv_path;
    std::vector<CrowdCluster> crowds;
    size_t      crowd_index = 0;

    std::deque<Unit> pending;
    std::string status;                     /* as the companion last reported it */
    Val         peers;                      /* likewise: an array, or UNDEF */
};

struct CapWait { uint32_t peer; bool has_id; Val id; };

struct IpcHub {
    std::list<IpcChannel> channels;         /* a list: a command may add one while we walk it */
    IpcChannel* general = nullptr;
    IpcChannel* origin = nullptr;           /* whose command is running */
    void      (*next_tee)(const std::string&) = nullptr;
    std::map<uint32_t, CapWait> caps;       /* requests in flight, by token */
    uint32_t    next_id = 1;                /* for connections and tokens */
    std::string sent_state, sent_avatars;
    double      state_due = 0, avatars_due = 0;
    bool        shutdown_sent = false;
    uint64_t    parcel_asked_region = 0;    /* where we last asked for the parcel we stand on */
    int         parcel_asked_x = 0, parcel_asked_y = 0;
    double      parcel_asked_at = 0;
};

static Client* g_ipc_client = nullptr;      /* for the output tee */

/* ---- frames ---------------------------------------------------------------------------------- */

static Val frame(const char* type)
{
    Val f = val_map();
    val_put(&f, "type", val_of_str(type));
    return f;
}

static void send_frame(IpcPeer& p, const Val& f) { ipc_peer_send(&p, json_write(f)); }

static void broadcast(IpcHub* hub, const std::string& line)
{
    for (IpcChannel& ch : hub->channels)
        for (IpcPeer& p : ch.ep.peers) ipc_peer_send(&p, line);
}

static IpcPeer* find_peer(IpcHub* hub, uint32_t id)
{
    for (IpcChannel& ch : hub->channels)
        for (IpcPeer& p : ch.ep.peers)
            if (p.id == id) return &p;
    return nullptr;
}

static Val position(const float pos[3])
{
    Val a = val_array();
    for (int i = 0; i < 3; i++) val_push(&a, val_of_real(pos[i]));
    return a;
}

static Val state_frame(const Client* cl)
{
    static const char* const tp[] = { "idle", "lookup", "requested", "arriving" };
    Val f = frame("state");
    val_put(&f, "region", val_of_str(cl->cur.sim_name));
    val_put(&f, "pos", position(cl->pos));
    val_put(&f, "in_world", val_of_bool(cl->in_world));
    val_put(&f, "teleport", val_of_str(tp[cl->tp]));
    val_put(&f, "capabilities_uri", val_of_str(cl->cur.seed_cap));
    Val caps = val_array();
    for (std::map<std::string, std::string>::const_iterator it = cl->voice_caps.begin(); it != cl->voice_caps.end(); ++it)
        val_push(&caps, val_of_str(it->first));
    val_put(&f, "capabilities", caps);
    if (cl->cur.handle) {                       /* the region's south-west corner, in grid metres */
        Val origin = val_array();
        val_push(&origin, val_of_int((int64_t)(cl->cur.handle >> 32)));
        val_push(&origin, val_of_int((int64_t)(cl->cur.handle & 0xffffffffu)));
        val_put(&f, "origin", origin);
    }
    if (cl->parcel_region && cl->parcel_region == cl->cur.handle) {
        Val parcel = val_map();
        val_put(&parcel, "local_id", val_of_int(cl->parcel_local_id));
        val_put(&parcel, "voice", val_of_bool((cl->parcel_flags & (1u << 29)) != 0));        /* PF_ALLOW_VOICE_CHAT */
        val_put(&parcel, "estate_voice", val_of_bool((cl->parcel_flags & (1u << 30)) != 0)); /* PF_USE_ESTATE_VOICE_CHAN */
        val_put(&f, "parcel", parcel);
    }
    return f;
}

static Val avatars_frame(const Client* cl)
{
    Val list = val_array();
    for (size_t i = 0; i < cl->region_avatars.size(); i++) {
        if (uuid_eq(cl->region_avatars[i].id, cl->agent_id)) continue;     /* we are in "state" */
        Val a = val_map();
        val_put(&a, "id", val_of_str(uuid_str(cl->region_avatars[i].id)));
        val_put(&a, "name", val_of_str(cl->region_avatars[i].name));
        val_put(&a, "pos", position(cl->region_avatars[i].pos));
        val_push(&list, a);
    }
    Val f = frame("avatars");
    val_put(&f, "avatars", list);
    return f;
}

/* ---- output ---------------------------------------------------------------------------------- */

/* The output tee.  What a command says goes to whoever issued it (nobody here, when that was the
 * keyboard or the drop box); everything else goes to every channel. */
static void ipc_tee(const std::string& text)
{
    Client* cl = g_ipc_client;
    IpcHub* hub = cl->ipc;
    if (hub->next_tee) hub->next_tee(text);
    std::string as_frame;
    for (IpcChannel& ch : hub->channels) {
        if (cl->in_command > 0 && &ch != hub->origin) continue;
        ipc_pipe_send(&ch.ep, text);
        if (ch.ep.peers.empty()) continue;
        if (as_frame.empty()) {
            Val f = frame("output");
            val_put(&f, "text", val_of_str(text));
            as_frame = json_write(f);
        }
        for (IpcPeer& p : ch.ep.peers) ipc_peer_send(&p, as_frame);
    }
}

static std::string label(const IpcChannel& ch)
{
    if (ch.script.empty()) return "general";
    char pid[32];
    snprintf(pid, sizeof pid, " [%d]", (int)ch.pid);
    return clean(ch.script) + pid;
}

/* a notice about one companion: the screen, the log and its own channel, not the others */
static void say_about(Client* cl, IpcChannel& ch, const std::string& text)
{
    IpcChannel* prev = cl->ipc->origin;
    cl->ipc->origin = &ch;
    cl->in_command++;
    say_line("* ipc %s: %s", label(ch).c_str(), text.c_str());
    cl->in_command--;
    cl->ipc->origin = prev;
}

static void ipc_on_event(Client* cl, const Val& event)
{
    IpcHub* hub = cl->ipc;
    if (val_str(val_get(&event, "type")) != "cap_result") {
        broadcast(hub, json_write(event));
        return;
    }
    std::map<uint32_t, CapWait>::iterator w = hub->caps.find((uint32_t)val_int(val_get(&event, "token")));
    if (w == hub->caps.end()) return;
    IpcPeer* p = find_peer(hub, w->second.peer);
    if (p) {
        Val f = frame("cap_result");
        if (w->second.has_id) val_put(&f, "id", w->second.id);
        static const char* const keys[] = { "cap", "status", "body", "raw", "error" };
        for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
            const Val* v = val_get(&event, keys[i]);
            if (v) val_put(&f, keys[i], *v);
        }
        send_frame(*p, f);
    }
    hub->caps.erase(w);
}

/* ---- input ----------------------------------------------------------------------------------- */

static void queue_lines(IpcChannel& ch, const std::vector<std::string>& lines, uint32_t peer, const Val* id)
{
    std::deque<std::string> units;
    input_units(lines, &units);
    for (size_t i = 0; i < units.size(); i++) {
        Unit u;
        u.text = units[i];
        u.peer = peer;
        if (id && i + 1 == units.size()) { u.has_id = true; u.id = *id; }
        ch.pending.push_back(u);
    }
}

static void send_error(IpcPeer& p, const char* error, const Val* id)
{
    Val f = frame("error");
    if (id) val_put(&f, "id", *id);
    val_put(&f, "error", val_of_str(error));
    send_frame(p, f);
}

/* a short, printable, single line of what a companion sent */
static std::string one_line(const std::string& s)
{
    std::string o = clean(utf8_trunc(s, 200));
    std::replace(o.begin(), o.end(), '\n', ' ');
    return o;
}

static void on_command_frame(IpcChannel& ch, IpcPeer& p, const Val& f, const Val* id)
{
    std::string text = val_str(val_get(&f, "text"));
    text.erase(std::remove(text.begin(), text.end(), '\0'), text.end());
    std::vector<std::string> lines;
    std::string partial;
    double at = 0;
    take_lines(text + "\n", &partial, &at, 0, 0, &lines);
    size_t before = ch.pending.size();
    queue_lines(ch, lines, p.id, id);
    if (ch.pending.size() == before && id) {            /* nothing to run */
        Val done = frame("done");
        val_put(&done, "id", *id);
        send_frame(p, done);
    }
}

static void on_status_frame(Client* cl, IpcChannel& ch, const Val& f)
{
    std::string state = one_line(val_str(val_get(&f, "state")));
    std::string text = one_line(val_str(val_get(&f, "text")));
    std::string status = state + (!state.empty() && !text.empty() ? ": " : "") + text;
    if (status.empty() || status == ch.status) return;
    ch.status = status;
    say_about(cl, ch, status);
}

static void on_peers_frame(Client* cl, IpcChannel& ch, IpcPeer& p, const Val& f, const Val* id)
{
    const Val* list = val_get(&f, "peers");
    if (!list || list->t != Val::ARR) { send_error(p, "\"peers\" must be an array", id); return; }
    size_t had = ch.peers.vals.size();
    ch.peers = *list;
    if (had == list->vals.size()) return;
    char t[48];
    snprintf(t, sizeof t, "%zu peer(s)", list->vals.size());
    say_about(cl, ch, t);
}

/* a capability request made for the companion; "body" is JSON, or "llsd" the raw document */
static void on_cap_frame(Client* cl, IpcPeer& p, const Val& f, const Val* id)
{
    std::string cap = val_str(val_get(&f, "cap"));
    std::string llsd = val_str(val_get(&f, "llsd"));
    if (llsd.empty()) {
        const Val* body = val_get(&f, "body");
        llsd = llsd_write(body ? *body : val_map());
    }
    uint32_t token = cl->ipc->next_id++;
    std::string error;
    if (!cap_call(cl, cap, llsd, token, &error)) {
        Val r = frame("cap_result");
        if (id) val_put(&r, "id", *id);
        val_put(&r, "cap", val_of_str(cap));
        val_put(&r, "status", val_of_int(0));
        val_put(&r, "error", val_of_str(error));
        send_frame(p, r);
        return;
    }
    CapWait w;
    w.peer = p.id;
    w.has_id = id != nullptr;
    if (id) w.id = *id;
    cl->ipc->caps[token] = w;
}

static void handle_frame(Client* cl, IpcChannel& ch, IpcPeer& p, const std::string& line)
{
    if (trim(line).empty()) return;
    Val f;
    if (!json_parse(line, &f) || f.t != Val::MAP) { send_error(p, "not a JSON object", nullptr); return; }
    const Val* id = val_get(&f, "id");
    std::string type = val_str(val_get(&f, "type"));
    if      (type == "command") on_command_frame(ch, p, f, id);
    else if (type == "status")  on_status_frame(cl, ch, f);
    else if (type == "peers")   on_peers_frame(cl, ch, p, f, id);
    else if (type == "cap")     on_cap_frame(cl, p, f, id);
    else send_error(p, "unknown type", id);
}

static void accept_peers(Client* cl, IpcChannel& ch)
{
    while (ipc_accept(&ch.ep, cl->ipc->next_id)) {
        cl->ipc->next_id++;
        IpcPeer& p = ch.ep.peers.back();
        Val hello = frame("hello");
        val_put(&hello, "protocol", val_of_int(1));
        val_put(&hello, "avatar", val_of_str(cl->first + " " + cl->last));
        val_put(&hello, "agent_id", val_of_str(uuid_str(cl->agent_id)));
        val_put(&hello, "channel", val_of_str(ch.script.empty() ? "general" : ch.script));
        send_frame(p, hello);
        send_frame(p, state_frame(cl));
        send_frame(p, avatars_frame(cl));
    }
}

static void read_peers(Client* cl, IpcChannel& ch)
{
    accept_peers(cl, ch);
    for (size_t i = 0; i < ch.ep.peers.size() && ch.pending.size() < MAX_PENDING; i++) {
        IpcPeer& p = ch.ep.peers[i];
        std::vector<std::string> lines;
        ipc_peer_read(&p, &lines);
        for (size_t k = 0; k < lines.size(); k++) handle_frame(cl, ch, p, lines[k]);
    }
}

static void read_channel(Client* cl, IpcChannel& ch, double now)
{
    read_peers(cl, ch);
    /* the pipe is read only when what came before has run: the writer waits, nothing piles up */
    if (ch.pending.empty() && cl->tp == TP_IDLE) {
        std::vector<std::string> lines;
        ipc_pipe_read(&ch.ep, now, PIPE_IDLE, &lines);
        queue_lines(ch, lines, 0, nullptr);
    }
}

/* The script has ended: take what it left behind ("echo /where > $SL_PIPE_IN" as its last act). */
static void drain_channel(Client* cl, IpcChannel& ch, double now)
{
    read_peers(cl, ch);
    std::vector<std::string> lines;
    for (int i = 0; i < 16; i++) {                      /* a child it left may still be writing */
        size_t n = lines.size();
        std::string partial = ch.ep.in_partial;
        ipc_pipe_read(&ch.ep, now, 1e9, &lines);
        if (lines.size() == n && ch.ep.in_partial == partial) break;
    }
    if (!ch.ep.in_partial.empty()) { lines.push_back(ch.ep.in_partial); ch.ep.in_partial.clear(); }
    queue_lines(ch, lines, 0, nullptr);
    ch.drained = true;
}

/* ---- running --------------------------------------------------------------------------------- */

static void swap_context(Client* cl, IpcChannel& ch)
{
    std::swap(cl->current_inv_path, ch.inv_path);
    std::swap(cl->crowds, ch.crowds);
    std::swap(cl->current_crowd_index, ch.crowd_index);
}

static void run_unit(Client* cl, IpcChannel& ch, const Unit& u)
{
    IpcChannel* prev = cl->ipc->origin;
    cl->ipc->origin = &ch;
    swap_context(cl, ch);
    client_command(cl, u.text);
    swap_context(cl, ch);
    cl->ipc->origin = prev;
    IpcPeer* p = u.has_id ? find_peer(cl->ipc, u.peer) : nullptr;
    if (p) {
        Val done = frame("done");
        val_put(&done, "id", u.id);
        send_frame(*p, done);
    }
}

/* Keep cl->parcel_* current: ask when we enter another 4 m cell or region, and again if unanswered. */
static void track_parcel(Client* cl, double now)
{
    IpcHub* hub = cl->ipc;
    if (!cl->in_world || cl->tp != TP_IDLE || !cl->cur.handle || now < hub->parcel_asked_at + 1.0) return;
    int x = (int)cl->pos[0] / 4, y = (int)cl->pos[1] / 4;
    bool moved = hub->parcel_asked_region != cl->cur.handle || x != hub->parcel_asked_x || y != hub->parcel_asked_y;
    bool unanswered = cl->parcel_region != cl->cur.handle && now >= hub->parcel_asked_at + 10.0;
    if (!moved && !unanswered) return;
    hub->parcel_asked_region = cl->cur.handle;
    hub->parcel_asked_x = x;
    hub->parcel_asked_y = y;
    hub->parcel_asked_at = now;
    send_parcel_request(cl);
}

/* state and region avatars, to whoever is connected, when they change */
static void publish(Client* cl, double now)
{
    IpcHub* hub = cl->ipc;
    bool listening = false;
    for (IpcChannel& ch : hub->channels) listening = listening || !ch.ep.peers.empty();
    if (!listening) return;
    if (now >= hub->state_due) {
        hub->state_due = now + 0.25;
        std::string s = json_write(state_frame(cl));
        if (s != hub->sent_state) { hub->sent_state = s; broadcast(hub, s); }
    }
    if (now >= hub->avatars_due) {
        hub->avatars_due = now + 1.0;
        std::string s = json_write(avatars_frame(cl));
        if (s != hub->sent_avatars) { hub->sent_avatars = s; broadcast(hub, s); }
    }
}

static void write_channel(IpcChannel& ch)
{
    ipc_flush(&ch.ep);
    size_t n = ipc_take_dropped(&ch.ep.out);
    if (n) {
        char t[64];
        snprintf(t, sizeof t, "* (%zu lines dropped)", n);
        ipc_pipe_send(&ch.ep, t);
    }
    for (IpcPeer& p : ch.ep.peers) {
        n = ipc_take_dropped(&p.out);
        if (!n) continue;
        Val f = frame("dropped");
        val_put(&f, "count", val_of_int((int64_t)n));
        send_frame(p, f);
    }
    ipc_drop_gone_peers(&ch.ep);
}

void ipc_tick(Client* cl)
{
    IpcHub* hub = cl->ipc;
    if (!hub) return;
    double now = now_s();
    if (!cl->logging_out) {
        for (IpcChannel& ch : hub->channels) {
            if (!ch.closing) read_channel(cl, ch, now);
            else if (!ch.drained && cl->tp == TP_IDLE) drain_channel(cl, ch, now);
        }
        for (IpcChannel& ch : hub->channels) {
            /* a teleport holds everything back, as for the drop box */
            for (int n = 0; n < UNITS_PER_TICK && !ch.pending.empty() && cl->tp == TP_IDLE && !cl->logging_out; n++) {
                Unit u = ch.pending.front();
                ch.pending.pop_front();
                run_unit(cl, ch, u);
            }
        }
    }
    if (!cl->logging_out) track_parcel(cl, now);
    publish(cl, now);
    for (std::list<IpcChannel>::iterator it = hub->channels.begin(); it != hub->channels.end(); ) {
        write_channel(*it);
        if (it->closing && it->drained && it->pending.empty()) {
            ipc_close(&it->ep);
            it = hub->channels.erase(it);
        } else ++it;
    }
}

/* ---- lifecycle ------------------------------------------------------------------------------- */

static IpcChannel* open_channel(Client* cl, const std::string& script)
{
    std::string avatar = file_name_part(cl->first + "_" + cl->last, 32);
    /* short enough for sun_path, which holds about 100 bytes */
    std::string stem = script.empty() ? avatar : file_name_part(script, 32) + "_" + avatar;
    cl->ipc->channels.push_back(IpcChannel());
    IpcChannel& ch = cl->ipc->channels.back();
    std::string error;
    if (!ipc_open(&ch.ep, stem, &error)) {
        cl->ipc->channels.pop_back();
        say_line("* cannot create ipc channel: %s", error.c_str());
        return nullptr;
    }
    ch.script = script;
    ch.inv_path = cl->current_inv_path;
    return &ch;
}

void ipc_start(Client* cl)
{
    if (cl->ipc) return;
    cl->ipc = new IpcHub();
    cl->on_event = ipc_on_event;
    g_ipc_client = cl;
    cl->ipc->next_tee = g_output_tee;
    g_output_tee = ipc_tee;
    cl->ipc->general = open_channel(cl, "");
    if (cl->ipc->general) {
        const IpcEndpoint& e = cl->ipc->general->ep;
        say_line("* ipc socket: %s", e.socket.c_str());
        say_line("* ipc pipes: %s %s", e.pipe_in.c_str(), e.pipe_out.c_str());
    }
}

void ipc_notify_shutdown(Client* cl, const char* reason)
{
    IpcHub* hub = cl->ipc;
    if (!hub || hub->shutdown_sent) return;
    hub->shutdown_sent = true;
    Val f = frame("shutdown");
    val_put(&f, "reason", val_of_str(reason));
    broadcast(hub, json_write(f));
}

bool ipc_script_connected(const Client* cl)
{
    if (!cl->ipc) return false;
    for (const IpcChannel& ch : cl->ipc->channels)
        if (ch.pid > 0 && !ch.closing && !ch.ep.peers.empty()) return true;
    return false;
}

void ipc_stop(Client* cl)
{
    IpcHub* hub = cl->ipc;
    if (!hub) return;
    for (IpcChannel& ch : hub->channels) {
        ipc_flush(&ch.ep);
        ipc_close(&ch.ep);
    }
    g_output_tee = hub->next_tee;
    g_ipc_client = nullptr;
    cl->on_event = nullptr;
    cl->ipc = nullptr;
    delete hub;
}

/* ---- scripts --------------------------------------------------------------------------------- */

IpcChannel* ipc_script_open(Client* cl, const std::string& script) { return open_channel(cl, script); }

void ipc_script_paths(const IpcChannel* ch, std::string* pipe_in, std::string* pipe_out, std::string* socket)
{
    *pipe_in = ch->ep.pipe_in;
    *pipe_out = ch->ep.pipe_out;
    *socket = ch->ep.socket;
}

void ipc_script_started(IpcChannel* ch, pid_t pid) { ch->pid = pid; }

void ipc_script_failed(Client* cl, IpcChannel* ch)
{
    for (std::list<IpcChannel>::iterator it = cl->ipc->channels.begin(); it != cl->ipc->channels.end(); ++it) {
        if (&*it != ch) continue;
        ipc_close(&it->ep);
        cl->ipc->channels.erase(it);
        return;
    }
}

/* only marked: this can be called from a command running on that very channel */
void ipc_script_ended(Client* cl, pid_t pid)
{
    if (!cl->ipc) return;
    for (IpcChannel& ch : cl->ipc->channels)
        if (ch.pid == pid) ch.closing = true;
}

/* ---- /ipc ------------------------------------------------------------------------------------ */

/* /ipc send <pid|general> <text>: a control command for that channel's companion */
static void cmd_ipc_send(Client* cl, const std::string& arg)
{
    std::string target, text;
    split_word(arg, &target, &text);
    if (target.empty() || text.empty()) { say_line("* usage: /ipc send <pid|general> <text>"); return; }
    char* end = nullptr;
    long pid = strtol(target.c_str(), &end, 10);
    for (IpcChannel& ch : cl->ipc->channels) {
        bool match = lower(target) == "general" ? ch.script.empty()
                                                : *end == 0 && pid > 0 && (long)ch.pid == pid && !ch.closing;
        if (!match) continue;
        if (ch.ep.peers.empty()) {
            say_line("* nothing is connected to the socket of %s", label(ch).c_str());
            return;
        }
        Val f = frame("command");
        val_put(&f, "text", val_of_str(text));
        for (IpcPeer& p : ch.ep.peers) send_frame(p, f);
        say_line("* sent to %s", label(ch).c_str());
        return;
    }
    say_line("* no ipc channel %s (see /ipc)", clean(target).c_str());
}

static const SubCommandDef G_IPC_SUBCOMMANDS[] = {
    { "send", cmd_ipc_send, false, "PID|general TEXT", "say TEXT to the socket of a channel", NULL },
};

void cmd_ipc(Client* cl, const std::string& arg)
{
    if (!cl->ipc) { say_line("* ipc is not running"); return; }
    std::string word, rest;
    if (run_subcommand(cl, G_IPC_SUBCOMMANDS, arg, &word, &rest)) return;
    if (!word.empty()) { say_line("* usage: /ipc [send <pid|general> <text>]"); return; }

    say_line("* ipc channels (%zu):", cl->ipc->channels.size());
    for (const IpcChannel& ch : cl->ipc->channels) {
        say_line("  %s: %zu connection(s)%s%s", label(ch).c_str(), ch.ep.peers.size(),
                 ch.status.empty() ? "" : ", ", ch.status.c_str());
        say_line("    socket %s", ch.ep.socket.c_str());
        say_line("    pipes  %s %s", ch.ep.pipe_in.c_str(), ch.ep.pipe_out.c_str());
        for (size_t i = 0; i < ch.peers.vals.size() && i < 50; i++) {
            const Val* v = &ch.peers.vals[i];
            std::string who = val_first_str(v, { "name", "id" });
            say_line("    peer %s %s", one_line(who).c_str(), one_line(val_str(val_get(v, "state"))).c_str());
        }
    }
}

std::vector<std::string> complete_ipc(Client* cl, const std::string& prefix)
{
    return complete_subcommands(G_IPC_SUBCOMMANDS, prefix);
}

#endif
