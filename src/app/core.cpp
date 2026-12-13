#include "app/core.h"

#include "app/aliases.h"
#include "app/cmd.h"
#include "app/ipc.h"
#include "app/pipes.h"
#include "app/scripts.h"
#include "base/output.h"
#include "base/util.h"
#include "session/caps.h"
#include "session/parcel.h"
#include "session/send.h"
#include "session/teleport.h"

#include <stdlib.h>
#include <unistd.h>

/* ~/.slchat/onload (or onload.txt): the commands to run once we first stand in the world, one per
 * line.  A teleport among them holds the rest back until we have arrived. */
static void run_onload(Client* cl)
{
    if (cl->in_world && !cl->onload_read) {
        cl->onload_read = true;
        std::vector<std::string> lines;
        const char* home = getenv("HOME");              /* never run commands from ./.slchat */
        if (home && *home && !config_read_lines("onload", &lines)) config_read_lines("onload.txt", &lines);
        cl->onload_pending.assign(lines.begin(), lines.end());
        if (!lines.empty()) say_line("* running %zu onload command(s)", lines.size());
    }
    while (!cl->onload_pending.empty() && cl->tp == TP_IDLE && !cl->logging_out) {
        std::string line = cl->onload_pending.front();
        cl->onload_pending.pop_front();
        client_command(cl, line);
    }
}

void client_connect(Client* cl)
{
    client_scan_scripts(cl);
    aliases_load(cl);
    struct sockaddr_in peer = cl->cur.peer;
    std::string seed = cl->cur.seed_cap;
    uint64_t handle = cl->cur.handle;
    if (!circuit_init(&cl->cur, &peer)) { say_line("* socket() failed"); cl->done = true; return; }
    cl->cur.seed_cap = seed;
    cl->cur.handle = handle;
    cl->cur.verbose = cl->verbose;
    cl->nxt.fd = -1;
    cl->pos[0] = 128; cl->pos[1] = 128; cl->pos[2] = 30;
    http_init(&cl->http, cl, cl->verbose != 0);
    cl->next_agent_update = now_s() + 0.5;
    send_handshake(cl, &cl->cur);
    seed_fetch(cl, seed);

    pipes_start(cl);
#ifdef SL_ENABLE_IPC
    ipc_start(cl);                                      /* after the pipes: it extends their output tee */
#endif
}

void client_tick(Client* cl)
{
    double t = now_s();
    http_pump(&cl->http);
    client_reap_scripts(cl);
    run_onload(cl);

    /* piped input waits while a teleport is in flight: chat sent to the circuit being left is lost */
    if (cl->tp == TP_IDLE && !cl->logging_out) client_check_pipe(cl);
#ifdef SL_ENABLE_IPC
    ipc_tick(cl);
#endif

    if (cl->parcel_report_seq != 0 && t >= cl->parcel_report_deadline) {
        cl->parcel_report_seq = 0;
        parcel_say(cl, std::vector<std::string>(1, "* no parcel info received from the sim"));
    }

    if (cl->eq_retry_at > 0 && t >= cl->eq_retry_at) {
        cl->eq_retry_at = 0;
        eq_poll(cl);
    }

    flush_acks(&cl->cur);
    flush_acks(&cl->nxt);

    if (t >= cl->next_resend) {
        cl->next_resend = t + 0.5;
        resend_due(&cl->cur, t);
        resend_due(&cl->nxt, t);
    }

    if (t >= cl->next_agent_update && !cl->logging_out) {
        cl->next_agent_update = t + 0.5;
        if (cl->tp == TP_ARRIVING) send_agent_update(cl, &cl->nxt);
        else                       send_agent_update(cl, &cl->cur);
    }

    if (cl->tp != TP_IDLE && cl->tp_deadline > 0 && t > cl->tp_deadline) {
        say_line("* teleport timed out");
        if (cl->tp == TP_ARRIVING) circuit_close(&cl->nxt);
        tp_reset(cl);
    }

    if (cl->logging_out && t >= cl->logout_deadline) cl->done = true;

    if (!cl->logging_out && cl->cur.open && t - cl->cur.last_rx > 60.0 && cl->tp != TP_ARRIVING) {
        say_line("* no packets from the simulator for 60s, giving up");
        cl->done = true;
    }
}

void client_logout(Client* cl)
{
    if (cl->logging_out) return;
    cl->logging_out = true;
    cl->logout_deadline = now_s() + 5.0;
#ifdef SL_ENABLE_IPC
    ipc_notify_shutdown(cl, "logout");                  /* companions have until we are gone */
#endif
    if (!cl->cur.open) { cl->done = true; return; }
    Buf b;
    agent_block(cl, b);
    send_msg(&cl->cur, MSG_LogoutRequest, b, true);
    say_line("* logging out...");
}

void client_shutdown(Client* cl)
{
#ifdef SL_ENABLE_IPC
    ipc_notify_shutdown(cl, "exit");
    cl->logging_out = true;                             /* nothing more is read or run */
    for (int i = 0; i < 50 && ipc_script_connected(cl); i++) {   /* up to 0.5 s to leave by themselves */
        usleep(10000);
        ipc_tick(cl);
        client_reap_scripts(cl);
    }
#endif
    client_kill_scripts(cl);
#ifdef SL_ENABLE_IPC
    ipc_stop(cl);                                       /* unlinks the sockets and pipes */
    cap_cancel_all(cl);
#endif
    http_cancel(&cl->http, &cl->seed);
    http_cancel(&cl->http, &cl->eq);
    http_cancel(&cl->http, &cl->friends_req);
    http_cancel(&cl->http, &cl->names_req);
    http_cancel(&cl->http, &cl->inventory_req);
    http_close(&cl->http);
    circuit_close(&cl->cur);
    circuit_close(&cl->nxt);
}
