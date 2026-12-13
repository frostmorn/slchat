#include "base/codec.h"

#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>

/* ================================================================== */
/* MD5 (RFC 1321)                                                      */
/* ================================================================== */

static uint32_t rol32(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

std::string md5_hex(const void* data, size_t len)
{
    static const int S[64] = {
        7,12,17,22, 7,12,17,22, 7,12,17,22, 7,12,17,22,
        5, 9,14,20, 5, 9,14,20, 5, 9,14,20, 5, 9,14,20,
        4,11,16,23, 4,11,16,23, 4,11,16,23, 4,11,16,23,
        6,10,15,21, 6,10,15,21, 6,10,15,21, 6,10,15,21 };
    uint32_t K[64];
    for (int i = 0; i < 64; i++)
        K[i] = (uint32_t)(4294967296.0 * fabs(sin((double)(i + 1))));

    uint32_t a0 = 0x67452301u, b0 = 0xefcdab89u, c0 = 0x98badcfeu, d0 = 0x10325476u;

    std::vector<uint8_t> m((const uint8_t*)data, (const uint8_t*)data + len);
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) m.push_back((uint8_t)(bits >> (8 * i)));

    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t M[16];
        for (int j = 0; j < 16; j++)
            M[j] = (uint32_t)m[off + 4*j]         | ((uint32_t)m[off + 4*j + 1] << 8) |
                   ((uint32_t)m[off + 4*j + 2] << 16) | ((uint32_t)m[off + 4*j + 3] << 24);
        uint32_t A = a0, B = b0, C = c0, D = d0;
        for (int i = 0; i < 64; i++) {
            uint32_t F; int g;
            if (i < 16)      { F = (B & C) | (~B & D); g = i; }
            else if (i < 32) { F = (D & B) | (~D & C); g = (5 * i + 1) % 16; }
            else if (i < 48) { F = B ^ C ^ D;          g = (3 * i + 5) % 16; }
            else             { F = C ^ (B | ~D);       g = (7 * i) % 16; }
            F = F + A + K[i] + M[g];
            A = D; D = C; C = B;
            B = B + rol32(F, S[i]);
        }
        a0 += A; b0 += B; c0 += C; d0 += D;
    }

    uint32_t w[4] = { a0, b0, c0, d0 };
    char out[33];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            sprintf(out + i * 8 + j * 2, "%02x", (unsigned)((w[i] >> (8 * j)) & 0xff));
    return std::string(out, 32);
}

/* ================================================================== */
/* base64                                                              */
/* ================================================================== */

std::string b64_decode(const std::string& s)
{
    std::string out;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < s.size(); i++) {
        int c = (unsigned char)s[i], v;
        if      (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else continue;                       /* '=' and whitespace */
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((char)((acc >> bits) & 0xff));
        }
    }
    return out;
}

std::string b64_encode(const std::string& s)
{
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < s.size(); i += 3) {
        size_t left = s.size() - i;
        uint32_t v = (uint32_t)(unsigned char)s[i] << 16;
        if (left > 1) v |= (uint32_t)(unsigned char)s[i + 1] << 8;
        if (left > 2) v |= (uint32_t)(unsigned char)s[i + 2];
        out += tab[(v >> 18) & 63];
        out += tab[(v >> 12) & 63];
        out += left > 1 ? tab[(v >> 6) & 63] : '=';
        out += left > 2 ? tab[v & 63] : '=';
    }
    return out;
}
