#include "base/llsd.h"

#include "base/codec.h"
#include "base/xml.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const Val* val_get(const Val* m, const char* key)
{
    if (!m || m->t != Val::MAP) return NULL;
    for (size_t i = 0; i < m->keys.size(); i++)
        if (m->keys[i] == key) return &m->vals[i];
    return NULL;
}

const Val* val_at(const Val* a, size_t idx)
{
    if (!a || a->t != Val::ARR || idx >= a->vals.size()) return NULL;
    return &a->vals[idx];
}

std::string val_str(const Val* v, const char* def)
{
    if (!v) return def;
    if (v->t == Val::STR || v->t == Val::BIN) return v->s;
    if (v->t == Val::INT) { char t[32]; snprintf(t, sizeof t, "%lld", (long long)v->i); return t; }
    return def;
}

int64_t val_int(const Val* v, int64_t def)
{
    if (!v) return def;
    if (v->t == Val::INT)  return v->i;
    if (v->t == Val::BOOL) return v->b ? 1 : 0;
    if (v->t == Val::REAL) return (int64_t)v->r;
    if (v->t == Val::STR)  return strtoll(v->s.c_str(), NULL, 10);
    return def;
}

static bool llsd_node(const XNode& n, Val* v)
{
    const std::string& t = n.name;
    if      (t == "undef")   v->t = Val::UNDEF;
    else if (t == "boolean") { v->t = Val::BOOL; v->b = (n.text == "true" || n.text == "1"); }
    else if (t == "integer") { v->t = Val::INT;  v->i = strtoll(n.text.c_str(), NULL, 10); }
    else if (t == "real")    { v->t = Val::REAL; v->r = strtod(n.text.c_str(), NULL); }
    else if (t == "string" || t == "uuid" || t == "uri" || t == "date") { v->t = Val::STR; v->s = n.text; }
    else if (t == "binary")  { v->t = Val::BIN;  v->s = b64_decode(n.text); }
    else if (t == "array") {
        v->t = Val::ARR;
        for (size_t i = 0; i < n.kids.size(); i++) {
            Val c;
            if (!llsd_node(n.kids[i], &c)) return false;
            v->vals.push_back(c);
        }
    } else if (t == "map") {
        v->t = Val::MAP;
        for (size_t i = 0; i + 1 < n.kids.size(); i += 2) {
            if (n.kids[i].name != "key") return false;
            Val c;
            if (!llsd_node(n.kids[i + 1], &c)) return false;
            v->keys.push_back(n.kids[i].text);
            v->vals.push_back(c);
        }
    } else return false;
    return true;
}

bool llsd_parse(const std::string& xml, Val* out)
{
    XNode root;
    if (!xml_parse(xml, &root)) return false;
    for (size_t i = 0; i < root.kids.size(); i++)
        if (root.kids[i].name == "llsd" && !root.kids[i].kids.empty())
            return llsd_node(root.kids[i].kids[0], out);
    return false;
}

static const XNode* xn_child(const XNode& n, const char* name)
{
    for (size_t i = 0; i < n.kids.size(); i++)
        if (n.kids[i].name == name) return &n.kids[i];
    return NULL;
}

static bool xr_value(const XNode& value, Val* v, int depth)
{
    if (depth > 32) return false;
    if (value.kids.empty()) { v->t = Val::STR; v->s = value.text; return true; }
    const XNode& k = value.kids[0];
    const std::string& t = k.name;
    if      (t == "string" || t == "dateTime.iso8601") { v->t = Val::STR; v->s = k.text; }
    else if (t == "int" || t == "i4" || t == "i8") { v->t = Val::INT; v->i = strtoll(k.text.c_str(), NULL, 10); }
    else if (t == "boolean") { v->t = Val::BOOL; v->b = (k.text == "1" || k.text == "true"); }
    else if (t == "double")  { v->t = Val::REAL; v->r = strtod(k.text.c_str(), NULL); }
    else if (t == "base64")  { v->t = Val::BIN;  v->s = b64_decode(k.text); }
    else if (t == "nil")     { v->t = Val::UNDEF; }
    else if (t == "array") {
        v->t = Val::ARR;
        const XNode* data = xn_child(k, "data");
        if (data)
            for (size_t i = 0; i < data->kids.size(); i++) {
                if (data->kids[i].name != "value") continue;
                Val c;
                if (!xr_value(data->kids[i], &c, depth + 1)) return false;
                v->vals.push_back(c);
            }
    } else if (t == "struct") {
        v->t = Val::MAP;
        for (size_t i = 0; i < k.kids.size(); i++) {
            if (k.kids[i].name != "member") continue;
            const XNode* nm = xn_child(k.kids[i], "name");
            const XNode* vl = xn_child(k.kids[i], "value");
            if (!nm || !vl) continue;
            Val c;
            if (!xr_value(*vl, &c, depth + 1)) return false;
            v->keys.push_back(nm->text);
            v->vals.push_back(c);
        }
    } else { v->t = Val::STR; v->s = value.text; }
    return true;
}

