/* llsd.h - the value tree behind LLSD (capabilities) and XML-RPC (login), and its parsers */
#pragma once

#include "base/uuid.h"

#include <initializer_list>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

struct Val {
    enum Type { UNDEF, BOOL, INT, REAL, STR, BIN, ARR, MAP };
    Type                     t;
    bool                     b;
    int64_t                  i;
    double                   r;
    std::string              s;      /* STR (also uuid/date/uri) and BIN */
    std::vector<Val>         vals;   /* ARR items, MAP values */
    std::vector<std::string> keys;   /* MAP keys, parallel to vals */
    Val() : t(UNDEF), b(false), i(0), r(0) {}
};

const Val*  val_get(const Val* m, const char* key);       /* NULL if absent */
const Val*  val_at (const Val* a, size_t idx);
std::string val_str(const Val* v, const char* def = "");
int64_t     val_int(const Val* v, int64_t def = 0);

/* Grids spell the same field differently ("buddy_id", "buddy-id", "id", ...).  The first non-empty
 * string among the keys, or "" */
std::string val_first_str(const Val* m, std::initializer_list<const char*> keys);
/* the value of the first of the keys that is present at all, or NULL */
const Val*  val_first(const Val* m, std::initializer_list<const char*> keys);
/* a uuid field: false (and *out untouched) when it is absent or not a uuid */
bool        val_get_uuid(const Val* m, const char* key, Uuid* out);
Uuid        val_uuid(const Val* m, const char* key);               /* zero when absent or not a uuid */

/* building a tree; val_put appends a map member, val_push an array item */
Val  val_map();
Val  val_array();
Val  val_of_str (const std::string& s);
Val  val_of_int (int64_t i);
Val  val_of_real(double r);
Val  val_of_bool(bool b);
void val_put (Val* map, const std::string& key, const Val& v);
void val_push(Val* array, const Val& v);

std::string llsd_write(const Val& v);                     /* "<llsd>...</llsd>" */

bool llsd_parse(const std::string& xml, Val* out);
bool xmlrpc_parse_response(const std::string& xml, Val* out, std::string* fault);
