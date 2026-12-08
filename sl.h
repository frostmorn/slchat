/* sl.h - minimal Second Life text client: shared types and prototypes.
 * C++11, C-style: plain structs, free functions, no lambdas/std::function. */
#ifndef SL_H
#define SL_H

#include <stdint.h>
#include <stddef.h>
#include <string>
#include <vector>
#include <set>
#include <map>
#include <netinet/in.h>
#include <curl/curl.h>

/* ------------------------------------------------------------------ */
/* basic data                                                          */
/* ------------------------------------------------------------------ */

struct Uuid { uint8_t b[16]; };

Uuid        uuid_zero();
bool        uuid_parse(const char* s, Uuid* out);   /* 8-4-4-4-12 or 32 hex */
std::string uuid_str(const Uuid& u);
bool        uuid_is_zero(const Uuid& u);
bool        uuid_eq(const Uuid& a, const Uuid& b);
Uuid        uuid_xor(const Uuid& a, const Uuid& b);

std::string md5_hex(const void* data, size_t len);
std::string b64_decode(const std::string& s);
std::string lower(std::string s);

/* ------------------------------------------------------------------ */
/* wire buffers (LLUDP bodies are little endian)                       */
/* ------------------------------------------------------------------ */

typedef std::vector<uint8_t> Buf;

void put_u8  (Buf& b, uint8_t v);
void put_u16 (Buf& b, uint16_t v);
void put_u32 (Buf& b, uint32_t v);
void put_u64 (Buf& b, uint64_t v);
void put_f32 (Buf& b, float v);
void put_uuid(Buf& b, const Uuid& u);
void put_vec3(Buf& b, float x, float y, float z);
void put_str1(Buf& b, const std::string& s);   /* 1-byte length, NUL included */
void put_str2(Buf& b, const std::string& s);   /* 2-byte length, NUL included */

struct Rd { const uint8_t* p; size_t n; size_t pos; bool err; };

void        rd_init (Rd* r, const uint8_t* p, size_t n);
uint8_t     rd_u8   (Rd* r);
uint16_t    rd_u16  (Rd* r);
uint32_t    rd_u32  (Rd* r);
uint64_t    rd_u64  (Rd* r);
float       rd_f32  (Rd* r);
Uuid        rd_uuid (Rd* r);
void        rd_vec3 (Rd* r, float v[3]);
void        rd_skip (Rd* r, size_t n);
std::string rd_str1 (Rd* r);
std::string rd_str2 (Rd* r);

bool zero_decode(const uint8_t* src, size_t n, Buf* out);
void zero_encode(const uint8_t* src, size_t n, Buf* out);   /* used by tests */

/* ------------------------------------------------------------------ */
/* message numbers.  key = (frequency << 16) | number                  */
/* values checked against secondlife/master-message-template           */
/* ------------------------------------------------------------------ */
#include "message_template.h"

/* packet header flags */
enum { PF_ZERO = 0x80, PF_RELIABLE = 0x40, PF_RESENT = 0x20, PF_ACK = 0x10 };

/* chat types */
enum { CHAT_WHISPER = 0, CHAT_NORMAL = 1, CHAT_SHOUT = 2,
       CHAT_START = 4, CHAT_STOP = 5, CHAT_DEBUG = 6 };

/* instant message dialogs (subset) */
// https://github.com/megapahit/viewer/blob/6c5f876d68482754c51587083a467d2960595506/indra/llmessage/llinstantmessage.h#L41
enum {
    // default. ID is meaningless, nothing in the binary bucket.
    IM_NOTHING_SPECIAL = 0,

    // pops a messagebox with a single OK button
    IM_MESSAGEBOX = 1,

    // pops a countdown messagebox with a single OK button
    // IM_MESSAGEBOX_COUNTDOWN = 2,

    // You've been invited to join a group.
    // ID is the group id.

    // The binary bucket contains a null terminated string
    // representation of the officer/member status and join cost for
    // the invitee. (bug # 7672) The format is 1 byte for
    // officer/member (O for officer, M for member), and as many bytes
    // as necessary for cost.
    IM_GROUP_INVITATION = 3,

    // Inventory offer.
    // ID is the transaction id
    // Binary bucket is a list of inventory uuid and type.
    IM_INVENTORY_OFFERED = 4,
    IM_INVENTORY_ACCEPTED = 5,
    IM_INVENTORY_DECLINED = 6,

    // Group vote
    // Name is name of person who called vote.
    // ID is vote ID used for internal tracking
    // TODO: _DEPRECATED suffix as part of vote removal - DEV-24856
    IM_GROUP_VOTE = 7,

    // Group message
    // This means that the message is meant for everyone in the
    // agent's group. This will result in a database query to find all
    // participants and start an im session.
    IM_GROUP_MESSAGE_DEPRECATED = 8,

    // Task inventory offer.
    // ID is the transaction id
    // Binary bucket is a (mostly) complete packed inventory item
    IM_TASK_INVENTORY_OFFERED = 9,
    IM_TASK_INVENTORY_ACCEPTED = 10,
    IM_TASK_INVENTORY_DECLINED = 11,

