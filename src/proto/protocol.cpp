#include "proto/protocol.h"

#include <ctype.h>
#include <stddef.h>
#include <stdlib.h>

struct AssetTypeMapping {
    int type;
    const char* name;
};

static const AssetTypeMapping G_ASSET_TYPES[] = {
    {AT_TEXTURE, "texture"},
    {AT_SOUND, "sound"},
    {AT_CALLINGCARD, "callingcard"},
    {AT_LANDMARK, "landmark"},
    {AT_SCRIPT, "script"},
    {AT_CLOTHING, "clothing"},
    {AT_OBJECT, "object"},
    {AT_NOTECARD, "notecard"},
    {AT_CATEGORY, "category"},
    {AT_LSL_TEXT, "lsltext"},
    {AT_LSL_BYTECODE, "lslbytecode"},
    {AT_TEXTURE_TGA, "texture_tga"},
    {AT_BODYPART, "bodypart"},
    {AT_SOUND_WAV, "sound_wav"},
    {AT_IMAGE_TGA, "image_tga"},
    {AT_IMAGE_JPEG, "image_jpeg"},
    {AT_ANIMATION, "animation"},
    {AT_GESTURE, "gesture"},
    {AT_SIMSTATE, "simstate"},
    {AT_LINK, "link"},
    {AT_LINK_FOLDER, "link_folder"},
    {AT_SNAPSHOT, "snapshot"},
    {AT_WAV, "wav"}
};

const char* asset_type_name(int type)
{
    for (size_t i = 0; i < sizeof(G_ASSET_TYPES) / sizeof(G_ASSET_TYPES[0]); i++) {
        if (G_ASSET_TYPES[i].type == type) {
            return G_ASSET_TYPES[i].name;
        }
    }
    return "unknown";
}

/* ---- attachment points ---------------------------------------------------------------------- */

struct AttachmentPointMapping {
    int id;
    const char* name;
};

/* the first name of an id is its canonical one; later ones are spellings that also work */
static const AttachmentPointMapping G_ATTACHMENT_POINTS[] = {
    {1, "chest"}, {2, "skull"}, {2, "head"}, {3, "left_shoulder"}, {4, "right_shoulder"},
    {5, "left_hand"}, {6, "right_hand"}, {7, "left_foot"}, {8, "right_foot"}, {9, "spine"},
    {9, "back"}, {10, "pelvis"}, {11, "mouth"}, {12, "chin"}, {13, "left_ear"}, {14, "right_ear"},
    {15, "left_eye"}, {16, "right_eye"}, {17, "nose"}, {18, "right_upper_arm"}, {19, "right_forearm"},
    {20, "left_upper_arm"}, {21, "left_forearm"}, {22, "right_hip"}, {23, "right_upper_leg"},
    {24, "right_lower_leg"}, {25, "left_hip"}, {26, "left_upper_leg"}, {27, "left_lower_leg"},
    {28, "stomach"}, {29, "left_pec"}, {30, "right_pec"}, {31, "hud_center_2"}, {32, "hud_top_right"},
    {33, "hud_top"}, {34, "hud_top_left"}, {35, "hud_center_1"}, {36, "hud_bottom_left"},
    {37, "hud_bottom"}, {38, "hud_bottom_right"}, {39, "neck"}, {40, "avatar_center"},
    {41, "left_ring_finger"}, {42, "right_ring_finger"}, {43, "tail_base"}, {44, "tail_tip"},
    {45, "left_wing"}, {46, "right_wing"}, {47, "jaw"}, {48, "alt_left_ear"}, {49, "alt_right_ear"},
    {50, "alt_left_eye"}, {51, "alt_right_eye"}, {52, "tongue"}, {53, "groin"},
    {54, "left_hind_foot"}, {55, "right_hind_foot"}
};
static const int MAX_ATTACHMENT_POINT = 55;

/* "Left Hand", "left-hand" -> "left_hand" */
static std::string point_key(const std::string& s)
{
    std::string k;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        k += (c == ' ' || c == '-') ? '_' : (char)tolower((unsigned char)c);
    }
    return k;
}

