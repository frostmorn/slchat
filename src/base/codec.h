/* codec.h - md5 and base64 */
#pragma once

#include <stddef.h>
#include <string>

std::string md5_hex(const void* data, size_t len);
std::string b64_decode(const std::string& s);
std::string b64_encode(const std::string& s);