    // Copied as pending, type LL_NOTHING_SPECIAL, for new users
    // used by offline tools
    IM_NEW_USER_DEFAULT = 12,

    //
    // session based messaging - the way that people usually actually
    // communicate with each other.
    //

    // Invite users to a session.
    IM_SESSION_INVITE = 13,

    IM_SESSION_P2P_INVITE = 14,

    // start a session with your gruop
    IM_SESSION_GROUP_START = 15,

    // start a session without a calling card (finder or objects)
    IM_SESSION_CONFERENCE_START = 16,

    // send a message to a session.
    IM_SESSION_SEND = 17,

    // leave a session
    IM_SESSION_LEAVE = 18,

    // an instant message from an object - for differentiation on the
    // viewer, since you can't IM an object yet.
    IM_FROM_TASK = 19,

    // sent an IM to a do not disturb user, this is the auto response
    IM_DO_NOT_DISTURB_AUTO_RESPONSE = 20,

    // Shows the message in the console and chat history
    IM_CONSOLE_AND_CHAT_HISTORY = 21,

    // IM Types used for luring your friends
    IM_LURE_USER = 22,
    IM_LURE_ACCEPTED = 23,
    IM_LURE_DECLINED = 24,
    IM_GODLIKE_LURE_USER = 25,
    IM_TELEPORT_REQUEST = 26,

    // IM that notifie of a new group election.
    // Name is name of person who called vote.
    // ID is election ID used for internal tracking
    IM_GROUP_ELECTION_DEPRECATED = 27,

    // IM to tell the user to go to an URL. Put a text message in the
    // message field, and put the url with a trailing \0 in the binary
    // bucket.
    IM_GOTO_URL = 28,

    // a message generated by a script which we don't want to
    // be sent through e-mail.  Similar to IM_FROM_TASK, but
    // it is shown as an alert on the viewer.
    IM_FROM_TASK_AS_ALERT = 31,

    // IM from group officer to all group members.
    IM_GROUP_NOTICE = 32,
    IM_GROUP_NOTICE_INVENTORY_ACCEPTED = 33,
    IM_GROUP_NOTICE_INVENTORY_DECLINED = 34,

    IM_GROUP_INVITATION_ACCEPT = 35,
    IM_GROUP_INVITATION_DECLINE = 36,

    IM_GROUP_NOTICE_REQUESTED = 37,

    IM_FRIENDSHIP_OFFERED = 38,
    IM_FRIENDSHIP_ACCEPTED = 39,
    IM_FRIENDSHIP_DECLINED_DEPRECATED = 40,

    IM_TYPING_START = 41,
    IM_TYPING_STOP = 42,

    IM_COUNT
};

#define TELEPORT_VIA_LURE 0x04u

/* ------------------------------------------------------------------ */
/* XML / LLSD / XML-RPC                                                */
/* ------------------------------------------------------------------ */

struct XNode {
    std::string        name;
    std::string        text;
    std::vector<XNode> kids;
};

bool        xml_parse(const std::string& s, XNode* root);
std::string xml_escape(const std::string& s);

/* generic value tree, used for both LLSD and XML-RPC */
struct Val {
    enum Type { UNDEF, BOOL, INT, REAL, STR, BIN, ARR, MAP };
    Type                     t;
    bool                     b;
    int64_t                  i;
    double                   r;
    std::string              s;      /* STR (also uuid/date/uri) and BIN */
    std::vector<Val>         vals;   /* ARR items, MAP values */
    std::vector<std::string> keys;   /* MAP keys, parallel to vals */
    Val() : t(UNDEF), b(false), i(0), r(0) {}
};

const Val*  val_get(const Val* m, const char* key);       /* NULL if absent */
const Val*  val_at (const Val* a, size_t idx);
std::string val_str(const Val* v, const char* def = "");
int64_t     val_int(const Val* v, int64_t def = 0);

bool llsd_parse(const std::string& xml, Val* out);
bool xmlrpc_parse_response(const std::string& xml, Val* out, std::string* fault);

/* ------------------------------------------------------------------ */
/* client state                                                        */
/* ------------------------------------------------------------------ */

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

struct Known { Uuid id; std::string name; };
struct Friend { Uuid id; std::string name; bool online; };
struct Landmark {
    std::string name;
    std::string location;
    Uuid        asset_id;
    Uuid        region_id;
    float       pos[3];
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
    int         inv_type;
    Uuid        asset_id;
};
struct RegionAvatar {
    Uuid id;
    std::string name;
    float pos[3];
    double last_seen;
    bool is_new;        // Indicates if notification is sent about appearance
};
struct CrowdCluster {
    float pos[3];
    int count;
    std::vector<std::string> member_names;
};
struct FriendCompare {
    bool operator()(const Friend& a, const Friend& b) const {
        if (a.online != b.online) return a.online > b.online;
        return a.name < b.name;
    }
};

