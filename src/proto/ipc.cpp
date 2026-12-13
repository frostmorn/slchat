#include "proto/ipc.h"
#ifdef SL_ENABLE_IPC

#include "base/util.h"

#include <algorithm>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

static const size_t QUEUE_CAP  = 1u << 20;      /* queued output per reader */
static const size_t READ_CAP   = 1u << 16;      /* bytes taken per call: a flood must not stall us */
static const size_t LINE_CAP   = 1u << 18;      /* longest line accepted */
static const size_t PEER_CAP   = 8;             /* connections per socket */

static void set_flags(int fd)
{
    fcntl(fd, F_SETFD, FD_CLOEXEC);             /* no script may inherit another one's channel */
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
}

/* Opened for reading and writing, so that opening never blocks, a writer closing never looks like
 * end of file, and writing without a reader never raises SIGPIPE.  (Linux and the BSDs.) */
static int open_fifo(const std::string& path)
{
    if (mkfifo(path.c_str(), 0600) != 0) return -1;
    int fd = open(path.c_str(), O_RDWR | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode) && st.st_uid == getuid() &&
        fchmod(fd, 0600) == 0)
        return fd;
    int e = errno;
    if (fd >= 0) close(fd);
    unlink(path.c_str());
    errno = e;
    return -1;
}

static int open_listener(const std::string& path)
{
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) { errno = ENAMETOOLONG; return -1; }
    memcpy(a.sun_path, path.c_str(), path.size());

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    set_flags(fd);
    if (bind(fd, (struct sockaddr*)&a, sizeof a) != 0) {
        int e = errno; close(fd); errno = e; return -1;
    }
    if (chmod(path.c_str(), 0600) != 0 || listen(fd, 8) != 0) {
        int e = errno; close(fd); unlink(path.c_str()); errno = e; return -1;
    }
    return fd;
}

bool ipc_open(IpcEndpoint* e, const std::string& stem, std::string* error)
{
    mode_t old = umask(0077);
    int err = 0;
    bool ok = false;
    for (int attempt = 0; attempt < 4 && !ok; attempt++) {
        std::string tail = stem + "_" + random_hex(6);
        e->pipe_in  = "/tmp/slpipein_" + tail;
        e->pipe_out = "/tmp/slpipeout_" + tail;
        e->socket   = "/tmp/slsocket_" + tail;
        /* mkfifo and bind fail on anything that already exists, so nobody can plant a path for us */
        e->in_fd = open_fifo(e->pipe_in);
        if (e->in_fd >= 0) e->out_fd = open_fifo(e->pipe_out);
        if (e->out_fd >= 0) e->listen_fd = open_listener(e->socket);
        ok = e->listen_fd >= 0;
        if (!ok) {
            err = errno;
            if (e->out_fd >= 0) { close(e->out_fd); unlink(e->pipe_out.c_str()); e->out_fd = -1; }
            if (e->in_fd >= 0)  { close(e->in_fd);  unlink(e->pipe_in.c_str());  e->in_fd = -1; }
            if (err != EEXIST && err != EADDRINUSE) break;
        }
    }
    umask(old);
    if (!ok) {
        *error = strerror(err);
        e->pipe_in.clear(); e->pipe_out.clear(); e->socket.clear();
    }
    return ok;
}

void ipc_close(IpcEndpoint* e)
{
    for (size_t i = 0; i < e->peers.size(); i++) close(e->peers[i].fd);
    e->peers.clear();
    if (e->listen_fd >= 0) { close(e->listen_fd); unlink(e->socket.c_str()); e->listen_fd = -1; }
    if (e->in_fd >= 0)     { close(e->in_fd);     unlink(e->pipe_in.c_str()); e->in_fd = -1; }
    if (e->out_fd >= 0)    { close(e->out_fd);    unlink(e->pipe_out.c_str()); e->out_fd = -1; }
    e->out = IpcQueue();
    e->in_partial.clear();
}

bool ipc_accept(IpcEndpoint* e, uint32_t id)
{
    if (e->listen_fd < 0) return false;
    for (;;) {
        int fd = accept(e->listen_fd, NULL, NULL);
        if (fd < 0) return false;
        set_flags(fd);
#if defined(__linux__) && defined(SO_PEERCRED)
        struct ucred cred;
        socklen_t len = sizeof cred;
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 || cred.uid != getuid()) {
            close(fd);
            continue;
        }
#endif
        if (e->peers.size() >= PEER_CAP) { close(fd); continue; }
        IpcPeer p;
        p.fd = fd;
        p.id = id;
        e->peers.push_back(p);
        return true;
    }
}

