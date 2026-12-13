/* ipc.h - companion channels (only with SL_ENABLE_IPC).
 *
 * Every script launch gets a channel of its own - two named pipes and a Unix socket - and there is
 * one general channel for automation started outside the client.  Channels do not see each other:
 * each has its own input queue and command context, and the output of its commands comes back to it
 * alone.  What happens to the avatar (chat, IMs, teleports, ...) is told to all of them. */
#pragma once
#ifdef SL_ENABLE_IPC

#include "session/client.h"

#include <sys/types.h>

struct IpcChannel;

void ipc_start(Client* cl);                /* the general channel; call after pipes_start() */
void ipc_tick(Client* cl);                 /* read, run and write; call from the main loop */
void ipc_notify_shutdown(Client* cl, const char* reason);   /* tell companions, once */
bool ipc_script_connected(const Client* cl);                /* is a running script on its socket? */
void ipc_stop(Client* cl);                 /* close and unlink everything */

/* the channel of one script launch */
IpcChannel* ipc_script_open(Client* cl, const std::string& script);    /* NULL: said why */
void ipc_script_paths(const IpcChannel* ch, std::string* pipe_in, std::string* pipe_out,
                      std::string* socket);
void ipc_script_started(IpcChannel* ch, pid_t pid);
void ipc_script_failed(Client* cl, IpcChannel* ch);                    /* it did not start */
void ipc_script_ended(Client* cl, pid_t pid);                          /* closed once drained */

void cmd_ipc(Client* cl, const std::string& arg);
std::vector<std::string> complete_ipc(Client* cl, const std::string& prefix);

#endif