enum TpState { TP_IDLE, TP_MAPLOOKUP, TP_REQUESTED, TP_ARRIVING };

enum AssetType {
    AT_TEXTURE = 0,
    AT_SOUND = 1,
    AT_CALLINGCARD = 2,
    AT_LANDMARK = 3,
    AT_SCRIPT = 4,
    AT_CLOTHING = 5,
    AT_OBJECT = 6,
    AT_NOTECARD = 7,
    AT_CATEGORY = 8,
    AT_LSL_TEXT = 10,
    AT_LSL_BYTECODE = 11,
    AT_TEXTURE_TGA = 12,
    AT_BODYPART = 13,
    AT_SOUND_WAV = 17,
    AT_IMAGE_TGA = 18,
    AT_IMAGE_JPEG = 19,
    AT_ANIMATION = 20,
    AT_GESTURE = 21,
    AT_SIMSTATE = 22,
    AT_LINK = 24,
    AT_LINK_FOLDER = 25,
    AT_SNAPSHOT = 49,
    AT_WAV = 56
};

enum { HK_SEED = 1, HK_EQ = 2, HK_FRIENDS = 3, HK_NAMES = 4, HK_INVENTORY = 5 };

struct HttpReq {
    CURL*        easy;
    curl_slist*  hdrs;
    std::string  body;
    std::string  resp;
    int          kind;
    bool         active;
};

struct Client {
    /* identity, from the login response */
    std::string first, last;
    Uuid        agent_id, session_id, secure_session_id;
    uint32_t    circuit_code;
    uint64_t    login_handle;
    float       pos[3];

    /* circuits: cur is the live one, nxt exists only while teleporting */
    Circuit     cur, nxt;

    /* http side */
    CURLM*      multi;
    HttpReq     seed, eq, friends_req, names_req, inventory_req;
    std::string eq_url;
    std::string names_url;
    std::string inventory_url;
    Uuid        inventory_root_id;
    /* landmark crawl: FetchInventoryDescendents2 only returns the direct children of a folder */
    std::vector<Uuid>     inventory_pending;   /* folders still to request */
    std::set<std::string> inventory_seen;      /* folder ids already queued (loop guard) */
    bool        inventory_in_root;             /* the next reply is the inventory root's */
    bool        inventory_done;                /* a crawl finished, don't redo it per region */
    bool        names_use_ids;
    bool        eq_have_ack;
    int64_t     eq_ack;
    int         eq_fails;
    double      eq_retry_at;

    /* timers */
    double      next_agent_update;
    double      next_resend;

    /* teleport */
    TpState     tp;
    double      tp_deadline;
    std::string tp_name;
    float       tp_pos[3];

    /* chat/IM conveniences */
    Uuid        last_im_from;   bool have_last_im;
    Uuid        last_lure;      bool have_lure;
    std::vector<Known> known;
    std::vector<Friend> friends;
    std::vector<RegionAvatar> region_avatars;
    std::vector<CrowdCluster> crowds;
    size_t      current_crowd_index;
    std::vector<Landmark> landmarks;
    std::map<std::string, InventoryFolder> inventory_folders;
    std::vector<InventoryItem> inventory_items;
    std::string current_inv_path = "/";

    /* pipe input monitor: /tmp/slpipein_<First>_<Last> is a drop box, see client_check_pipe */
    std::string pipe_path;
    std::string pipe_leftover;          /* last line that has no newline yet */
    double      pipe_leftover_at = 0;
    bool        pipe_warned = false;

    /* pending /parcelmedia request (parcel_report_seq 0 = none) */
    int32_t     parcel_seq = 0;                 /* last ParcelPropertiesRequest SequenceID we used */
    int32_t     parcel_report_seq = 0;
    bool        parcel_report_to_chat = false;  /* it was typed as //parcelmedia */
    double      parcel_report_deadline = 0;

    /* pipe output monitor */
    std::string pipe_out_path;
    bool        pipe_out_exists;
    ino_t       pipe_out_inode;
    off_t       pipe_out_offset;

    int         verbose;
    bool        logging_out;
    double      logout_deadline;
    bool        done;
};

extern void (*g_output_cb)(const std::string& line);

/* client.cpp */
std::string get_inventory_item_path(const Client* cl, const InventoryItem& item);
std::string get_inventory_folder_path(const Client* cl, const Uuid& folder_id);
double now_s();
bool   client_login(Client* cl, const std::string& uri, const std::string& user,
                    const std::string& password, const std::string& start,
                    bool agree_tos, const std::string& mfa_token,
                    const std::string& mfa_hash, std::string* reason,
                    std::string* message, std::string* new_mfa_hash);
void   client_connect(Client* cl);
void   client_check_pipe(Client* cl);
void   client_recv(Client* cl, Circuit* c);
void   client_tick(Client* cl);
void   client_command(Client* cl, const std::string& line);
std::vector<std::string> client_complete(Client* cl, const std::string& line, size_t cursor);
void   client_logout(Client* cl);
void   client_shutdown(Client* cl);

#endif
