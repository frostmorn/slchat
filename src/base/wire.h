/* wire.h - LLUDP message bodies: little-endian writers and a bounds-checked reader, zerocoding */
#pragma once

#include "base/uuid.h"

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

typedef std::vector<uint8_t> Buf;

void put_u8  (Buf& b, uint8_t v);
void put_u16 (Buf& b, uint16_t v);
void put_u32 (Buf& b, uint32_t v);
void put_u64 (Buf& b, uint64_t v);
void put_f32 (Buf& b, float v);
void put_uuid(Buf& b, const Uuid& u);
void put_vec3(Buf& b, float x, float y, float z);
void put_str1(Buf& b, const std::string& s);   /* 1-byte length, NUL included */
void put_str2(Buf& b, const std::string& s);   /* 2-byte length, NUL included */

/* A read cursor; once a read runs past the end, err is set and every later read returns 0. */
struct Rd { const uint8_t* p; size_t n; size_t pos; bool err; };

void        rd_init (Rd* r, const uint8_t* p, size_t n);
uint8_t     rd_u8   (Rd* r);
uint16_t    rd_u16  (Rd* r);
uint32_t    rd_u32  (Rd* r);
uint64_t    rd_u64  (Rd* r);
float       rd_f32  (Rd* r);
Uuid        rd_uuid (Rd* r);
void        rd_vec3 (Rd* r, float v[3]);
void        rd_skip (Rd* r, size_t n);
std::string rd_str1 (Rd* r);
std::string rd_str2 (Rd* r);

/* zerocoding: a run of N zero bytes (1..255) becomes 00 N.  Only decoding is needed: the client
 * never sends zerocoded packets. */
bool zero_decode(const uint8_t* src, size_t n, Buf* out);
