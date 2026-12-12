/* uuid.h - the 128-bit id of the protocol */
#pragma once

#include <stdint.h>
#include <string>
#include <vector>

struct Uuid { uint8_t b[16]; };

Uuid        uuid_zero();
bool        uuid_parse(const char* s, Uuid* out);   /* 8-4-4-4-12 or 32 hex */
std::string uuid_str(const Uuid& u);
bool        uuid_is_zero(const Uuid& u);
bool        uuid_eq(const Uuid& a, const Uuid& b);
Uuid        uuid_xor(const Uuid& a, const Uuid& b);

/* The element of v whose `id` member is id, or NULL.  Works for every record that has a Uuid id. */
template <class T> T* find_by_id(std::vector<T>& v, const Uuid& id)
{
    for (size_t i = 0; i < v.size(); i++) if (uuid_eq(v[i].id, id)) return &v[i];
    return NULL;
}
template <class T> const T* find_by_id(const std::vector<T>& v, const Uuid& id)
{
    for (size_t i = 0; i < v.size(); i++) if (uuid_eq(v[i].id, id)) return &v[i];
    return NULL;
}

bool uuid_in(const std::vector<Uuid>& v, const Uuid& id);          /* is id one of them */
