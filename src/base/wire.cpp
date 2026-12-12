#include "base/wire.h"

#include <string.h>

/* ================================================================== */
/* buffer writers / readers                                            */
/* ================================================================== */

void put_u8 (Buf& b, uint8_t v)  { b.push_back(v); }
void put_u16(Buf& b, uint16_t v) { b.push_back(v & 0xff); b.push_back(v >> 8); }
void put_u32(Buf& b, uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((v >> (8 * i)) & 0xff); }
void put_u64(Buf& b, uint64_t v) { for (int i = 0; i < 8; i++) b.push_back((uint8_t)(v >> (8 * i))); }

void put_f32(Buf& b, float v)
{
    uint32_t u;
    memcpy(&u, &v, 4);
    put_u32(b, u);
}

void put_uuid(Buf& b, const Uuid& u) { b.insert(b.end(), u.b, u.b + 16); }

void put_vec3(Buf& b, float x, float y, float z)
{
    put_f32(b, x); put_f32(b, y); put_f32(b, z);
}

void put_str1(Buf& b, const std::string& s)
{
    size_t n = s.size();
    if (n > 254) n = 254;
    put_u8(b, (uint8_t)(n + 1));
    b.insert(b.end(), s.begin(), s.begin() + n);
    b.push_back(0);
}

void put_str2(Buf& b, const std::string& s)
{
    size_t n = s.size();
    if (n > 65534) n = 65534;
    put_u16(b, (uint16_t)(n + 1));
    b.insert(b.end(), s.begin(), s.begin() + n);
    b.push_back(0);
}

void rd_init(Rd* r, const uint8_t* p, size_t n) { r->p = p; r->n = n; r->pos = 0; r->err = false; }

static bool rd_need(Rd* r, size_t k)
{
    if (r->err || r->n - r->pos < k) { r->err = true; return false; }
    return true;
}

void rd_skip(Rd* r, size_t k) { if (rd_need(r, k)) r->pos += k; }

uint8_t rd_u8(Rd* r)
{
    if (!rd_need(r, 1)) return 0;
    return r->p[r->pos++];
}

uint16_t rd_u16(Rd* r)
{
    if (!rd_need(r, 2)) return 0;
    uint16_t v = (uint16_t)(r->p[r->pos] | (r->p[r->pos + 1] << 8));
    r->pos += 2;
    return v;
}

uint32_t rd_u32(Rd* r)
{
    if (!rd_need(r, 4)) return 0;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= (uint32_t)r->p[r->pos + i] << (8 * i);
    r->pos += 4;
    return v;
}

uint64_t rd_u64(Rd* r)
{
    if (!rd_need(r, 8)) return 0;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)r->p[r->pos + i] << (8 * i);
    r->pos += 8;
    return v;
}

float rd_f32(Rd* r)
{
    uint32_t u = rd_u32(r);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

Uuid rd_uuid(Rd* r)
{
    Uuid u = uuid_zero();
    if (rd_need(r, 16)) { memcpy(u.b, r->p + r->pos, 16); r->pos += 16; }
    return u;
}

void rd_vec3(Rd* r, float v[3]) { v[0] = rd_f32(r); v[1] = rd_f32(r); v[2] = rd_f32(r); }

static std::string rd_bytes_str(Rd* r, size_t n)
{
    std::string s;
    if (rd_need(r, n)) {
        s.assign((const char*)r->p + r->pos, n);
        r->pos += n;
    }
    while (!s.empty() && s[s.size() - 1] == 0) s.erase(s.size() - 1);
    return s;
}

std::string rd_str1(Rd* r) { size_t n = rd_u8(r);  return rd_bytes_str(r, n); }
std::string rd_str2(Rd* r) { size_t n = rd_u16(r); return rd_bytes_str(r, n); }

/* ================================================================== */
/* zerocoding: a run of N zero bytes (1..255) becomes 00 N             */
/* ================================================================== */

bool zero_decode(const uint8_t* src, size_t n, Buf* out)
{
    out->clear();
    for (size_t i = 0; i < n; i++) {
        if (src[i] != 0) { out->push_back(src[i]); continue; }
        if (i + 1 >= n) return false;
        out->insert(out->end(), src[i + 1], 0);
        i++;
        if (out->size() > 65536) return false;
    }
    return true;
}
