/* ipc.h - the transport to one local companion process: a pair of named pipes and a Unix domain
 * socket in /tmp, carrying whole lines both ways.  Like circuit.h it knows nothing about what a line
 * means.  Only built with SL_ENABLE_IPC.
 *
 * Nothing here blocks.  Outgoing lines are queued (bounded: the oldest are dropped when nobody reads)
 * and written as the reader takes them. */
#pragma once
#ifdef SL_ENABLE_IPC

#include <deque>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

struct IpcQueue {
    std::deque<std::string> items;          /* each ends with '\n' */
    size_t front_sent = 0;                  /* bytes of items.front() already written */
    size_t bytes = 0;
    size_t dropped = 0;                     /* lines discarded since ipc_take_dropped() */
};

/* one connection to the socket */
struct IpcPeer {
    int         fd = -1;
    uint32_t    id = 0;                     /* the caller's: peers move, ids do not */
    std::string in;                         /* a line that has no newline yet */
    IpcQueue    out;
    bool        eof = false;                /* it will send nothing more */
    bool        broken = false;             /* writing failed, or it broke the framing */
};

struct IpcEndpoint {
    std::string pipe_in;                    /* companion writes, we read */
    std::string pipe_out;                   /* we write, companion reads */
    std::string socket;                     /* both directions, any number of connections */
    int         in_fd = -1, out_fd = -1, listen_fd = -1;
    std::string in_partial;
    double      in_partial_at = 0;
    IpcQueue    out;                        /* for pipe_out */
    std::vector<IpcPeer> peers;
};

/* Creates /tmp/slpipein_<stem>_<random>, /tmp/slpipeout_<stem>_<random> (FIFOs) and
 * /tmp/slsocket_<stem>_<random>, all owner-only.  `stem` must be short and safe in a file name. */
bool ipc_open(IpcEndpoint* e, const std::string& stem, std::string* error);
void ipc_close(IpcEndpoint* e);             /* close everything and unlink the three paths */

/* Take one pending connection as e->peers.back(); false when there is none.  Connections of other
 * users are refused. */
bool ipc_accept(IpcEndpoint* e, uint32_t id);

void ipc_peer_read(IpcPeer* p, std::vector<std::string>* lines);
/* lines written to pipe_in; an unfinished one is flushed after `idle` seconds */
void ipc_pipe_read(IpcEndpoint* e, double now, double idle, std::vector<std::string>* lines);

void ipc_pipe_send(IpcEndpoint* e, const std::string& line);     /* the newline is added */
void ipc_peer_send(IpcPeer* p, const std::string& line);
void ipc_flush(IpcEndpoint* e);             /* write what the readers will take */
void ipc_drop_gone_peers(IpcEndpoint* e);
size_t ipc_take_dropped(IpcQueue* q);       /* how many lines were discarded, once the queue drained */

#endif
