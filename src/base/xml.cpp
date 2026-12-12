#include "base/xml.h"

#include <algorithm>
#include <string.h>
#include <stdlib.h>

/* ================================================================== */
/* tiny XML parser -> XNode tree                                       */
/* ================================================================== */

std::string xml_escape(const std::string& s)
{
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        switch (s[i]) {
        case '&': o += "&amp;";  break;
        case '<': o += "&lt;";   break;
        case '>': o += "&gt;";   break;
        case '"': o += "&quot;"; break;
        default:  o += s[i];
        }
    }
    return o;
}

struct XP { const char* p; const char* e; };

static void utf8_append(std::string& o, unsigned long cp)
{
    if (cp < 0x80) o += (char)cp;
    else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F));
        o += (char)(0x80 | (cp & 0x3F));
    } else {
        o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F));
        o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
    }
}

static void xml_append_text(std::string& out, const char* s, const char* e)
{
    while (s < e) {
        if (*s != '&') { out += *s++; continue; }
        const char* semi = (const char*)memchr(s, ';', (size_t)(e - s));
        if (!semi || semi - s > 10) { out += *s++; continue; }
        std::string ent(s + 1, semi);
        if      (ent == "amp")  out += '&';
        else if (ent == "lt")   out += '<';
        else if (ent == "gt")   out += '>';
        else if (ent == "quot") out += '"';
        else if (ent == "apos") out += '\'';
        else if (!ent.empty() && ent[0] == '#') {
            unsigned long cp = (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X'))
                             ? strtoul(ent.c_str() + 2, NULL, 16)
                             : strtoul(ent.c_str() + 1, NULL, 10);
            utf8_append(out, cp);
        } else { out.append(s, semi + 1); }
        s = semi + 1;
    }
}

static const char* xfind(const char* p, const char* e, const char* pat)
{
    const char* pe = pat + strlen(pat);
    const char* q  = std::search(p, e, pat, pe);
    return q == e ? NULL : q;
}

static bool xml_content(XP& x, XNode& node, int depth)
{
    if (depth > 64) return false;
    while (x.p < x.e) {
        if (*x.p != '<') {
            const char* s = x.p;
            while (x.p < x.e && *x.p != '<') x.p++;
            xml_append_text(node.text, s, x.p);
            continue;
        }
        if (x.e - x.p >= 4 && !memcmp(x.p, "<!--", 4)) {
            const char* q = xfind(x.p + 4, x.e, "-->");
            if (!q) return false;
            x.p = q + 3;
            continue;
        }
        if (x.e - x.p >= 9 && !memcmp(x.p, "<![CDATA[", 9)) {
            const char* q = xfind(x.p + 9, x.e, "]]>");
            if (!q) return false;
            node.text.append(x.p + 9, q);
            x.p = q + 3;
            continue;
        }
        if (x.e - x.p >= 2 && x.p[1] == '?') {
            const char* q = xfind(x.p + 2, x.e, "?>");
            if (!q) return false;
            x.p = q + 2;
            continue;
        }
        if (x.e - x.p >= 2 && x.p[1] == '!') {           /* doctype etc. */
            const char* q = (const char*)memchr(x.p, '>', (size_t)(x.e - x.p));
            if (!q) return false;
            x.p = q + 1;
            continue;
        }
        if (x.e - x.p >= 2 && x.p[1] == '/') {           /* closing tag */
            const char* q = (const char*)memchr(x.p, '>', (size_t)(x.e - x.p));
            if (!q) return false;
            x.p = q + 1;
            return true;
        }
        /* opening tag */
        x.p++;
        const char* s = x.p;
        while (x.p < x.e && !isspace((unsigned char)*x.p) && *x.p != '>' && *x.p != '/') x.p++;
        XNode child;
        child.name.assign(s, x.p);
        bool selfclose = false;
        while (x.p < x.e && *x.p != '>') {
            if (*x.p == '"' || *x.p == '\'') {
                char q = *x.p++;
                while (x.p < x.e && *x.p != q) x.p++;
                if (x.p < x.e) x.p++;
                continue;
            }
            if (*x.p == '/' && x.p + 1 < x.e && x.p[1] == '>') selfclose = true;
            x.p++;
        }
        if (x.p >= x.e) return false;
        x.p++;                                           /* consume '>' */
        if (!selfclose && !xml_content(x, child, depth + 1)) return false;
        node.kids.push_back(child);
    }
    return depth == 0;
}

bool xml_parse(const std::string& s, XNode* root)
{
    XP x;
    x.p = s.data();
    x.e = s.data() + s.size();
    root->name.clear(); root->text.clear(); root->kids.clear();
    return xml_content(x, *root, 0);
}