int attachment_point_by_name(const std::string& name)
{
    std::string k = point_key(name);
    if (k.empty()) return -1;
    char* end = NULL;
    long n = strtol(k.c_str(), &end, 10);
    if (*end == 0) return n >= 1 && n <= MAX_ATTACHMENT_POINT ? (int)n : -1;
    for (size_t i = 0; i < sizeof(G_ATTACHMENT_POINTS) / sizeof(G_ATTACHMENT_POINTS[0]); i++)
        if (k == G_ATTACHMENT_POINTS[i].name) return G_ATTACHMENT_POINTS[i].id;
    return -1;
}

const char* attachment_point_name(int id)
{
    for (size_t i = 0; i < sizeof(G_ATTACHMENT_POINTS) / sizeof(G_ATTACHMENT_POINTS[0]); i++)
        if (G_ATTACHMENT_POINTS[i].id == id) return G_ATTACHMENT_POINTS[i].name;
    return "unknown";
}

std::vector<std::string> attachment_point_names()
{
    std::vector<std::string> names;
    for (size_t i = 0; i < sizeof(G_ATTACHMENT_POINTS) / sizeof(G_ATTACHMENT_POINTS[0]); i++)
        if (i == 0 || G_ATTACHMENT_POINTS[i].id != G_ATTACHMENT_POINTS[i - 1].id) names.push_back(G_ATTACHMENT_POINTS[i].name);
    return names;
}

/* ---- prims ------------------------------------------------------------------------------------ */

/* path curves: 0x10 line, 0x20 circle.  profile curves: 0 circle, 1 square, 3 equilateral triangle,
 * 5 half circle.  PathScaleY 100 is "no hole", 175 a hole of 0.25 (what the viewer gives a torus). */
static const PrimShape G_PRIM_SHAPES[] = {
    {"box",      0x10, 1, 100},
    {"cylinder", 0x10, 0, 100},
    {"prism",    0x10, 3, 100},
    {"sphere",   0x20, 5, 100},
    {"torus",    0x20, 0, 175},
    {"tube",     0x20, 1, 175},
    {"ring",     0x20, 3, 175}
};

struct MaterialMapping {
    int material;
    const char* name;
};

static const MaterialMapping G_MATERIALS[] = {
    {MAT_STONE, "stone"}, {MAT_METAL, "metal"}, {MAT_GLASS, "glass"}, {MAT_WOOD, "wood"},
    {MAT_FLESH, "flesh"}, {MAT_PLASTIC, "plastic"}, {MAT_RUBBER, "rubber"}, {MAT_LIGHT, "light"}
};

bool prim_shape_by_name(const std::string& name, PrimShape* out)
{
    std::string k = point_key(name);
    for (size_t i = 0; i < sizeof(G_PRIM_SHAPES) / sizeof(G_PRIM_SHAPES[0]); i++) {
        if (k == G_PRIM_SHAPES[i].name) { *out = G_PRIM_SHAPES[i]; return true; }
    }
    return false;
}

int material_by_name(const std::string& name)
{
    std::string k = point_key(name);
    for (size_t i = 0; i < sizeof(G_MATERIALS) / sizeof(G_MATERIALS[0]); i++)
        if (k == G_MATERIALS[i].name) return G_MATERIALS[i].material;
    return -1;
}

std::vector<std::string> prim_shape_names()
{
    std::vector<std::string> names;
    for (size_t i = 0; i < sizeof(G_PRIM_SHAPES) / sizeof(G_PRIM_SHAPES[0]); i++) names.push_back(G_PRIM_SHAPES[i].name);
    return names;
}

std::vector<std::string> material_names()
{
    std::vector<std::string> names;
    for (size_t i = 0; i < sizeof(G_MATERIALS) / sizeof(G_MATERIALS[0]); i++) names.push_back(G_MATERIALS[i].name);
    return names;
}
