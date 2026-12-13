/* json.h - JSON to and from the value tree (Val) that LLSD also uses */
#pragma once

#include "base/llsd.h"

#include <string>

/* The whole of `text` must be one JSON value (at most 32 levels deep).  Numbers without '.' or an
 * exponent become INT, null becomes UNDEF. */
bool json_parse(const std::string& text, Val* out);

/* One line, always valid UTF-8 (bytes that are not become U+FFFD).  BIN is written as base64. */
std::string json_write(const Val& v);
