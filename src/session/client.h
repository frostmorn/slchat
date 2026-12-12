/* client.h - the state of one session, and the small record types it holds.
 *
 * Client is the blackboard the other modules work on: each module owns its own group of fields
 * (marked below) and the functions that change them.  Nothing here calls anything. */
#pragma once

#include "base/output.h"
#include "base/uuid.h"
#include "proto/circuit.h"
#include "proto/http.h"

#include <map>
#include <set>
#include <stdint.h>
#include <string>
#include <sys/types.h>
#include <vector>

/* ---- records ------------------------------------------------------------------------------- */

struct Known { Uuid id; std::string name; };                          /* a name we have learned */
struct Friend { Uuid id; std::string name; bool online; };
struct Landmark {
    std::string name;
    std::string location;       /* "Region/x/y/z", or the asset id of an inventory landmark */
    Uuid        asset_id;       /* zero unless it came from the inventory */
};
struct InventoryFolder {
    Uuid        id;
    Uuid        parent_id;
    std::string name;
};
struct InventoryItem {
    Uuid        id;
    Uuid        folder_id;
    std::string name;
    int         type;
    Uuid        asset_id;
};
struct RegionAvatar {
    Uuid id;
    std::string name;
    float pos[3];
    bool is_new;        /* no notification about its appearance has been shown yet */
};
struct CrowdCluster {
    float pos[3];
    int count;
    std::vector<std::string> member_names;
};
struct RunningScript {
    pid_t       pid;
    std::string name;
    std::string args;
    std::string launch_time;     /* HH:MM:SS, local time */
    bool        term_sent = false;   /* SIGTERM already sent: the next kill is SIGKILL */
};

/* friends list order: online first, then by name */
struct FriendCompare {
    bool operator()(const Friend& a, const Friend& b) const {
        if (a.online != b.online) return a.online > b.online;
        return a.name < b.name;
    }
};

enum TpState { TP_IDLE, TP_MAPLOOKUP, TP_REQUESTED, TP_ARRIVING };

/* ---- the session ----------------------------------------------------------------------------- */

struct Client {
    /* identity, from the login response (login) */
    std::string first, last;
    Uuid        agent_id = Uuid(), session_id = Uuid(), secure_session_id = Uuid();
    uint32_t    circuit_code = 0;
    float       pos[3] = { 0, 0, 0 };

    /* circuits: cur is the live one, nxt exists only while teleporting (circuit, teleport) */
    Circuit     cur = Circuit(), nxt = Circuit();

    /* capabilities over http (caps, inv) */
    Http        http = Http();
    HttpReq     seed = HttpReq(), eq = HttpReq(), friends_req = HttpReq(), names_req = HttpReq(), inventory_req = HttpReq();
    std::string eq_url;
    std::string names_url;
    std::string inventory_url;
    Uuid        inventory_root_id = Uuid();
    /* landmark crawl: FetchInventoryDescendents2 only returns the direct children of a folder */
    std::vector<Uuid>     inventory_pending;   /* folders still to request */
    std::set<std::string> inventory_seen;      /* folder ids already queued (loop guard) */
    bool        inventory_done = false;        /* a crawl finished, don't redo it per region */
    bool        names_use_ids = false;
    bool        eq_have_ack = false;
    int64_t     eq_ack = 0;
    int         eq_fails = 0;
    double      eq_retry_at = 0;

    /* timers (core) */
    double      next_agent_update = 0;
    double      next_resend = 0;

    /* teleport (teleport) */
    TpState     tp = TP_IDLE;
    double      tp_deadline = 0;
    std::string tp_name;
    float       tp_pos[3] = { 0, 0, 0 };

    /* chat/IM conveniences (recv, cmd) */
    Uuid        last_im_from = Uuid();   bool have_last_im = false;
    Uuid        last_lure = Uuid();      bool have_lure = false;

    /* people (people) */
    std::vector<Known> known;
    std::vector<Friend> friends;
    std::vector<RegionAvatar> region_avatars;
    std::vector<CrowdCluster> crowds;
    size_t      current_crowd_index = 0;

    /* landmarks (landmarks) and inventory (inv) */
    std::vector<Landmark> landmarks;
    std::map<std::string, InventoryFolder> inventory_folders;
    std::vector<InventoryItem> inventory_items;
    std::string current_inv_path = "/";

    /* scripts (scripts) */
    std::vector<std::string> available_scripts;
    std::vector<RunningScript> running_scripts;

    /* pipe input monitor: /tmp/slpipein_<First>_<Last> is a drop box, see pipes.cpp */
    std::string pipe_path;
    std::string pipe_leftover;          /* last line that has no newline yet */
    double      pipe_leftover_at = 0;
    bool        pipe_warned = false;
    std::string pipe_out_path;          /* pipe output monitor: everything said is appended here */

    /* pending /parcelmedia request (parcel_report_seq 0 = none) (parcel) */
    int32_t     parcel_seq = 0;                 /* last ParcelPropertiesRequest SequenceID we used */
    int32_t     parcel_report_seq = 0;
    bool        parcel_report_to_chat = false;  /* it was typed as //parcelmedia */
    double      parcel_report_deadline = 0;

    int         verbose = 0;
    bool        logging_out = false;
    double      logout_deadline = 0;
    bool        done = false;
};

/* a line of the verbose protocol log, if -v */
#define VLOG(cl, ...) do { if ((cl)->verbose) vlog(__VA_ARGS__); } while (0)