bool xmlrpc_parse_response(const std::string& xml, Val* out, std::string* fault)
{
    XNode root;
    if (!xml_parse(xml, &root)) return false;
    const XNode* mr = xn_child(root, "methodResponse");
    if (!mr) return false;
    const XNode* f = xn_child(*mr, "fault");
    if (f) {
        const XNode* v = xn_child(*f, "value");
        Val fv;
        if (v && xr_value(*v, &fv, 0)) *fault = val_str(val_get(&fv, "faultString"), "fault");
        else *fault = "fault";
        return false;
    }
    const XNode* params = xn_child(*mr, "params");
    const XNode* param  = params ? xn_child(*params, "param") : NULL;
    const XNode* value  = param ? xn_child(*param, "value") : NULL;
    if (!value) return false;
    return xr_value(*value, out, 0);
}

std::string val_first_str(const Val* m, std::initializer_list<const char*> keys)
{
    for (std::initializer_list<const char*>::const_iterator k = keys.begin(); k != keys.end(); ++k) {
        std::string s = val_str(val_get(m, *k));
        if (!s.empty()) return s;
    }
    return "";
}

const Val* val_first(const Val* m, std::initializer_list<const char*> keys)
{
    for (std::initializer_list<const char*>::const_iterator k = keys.begin(); k != keys.end(); ++k) {
        const Val* v = val_get(m, *k);
        if (v) return v;
    }
    return NULL;
}

bool val_get_uuid(const Val* m, const char* key, Uuid* out)
{
    const Val* v = val_get(m, key);
    return v && uuid_parse(val_str(v).c_str(), out);
}

Uuid val_uuid(const Val* m, const char* key)
{
    Uuid u = uuid_zero();
    val_get_uuid(m, key, &u);
    return u;
}

Val val_map()                        { Val v; v.t = Val::MAP; return v; }
Val val_array()                      { Val v; v.t = Val::ARR; return v; }
Val val_of_str(const std::string& s) { Val v; v.t = Val::STR;  v.s = s; return v; }
Val val_of_int(int64_t i)            { Val v; v.t = Val::INT;  v.i = i; return v; }
Val val_of_real(double r)            { Val v; v.t = Val::REAL; v.r = r; return v; }
Val val_of_bool(bool b)              { Val v; v.t = Val::BOOL; v.b = b; return v; }
void val_put(Val* map, const std::string& key, const Val& v) { map->keys.push_back(key); map->vals.push_back(v); }
void val_push(Val* array, const Val& v)                      { array->vals.push_back(v); }

/* escaped for XML; the control bytes XML 1.0 cannot carry at all become '?' */
static std::string llsd_text(const std::string& s)
{
    std::string o = s;
    for (size_t i = 0; i < o.size(); i++) {
        unsigned char c = (unsigned char)o[i];
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') o[i] = '?';
    }
    return xml_escape(o);
}

static void llsd_write_node(const Val& v, std::string* o)
{
    char t[64];
    switch (v.t) {
    case Val::UNDEF: *o += "<undef />"; break;
    case Val::BOOL:  *o += v.b ? "<boolean>1</boolean>" : "<boolean>0</boolean>"; break;
    case Val::INT:   snprintf(t, sizeof t, "<integer>%lld</integer>", (long long)v.i); *o += t; break;
    case Val::REAL:  snprintf(t, sizeof t, "<real>%.17g</real>", v.r); *o += t; break;
    case Val::STR:   *o += "<string>" + llsd_text(v.s) + "</string>"; break;
    case Val::BIN:   *o += "<binary>" + b64_encode(v.s) + "</binary>"; break;
    case Val::ARR:
        *o += "<array>";
        for (size_t i = 0; i < v.vals.size(); i++) llsd_write_node(v.vals[i], o);
        *o += "</array>";
        break;
    case Val::MAP:
        *o += "<map>";
        for (size_t i = 0; i < v.keys.size() && i < v.vals.size(); i++) {
            *o += "<key>" + llsd_text(v.keys[i]) + "</key>";
            llsd_write_node(v.vals[i], o);
        }
        *o += "</map>";
        break;
    }
}

std::string llsd_write(const Val& v)
{
    std::string o = "<llsd>";
    llsd_write_node(v, &o);
    return o + "</llsd>";
}
