/* circuit.h - one UDP circuit to a simulator: socket, sequence numbers, reliable delivery,
 * acknowledgements, and packet framing.  It knows nothing about what the messages mean. */
#pragma once

#include "base/wire.h"
#include "proto/message_template.h"

#include <netinet/in.h>
#include <string>
#include <vector>

struct Pending {
    uint32_t             seq;
    std::vector<uint8_t> pkt;
    double               sent;
    int                  tries;
};

struct Circuit {
    bool                 open;
    int                  fd;
    struct sockaddr_in   peer;
    uint32_t             seq;          /* last outbound sequence used */
    std::vector<Pending> unacked;
    std::vector<uint32_t> to_ack;
    uint32_t             seen[256];    /* ring of recent reliable seqs */
    int                  seen_n;
    double               last_rx;
    std::string          seed_cap;
    std::string          sim_name;
    uint64_t             handle;
    bool                 verbose;
};

/* a decoded message: key is MSG_*, body is what follows the message number */
struct Message {
    uint32_t key;
    Buf      body;
};

/* the address of a sim: an IPv4 address in network byte order (4 bytes) and a port */
struct sockaddr_in circuit_peer(const void* ipv4_net_order, uint16_t port);

bool circuit_init(Circuit* c, const struct sockaddr_in* peer);   /* opens a non-blocking socket */
void circuit_close(Circuit* c);

void send_msg(Circuit* c, uint32_t key, const Buf& body, bool reliable);
void flush_acks(Circuit* c);                      /* send the acknowledgements we owe */
void ack_remove(Circuit* c, uint32_t seq);        /* the sim acknowledged this packet: stop resending it */
void resend_due(Circuit* c, double now);          /* resend what was not acknowledged for 3 s, give up after 4 tries */

/* Read one datagram.  Acks it carries are applied, duplicates and datagrams from anyone but the
 * peer are dropped. */
enum { CIRC_EMPTY = -1,                           /* nothing left to read */
       CIRC_SKIP  = 0,                            /* a datagram was consumed, but it holds no new message */
       CIRC_MESSAGE = 1 };                        /* *m is filled in */
int circuit_recv(Circuit* c, Message* m);