/* what there is to read now, up to READ_CAP; false at end of file or on an error */
static bool read_some(int fd, std::string* data)
{
    char buf[4096];
    while (data->size() < READ_CAP) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) { data->append(buf, (size_t)n); continue; }
        if (n < 0 && errno == EINTR) continue;
        return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
    }
    return true;
}

void ipc_peer_read(IpcPeer* p, std::vector<std::string>* lines)
{
    if (p->eof) return;
    std::string data;
    if (!read_some(p->fd, &data)) p->eof = true;
    double at = 0;
    if (!data.empty()) take_lines(data, &p->in, &at, 0, 0, lines);
    if (p->eof && !p->in.empty()) { lines->push_back(p->in); p->in.clear(); }  /* no final newline */
    if (p->in.size() > LINE_CAP) { p->in.clear(); p->eof = p->broken = true; }
}

void ipc_pipe_read(IpcEndpoint* e, double now, double idle, std::vector<std::string>* lines)
{
    if (e->in_fd < 0) return;
    std::string data;
    read_some(e->in_fd, &data);
    data.erase(std::remove(data.begin(), data.end(), '\0'), data.end());
    take_lines(data, &e->in_partial, &e->in_partial_at, now, idle, lines);
    if (e->in_partial.size() > LINE_CAP) { lines->push_back(e->in_partial); e->in_partial.clear(); }
}

static void queue_push(IpcQueue* q, const std::string& line)
{
    std::string item = line + "\n";
    q->bytes += item.size();
    q->items.push_back(item);
    /* drop the oldest whole lines; the one that is partly written has to be finished */
    size_t first = q->front_sent ? 1 : 0;
    while (q->bytes > QUEUE_CAP && q->items.size() > first + 1) {
        q->bytes -= q->items[first].size();
        q->items.erase(q->items.begin() + (long)first);
        q->dropped++;
    }
}

/* false when the descriptor can never take more */
static bool queue_flush(int fd, IpcQueue* q, bool is_socket)
{
    while (!q->items.empty()) {
        const std::string& s = q->items.front();
        const char* p = s.data() + q->front_sent;
        size_t left = s.size() - q->front_sent;
        ssize_t n = is_socket ? send(fd, p, left, MSG_NOSIGNAL) : write(fd, p, left);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK;
        q->front_sent += (size_t)n;
        if (q->front_sent == s.size()) {
            q->bytes -= s.size();
            q->front_sent = 0;
            q->items.pop_front();
        }
    }
    return true;
}

void ipc_pipe_send(IpcEndpoint* e, const std::string& line)
{
    if (e->out_fd < 0) return;
    queue_push(&e->out, line);
    queue_flush(e->out_fd, &e->out, false);
}

void ipc_peer_send(IpcPeer* p, const std::string& line)
{
    if (p->broken) return;
    queue_push(&p->out, line);
    if (!queue_flush(p->fd, &p->out, true)) p->broken = true;
}

void ipc_flush(IpcEndpoint* e)
{
    if (e->out_fd >= 0) queue_flush(e->out_fd, &e->out, false);
    for (size_t i = 0; i < e->peers.size(); i++) {
        IpcPeer& p = e->peers[i];
        if (!p.broken && !queue_flush(p.fd, &p.out, true)) p.broken = true;
    }
}

/* A peer goes once we have read all it sent and it cannot hear us any more.  One that only shut down
 * its sending side still gets what we send. */
void ipc_drop_gone_peers(IpcEndpoint* e)
{
    for (size_t i = 0; i < e->peers.size(); ) {
        IpcPeer& p = e->peers[i];
        bool gone = false;
        if (p.eof) {
            struct pollfd pf = { p.fd, 0, 0 };
            gone = p.broken || (poll(&pf, 1, 0) > 0 && (pf.revents & (POLLHUP | POLLERR)) != 0);
        }
        if (gone) { close(p.fd); e->peers.erase(e->peers.begin() + (long)i); }
        else i++;
    }
}

size_t ipc_take_dropped(IpcQueue* q)
{
    if (!q->items.empty()) return 0;
    size_t n = q->dropped;
    q->dropped = 0;
    return n;
}

#endif
