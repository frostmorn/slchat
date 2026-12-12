#include "proto/protocol.h"

#include <stddef.h>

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
