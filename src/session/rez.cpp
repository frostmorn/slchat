#include "session/rez.h"

#include "proto/protocol.h"
#include "session/send.h"

#include <string.h>

PrimSpec prim_spec(const PrimShape& shape)
{
    PrimSpec spec;
    spec.shape = shape;
    spec.material = MAT_WOOD;
    spec.scale[0] = spec.scale[1] = spec.scale[2] = 0.5f;
    return spec;
}

void rez_default_position(const Client* cl, float pos[3])
{
    memcpy(pos, cl->pos, 3 * sizeof(float));
    pos[0] += pos[0] + 2.0f > 254.0f ? -2.0f : 2.0f;
}

/* The sum of the words of an id, as the viewer's LLUUID::getCRC32 has it. */
static uint32_t uuid_crc(const Uuid& u)
{
    uint32_t crc = 0;
    for (int i = 0; i < 4; i++)
        crc += (uint32_t)u.b[i * 4] | (uint32_t)u.b[i * 4 + 1] << 8 | (uint32_t)u.b[i * 4 + 2] << 16 | (uint32_t)u.b[i * 4 + 3] << 24;
    return crc;
}

/* What the viewer puts in RezObject's CRC (the sim has the item itself, so this is a courtesy). */
static uint32_t item_crc(const InventoryItem& it)
{
    uint32_t crc = 0;
    crc += uuid_crc(it.asset_id) + uuid_crc(it.folder_id) + uuid_crc(it.id);
    crc += uuid_crc(it.creator_id) + uuid_crc(it.owner_id) + uuid_crc(it.group_id);
    crc += it.owner_mask + it.next_owner_mask + it.everyone_mask + it.group_mask;
    crc += it.flags + (uint32_t)it.inv_type + (uint32_t)it.type + (uint32_t)it.created_at;
    crc += (uint32_t)it.sale_price + (uint32_t)it.sale_type * 0x07073096u;
    return crc;
}

/* RayStart = RayEnd = where, with the raycast bypassed: the sim puts the object exactly there
 * instead of searching for ground or an object along the ray. */
static void put_placement(Buf& b, const float pos[3])
{
    put_u8(b, 1);                                       /* BypassRaycast */
    put_vec3(b, pos[0], pos[1], pos[2]);                /* RayStart */
    put_vec3(b, pos[0], pos[1], pos[2]);                /* RayEnd */
    put_uuid(b, uuid_zero());                           /* RayTargetID */
    put_u8(b, 0);                                       /* RayEndIsIntersection */
}

void send_rez_item(Client* cl, const InventoryItem& it, const float pos[3])
{
    Buf b;
    agent_block(cl, b);
    put_uuid(b, uuid_zero());                           /* AgentData.GroupID: none */

    /* RezData */
    put_uuid(b, uuid_zero());                           /* FromTaskID: from our inventory, not from an object's */
    put_u8(b, 1);                                       /* BypassRaycast, see put_placement */
    put_vec3(b, pos[0], pos[1], pos[2]);
    put_vec3(b, pos[0], pos[1], pos[2]);
    put_uuid(b, uuid_zero());
    put_u8(b, 0);
    put_u8(b, 0);                                       /* RezSelected */
    put_u8(b, (it.owner_mask & PERM_COPY) ? 0 : 1);     /* RemoveItem: a no-copy object leaves the inventory */
    put_u32(b, it.flags);
    put_u32(b, it.group_mask);
    put_u32(b, it.everyone_mask);
    put_u32(b, it.next_owner_mask);

    /* InventoryData: the item as we know it */
    put_uuid(b, it.id);
    put_uuid(b, it.folder_id);
    put_uuid(b, it.creator_id);
    put_uuid(b, uuid_is_zero(it.owner_id) ? cl->agent_id : it.owner_id);
    put_uuid(b, it.group_id);
    put_u32(b, it.base_mask);
    put_u32(b, it.owner_mask);
    put_u32(b, it.group_mask);
    put_u32(b, it.everyone_mask);
    put_u32(b, it.next_owner_mask);
    put_u8(b, 0);                                       /* GroupOwned */
    put_uuid(b, uuid_zero());                           /* TransactionID */
    put_u8(b, (uint8_t)it.type);
    put_u8(b, (uint8_t)it.inv_type);
    put_u32(b, it.flags);
    put_u8(b, (uint8_t)it.sale_type);
    put_u32(b, (uint32_t)it.sale_price);
    put_str1(b, it.name);
    put_str1(b, it.desc);
    put_u32(b, (uint32_t)it.created_at);
    put_u32(b, item_crc(it));
    send_msg(&cl->cur, MSG_RezObject, b, true);
}

void send_rez_prim(Client* cl, const PrimSpec& spec, const float pos[3])
{
    Buf b;
    agent_block(cl, b);
    put_uuid(b, uuid_zero());                           /* GroupID: none */

    /* ObjectData */
    put_u8(b, PCODE_PRIM);
    put_u8(b, (uint8_t)spec.material);
    put_u32(b, 0);                                      /* AddFlags: not selected, no physics */
    put_u8(b, spec.shape.path_curve);
    put_u8(b, spec.shape.profile_curve);
    put_u16(b, 0);                                      /* PathBegin: uncut */
    put_u16(b, 0);                                      /* PathEnd: (1 - end) is what goes on the wire */
    put_u8(b, 100);                                     /* PathScaleX: 100 = 1.0, no taper */
    put_u8(b, spec.shape.path_scale_y);
    put_u8(b, 0);                                       /* PathShearX */
    put_u8(b, 0);                                       /* PathShearY */
    put_u8(b, 0);                                       /* PathTwist */
    put_u8(b, 0);                                       /* PathTwistBegin */
    put_u8(b, 0);                                       /* PathRadiusOffset */
    put_u8(b, 0);                                       /* PathTaperX */
    put_u8(b, 0);                                       /* PathTaperY */
    put_u8(b, 0);                                       /* PathRevolutions: 1.0 */
    put_u8(b, 0);                                       /* PathSkew */
    put_u16(b, 0);                                      /* ProfileBegin */
    put_u16(b, 0);                                      /* ProfileEnd */
    put_u16(b, 0);                                      /* ProfileHollow: solid */
    put_placement(b, pos);
    put_vec3(b, spec.scale[0], spec.scale[1], spec.scale[2]);
    put_f32(b, 0); put_f32(b, 0); put_f32(b, 0);        /* Rotation: identity (x y z; w follows from them) */
    put_u8(b, 0);                                       /* State */
    send_msg(&cl->cur, MSG_ObjectAdd, b, true);
}
