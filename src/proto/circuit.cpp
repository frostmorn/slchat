#include "proto/circuit.h"

#include "base/output.h"
#include "base/util.h"
#include "config.h"
#include "proto/protocol.h"

#include <algorithm>
#include <arpa/inet.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static std::string to_hex(const uint8_t* d, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    std::string s;
    s.reserve(n * 3);
    for (size_t i = 0; i < n; i++) {
        unsigned char b = d[i];
        s.push_back(hex[b >> 4]);
        s.push_back(hex[b & 0x0f]);
        s.push_back(' ');
    }
    return s;
}

struct sockaddr_in circuit_peer(const void* ipv4_net_order, uint16_t port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port   = htons(port);
    memcpy(&a.sin_addr, ipv4_net_order, 4);
    return a;
}

bool circuit_init(Circuit* c, const struct sockaddr_in* peer)
{
    bool v = c->open ? c->verbose : false;
    *c = Circuit();
    c->fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (c->fd < 0) return false;
    fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL, 0) | O_NONBLOCK);
    c->peer    = *peer;
    c->open    = true;
    c->last_rx = now_s();
    c->verbose = v;
    return true;
}

void circuit_close(Circuit* c)
{
    if (c->open && c->fd >= 0) close(c->fd);
    *c = Circuit();
    c->fd = -1;
}

static void msg_number(Buf& p, uint32_t key)
{
    uint32_t f = key >> 16, n = key & 0xFFFF;
    switch (f) {
    case 0: put_u8(p, (uint8_t)n); break;
    case 1: put_u8(p, 0xFF); put_u8(p, (uint8_t)n); break;
    case 2: put_u8(p, 0xFF); put_u8(p, 0xFF); put_u8(p, (uint8_t)(n >> 8)); put_u8(p, (uint8_t)n); break;
    default: put_u8(p, 0xFF); put_u8(p, 0xFF); put_u8(p, 0xFF); put_u8(p, (uint8_t)n); break;
    }
}

static void raw_send(Circuit* c, const uint8_t* d, size_t n)
{
    if (c->verbose) {
        printf("[v] UDP OUT [size %zu]: %s\n", n, to_hex(d, n).c_str());
        fflush(stdout);
    }
    sendto(c->fd, d, n, 0, (const struct sockaddr*)&c->peer, sizeof c->peer);
}

void send_msg(Circuit* c, uint32_t key, const Buf& body, bool reliable)
{
    if (!c->open) return;
    Buf p;
    put_u8(p, reliable ? PF_RELIABLE : 0);
    c->seq++;
    if (c->seq >= 0x01000000u) c->seq = 1;
    p.push_back((uint8_t)(c->seq >> 24)); p.push_back((uint8_t)(c->seq >> 16));   /* big endian */
    p.push_back((uint8_t)(c->seq >> 8));  p.push_back((uint8_t)c->seq);
    put_u8(p, 0);                                                                /* no extra header */
    msg_number(p, key);
    p.insert(p.end(), body.begin(), body.end());
    if (p.size() > MAX_PACKET) return;
    if (reliable) {
        Pending pd;
        pd.seq = c->seq; pd.pkt = p; pd.sent = now_s(); pd.tries = 0;
        c->unacked.push_back(pd);
    }
    raw_send(c, &p[0], p.size());
}

void ack_remove(Circuit* c, uint32_t seq)
{
    for (size_t i = 0; i < c->unacked.size(); i++)
        if (c->unacked[i].seq == seq) { c->unacked.erase(c->unacked.begin() + (long)i); return; }
}

void flush_acks(Circuit* c)
{
    while (c->open && !c->to_ack.empty()) {
        size_t n = std::min<size_t>(c->to_ack.size(), 255);
        Buf b;
        put_u8(b, (uint8_t)n);
        for (size_t i = 0; i < n; i++) put_u32(b, c->to_ack[i]);       /* body: little endian */
        c->to_ack.erase(c->to_ack.begin(), c->to_ack.begin() + (long)n);
        send_msg(c, MSG_PacketAck, b, false);
    }
}

void resend_due(Circuit* c, double t)
{
    for (size_t i = 0; i < c->unacked.size(); ) {
        Pending& pd = c->unacked[i];
        if (t - pd.sent < 3.0) { i++; continue; }
        if (pd.tries >= 4) {
            if (c->verbose) vlog("dropping unacked packet seq %u", pd.seq);
            c->unacked.erase(c->unacked.begin() + (long)i);
            continue;
        }
        pd.pkt[0] |= PF_RESENT;
        raw_send(c, &pd.pkt[0], pd.pkt.size());
        pd.sent = t;
        pd.tries++;
        i++;
    }
}

/* Header: flags(1) seq(4, big endian) extra(1) [extra bytes], then the message number and body,
 * zerocoded when PF_ZERO is set; PF_ACK packets carry acknowledgements at the very end. */
static bool parse_packet(Circuit* c, const uint8_t* p, size_t n, Message* m)
{
    if (n < 7) return false;
    uint8_t  flags = p[0];
    uint32_t seq   = ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 8) | p[4];
    size_t   hdr   = 6 + p[5];
    if (hdr >= n) return false;
    size_t end = n;

    if (flags & PF_ACK) {                               /* appended acks: big endian, count last */
        size_t na = p[end - 1];
        if (end < hdr + 1 + 4 * na) return false;
        size_t base = end - 1 - 4 * na;
        for (size_t i = 0; i < na; i++) {
            const uint8_t* a = p + base + 4 * i;
            ack_remove(c, ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3]);
        }
        end = base;
    }
    if (flags & PF_RELIABLE) {
        c->to_ack.push_back(seq);
        bool dup = false;
        for (int i = 0; i < 256; i++) if (c->seen[i] == seq) { dup = true; break; }
        if (dup) return false;
        c->seen[c->seen_n++ & 255] = seq;
    }

    Buf tmp;
    const uint8_t* body;
    size_t blen;
    if (flags & PF_ZERO) {
        if (!zero_decode(p + hdr, end - hdr, &tmp) || tmp.empty()) return false;
        body = &tmp[0]; blen = tmp.size();
    } else {
        body = p + hdr; blen = end - hdr;
    }
    if (blen < 1) return false;

    size_t off;
    if (body[0] != 0xFF)      { m->key = MK_HIGH(body[0]); off = 1; }
    else if (blen < 2)        return false;
    else if (body[1] != 0xFF) { m->key = MK_MED(body[1]);  off = 2; }
    else if (blen < 4)        return false;
    else if (body[2] != 0xFF) { m->key = MK_LOW(((uint32_t)body[2] << 8) | body[3]); off = 4; }
    else                      { m->key = MK_FIXED(body[3]); off = 4; }

    m->body.assign(body + off, body + blen);
    return true;
}

int circuit_recv(Circuit* c, Message* m)
{
    uint8_t buf[4096];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t n = recvfrom(c->fd, buf, sizeof buf, 0, (struct sockaddr*)&from, &fl);
    if (n < 0) return CIRC_EMPTY;
    if (from.sin_addr.s_addr != c->peer.sin_addr.s_addr || from.sin_port != c->peer.sin_port) return CIRC_SKIP;
    if (c->verbose) {
        printf("[v] UDP IN [size %zu]: %s\n", (size_t)n, to_hex(buf, (size_t)n).c_str());
        fflush(stdout);
    }
    c->last_rx = now_s();
    return parse_packet(c, buf, (size_t)n, m) ? CIRC_MESSAGE : CIRC_SKIP;
}
