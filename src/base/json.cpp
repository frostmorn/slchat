#include "base/json.h"

#include "base/codec.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- writing --------------------------------------------------------------------------------- */

/* the length of the valid UTF-8 sequence at s[i], 0 when there is none */
static size_t utf8_len(const std::string& s, size_t i)
{
    unsigned char c = (unsigned char)s[i];
    size_t n;
    unsigned long cp, min;
    if      (c < 0x80)           return 1;
    else if ((c & 0xE0) == 0xC0) { n = 2; cp = c & 0x1F; min = 0x80; }
    else if ((c & 0xF0) == 0xE0) { n = 3; cp = c & 0x0F; min = 0x800; }
    else if ((c & 0xF8) == 0xF0) { n = 4; cp = c & 0x07; min = 0x10000; }
    else return 0;
    if (i + n > s.size()) return 0;
    for (size_t k = 1; k < n; k++) {
        unsigned char d = (unsigned char)s[i + k];
        if ((d & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (d & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    return n;
}

static void write_string(const std::string& s, std::string* o)
{
    *o += '"';
    for (size_t i = 0; i < s.size(); ) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { *o += '\\'; *o += (char)c; i++; }
        else if (c == '\n') { *o += "\\n"; i++; }
        else if (c == '\r') { *o += "\\r"; i++; }
        else if (c == '\t') { *o += "\\t"; i++; }
        else if (c < 0x20 || c == 0x7f) {
            char t[8];
            snprintf(t, sizeof t, "\\u%04x", c);
            *o += t;
            i++;
        } else {
            size_t n = utf8_len(s, i);
            if (n == 0) { *o += "\xEF\xBF\xBD"; i++; }
            else        { o->append(s, i, n); i += n; }
        }
    }
    *o += '"';
}

static void write_value(const Val& v, std::string* o)
{
    char t[64];
    switch (v.t) {
    case Val::UNDEF: *o += "null"; break;
    case Val::BOOL:  *o += v.b ? "true" : "false"; break;
    case Val::INT:   snprintf(t, sizeof t, "%lld", (long long)v.i); *o += t; break;
    case Val::REAL:
        if (!isfinite(v.r)) *o += "null";
        else { snprintf(t, sizeof t, "%.9g", v.r); *o += t; }
        break;
    case Val::STR:   write_string(v.s, o); break;
    case Val::BIN:   write_string(b64_encode(v.s), o); break;
    case Val::ARR:
        *o += '[';
        for (size_t i = 0; i < v.vals.size(); i++) { if (i) *o += ','; write_value(v.vals[i], o); }
        *o += ']';
        break;
    case Val::MAP:
        *o += '{';
        for (size_t i = 0; i < v.keys.size() && i < v.vals.size(); i++) {
            if (i) *o += ',';
            write_string(v.keys[i], o);
            *o += ':';
            write_value(v.vals[i], o);
        }
        *o += '}';
        break;
    }
}

std::string json_write(const Val& v)
{
    std::string o;
    write_value(v, &o);
    return o;
}

/* ---- parsing --------------------------------------------------------------------------------- */

namespace {
struct JP { const char* p; const char* e; };
}

static void skip_space(JP& j)
{
    while (j.p < j.e && (*j.p == ' ' || *j.p == '\t' || *j.p == '\n' || *j.p == '\r')) j.p++;
}

static bool hex4(JP& j, unsigned long* out)
{
    if (j.e - j.p < 4) return false;
    unsigned long v = 0;
    for (int i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)*j.p++;
        if (!isxdigit(c)) return false;
        v = v * 16 + (unsigned long)(isdigit(c) ? c - '0' : tolower(c) - 'a' + 10);
    }
    *out = v;
    return true;
}

static void append_utf8(std::string* o, unsigned long cp)
{
    if (cp < 0x80) *o += (char)cp;
    else if (cp < 0x800) { *o += (char)(0xC0 | (cp >> 6)); *o += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        *o += (char)(0xE0 | (cp >> 12)); *o += (char)(0x80 | ((cp >> 6) & 0x3F));
        *o += (char)(0x80 | (cp & 0x3F));
    } else {
        *o += (char)(0xF0 | (cp >> 18)); *o += (char)(0x80 | ((cp >> 12) & 0x3F));
        *o += (char)(0x80 | ((cp >> 6) & 0x3F)); *o += (char)(0x80 | (cp & 0x3F));
    }
}

static bool parse_string(JP& j, std::string* out)
{
    if (j.p >= j.e || *j.p != '"') return false;
    j.p++;
    while (j.p < j.e) {
        unsigned char c = (unsigned char)*j.p++;
        if (c == '"') return true;
        if (c < 0x20) return false;
        if (c != '\\') { *out += (char)c; continue; }
        if (j.p >= j.e) return false;
        char esc = *j.p++;
        switch (esc) {
        case '"': case '\\': case '/': *out += esc; break;
        case 'b': *out += '\b'; break;
        case 'f': *out += '\f'; break;
        case 'n': *out += '\n'; break;
        case 'r': *out += '\r'; break;
        case 't': *out += '\t'; break;
        case 'u': {
            unsigned long cp, lo;
            if (!hex4(j, &cp)) return false;
            if (cp >= 0xD800 && cp <= 0xDBFF) {          /* the first half of a surrogate pair */
                if (j.e - j.p < 2 || j.p[0] != '\\' || j.p[1] != 'u') return false;
                j.p += 2;
                if (!hex4(j, &lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) return false;
            append_utf8(out, cp);
            break; }
        default: return false;
        }
    }
    return false;
}

static bool parse_number(JP& j, Val* v)
{
    const char* s = j.p;
    bool real = false;
    if (j.p < j.e && *j.p == '-') j.p++;
    if (j.p >= j.e || !isdigit((unsigned char)*j.p)) return false;
    while (j.p < j.e && (isdigit((unsigned char)*j.p) || strchr(".eE+-", *j.p))) {
        if (!isdigit((unsigned char)*j.p)) real = true;
        j.p++;
    }
    std::string num(s, j.p);
    char* end = NULL;
    if (!real) {
        errno = 0;
        long long i = strtoll(num.c_str(), &end, 10);
        if (*end == 0 && errno == 0) { *v = val_of_int(i); return true; }
    }
    double r = strtod(num.c_str(), &end);
    if (*end != 0) return false;
    *v = val_of_real(r);
    return true;
}

static bool parse_value(JP& j, Val* v, int depth)
{
    if (depth > 32) return false;
    skip_space(j);
    if (j.p >= j.e) return false;
    if (*j.p == '"') { *v = val_of_str(""); return parse_string(j, &v->s); }
    if (*j.p == '{' || *j.p == '[') {
        bool map = *j.p++ == '{';
        char close = map ? '}' : ']';
        *v = map ? val_map() : val_array();
        skip_space(j);
        if (j.p < j.e && *j.p == close) { j.p++; return true; }
        for (;;) {
            std::string key;
            if (map) {
                skip_space(j);
                if (!parse_string(j, &key)) return false;
                skip_space(j);
                if (j.p >= j.e || *j.p++ != ':') return false;
            }
            Val item;
            if (!parse_value(j, &item, depth + 1)) return false;
            if (map) val_put(v, key, item);
            else     val_push(v, item);
            skip_space(j);
            if (j.p >= j.e) return false;
            char c = *j.p++;
            if (c == close) return true;
            if (c != ',') return false;
        }
    }
    static const struct { const char* word; Val::Type type; bool b; } words[] = {
        { "true", Val::BOOL, true }, { "false", Val::BOOL, false }, { "null", Val::UNDEF, false } };
    for (size_t i = 0; i < 3; i++) {
        size_t n = strlen(words[i].word);
        if ((size_t)(j.e - j.p) >= n && memcmp(j.p, words[i].word, n) == 0) {
            *v = Val();
            v->t = words[i].type;
            v->b = words[i].b;
            j.p += n;
            return true;
        }
    }
    return parse_number(j, v);
}

bool json_parse(const std::string& text, Val* out)
{
    JP j = { text.data(), text.data() + text.size() };
    *out = Val();
    if (!parse_value(j, out, 0)) return false;
    skip_space(j);
    return j.p == j.e;
}
