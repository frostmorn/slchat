#include "base/uuid.h"

#include <stdio.h>
#include <string.h>

Uuid uuid_zero() { Uuid u; memset(u.b, 0, 16); return u; }

bool uuid_is_zero(const Uuid& u)
{
    for (int i = 0; i < 16; i++) if (u.b[i]) return false;
    return true;
}

bool uuid_eq(const Uuid& a, const Uuid& b) { return memcmp(a.b, b.b, 16) == 0; }

Uuid uuid_xor(const Uuid& a, const Uuid& b)
{
    Uuid r;
    for (int i = 0; i < 16; i++) r.b[i] = a.b[i] ^ b.b[i];
    return r;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool uuid_parse(const char* s, Uuid* out)
{
    int n = 0;
    Uuid u = uuid_zero();
    for (; *s; s++) {
        if (*s == '-') continue;
        int v = hexval((unsigned char)*s);
        if (v < 0 || n >= 32) return false;
        if (n % 2 == 0) u.b[n / 2] = (uint8_t)(v << 4);
        else            u.b[n / 2] |= (uint8_t)v;
        n++;
    }
    if (n != 32) return false;
    *out = u;
    return true;
}

std::string uuid_str(const Uuid& u)
{
    char t[40];
    snprintf(t, sizeof t,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             u.b[0], u.b[1], u.b[2], u.b[3], u.b[4], u.b[5], u.b[6], u.b[7],
             u.b[8], u.b[9], u.b[10], u.b[11], u.b[12], u.b[13], u.b[14], u.b[15]);
    return t;
}

bool uuid_in(const std::vector<Uuid>& v, const Uuid& id)
{
    for (size_t i = 0; i < v.size(); i++) if (uuid_eq(v[i], id)) return true;
    return false;
}
