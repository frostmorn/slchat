#include "session/parcel.h"

#include "base/util.h"
#include "session/send.h"

#include <math.h>

/* ---- /parcelmedia ---------------------------------------------------------------------------- */

/* Say a /parcelmedia answer where the command was typed: the terminal, or local chat for //parcelmedia
 * (the answer comes later, so the synchronous output capture of // cannot be used for it). */
void parcel_say(Client* cl, const std::vector<std::string>& lines)
{
    if (!cl->parcel_report_to_chat) {
        for (size_t i = 0; i < lines.size(); i++) say_line("%s", lines[i].c_str());
        return;
    }
    send_chat_lines(cl, lines);
}

/* Ask the sim which parcel covers the avatar, the way the viewer does: the 4 m cell around the
 * position, SnapSelection off.  The sim echoes our own positive SequenceID, which tells the answer
 * apart from selection/hover/collision replies (negative ids) and from pushed updates. */
int32_t send_parcel_request(Client* cl)
{
    float x = cl->pos[0] < 0 ? 0 : cl->pos[0];
    float y = cl->pos[1] < 0 ? 0 : cl->pos[1];
    float west = 4.0f * floorf(x / 4.0f), south = 4.0f * floorf(y / 4.0f);
    int32_t seq = ++cl->parcel_seq;
    Buf b;
    agent_block(cl, b);
    put_u32(b, (uint32_t)seq);
    put_f32(b, west);
    put_f32(b, south);
    put_f32(b, west + 4.0f);
    put_f32(b, south + 4.0f);
    put_u8(b, 0);                                       /* SnapSelection */
    send_msg(&cl->cur, MSG_ParcelPropertiesRequest, b, true);
    return seq;
}

/* ParcelProperties, from UDP (OpenSim, old sims) or from the event queue (main grid). */
void on_parcel_properties(Client* cl, int32_t result, int32_t seq, int32_t local_id, uint32_t flags,
                          const std::string& name, const std::string& music, const std::string& media)
{
    /* negative SequenceIDs answer selections, hovering and collisions; the others are about us */
    if (result >= 0 && seq >= 0) {
        cl->parcel_local_id = local_id;
        cl->parcel_flags = flags;
        cl->parcel_region = cl->cur.handle;
    }
    if (cl->parcel_report_seq == 0 || seq != cl->parcel_report_seq) return;
    cl->parcel_report_seq = 0;
    std::vector<std::string> lines;
    if (result < 0) {                                   /* PARCEL_RESULT_NO_DATA */
        lines.push_back("* no parcel data for this position");
    } else {
        lines.push_back("* parcel: " + clean(name));
        lines.push_back("* media url: " + (media.empty() ? std::string("(none)") : clean(media)));
        lines.push_back("* music url: " + (music.empty() ? std::string("(none)") : clean(music)));
    }
    parcel_say(cl, lines);
}
