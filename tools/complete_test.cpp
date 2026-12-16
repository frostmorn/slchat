/* complete_test.cpp - tab completion of the command tree (docs/commands.md), on a client that has
 * an inventory, friends and landmarks.  Links the client library like the unit tests do, so it needs
 * no terminal and no grid: `make complete-test`. */
#include "app/cmd.h"
#include "base/uuid.h"

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>

static int g_failed = 0, g_checks = 0;

static std::string join(const std::vector<std::string>& v)
{
    std::string s = "[";
    for (size_t i = 0; i < v.size(); i++) s += (i ? ", " : "") + v[i];
    return s + "]";
}

/* what the UI would offer for `line` with the cursor at its end */
static std::vector<std::string> complete(Client* cl, const std::string& line)
{
    std::vector<std::string> c = client_complete(cl, line, line.size());
    std::sort(c.begin(), c.end());
    return c;
}

static bool has(const std::vector<std::string>& v, const std::string& s)
{
    return std::find(v.begin(), v.end(), s) != v.end();
}

#define CHECK(cond, line, got) do { g_checks++; if (!(cond)) { g_failed++; \
    printf("FAIL  %s\n      %s\n      got %s\n", (line), #cond, join(got).c_str()); } } while (0)

static Uuid id_n(int n) { Uuid u = uuid_zero(); u.b[15] = (uint8_t)n; u.b[0] = 1; return u; }

static void add_folder(Client* cl, int id, int parent, const char* name)
{
    InventoryFolder f;
    f.id = id_n(id);
    f.parent_id = id_n(parent);
    f.name = name;
    cl->inventory_folders[uuid_str(f.id)] = f;
}

static void add_item(Client* cl, int id, int folder, const char* name, int type)
{
    InventoryItem it;
    it.id = id_n(id);
    it.folder_id = id_n(folder);
    it.name = name;
    it.type = type;
    it.asset_id = uuid_zero();
    cl->inventory_items.push_back(it);
}

int main()
{
    Client cl;
    cl.inventory_root_id = id_n(1);
    InventoryFolder root; root.id = id_n(1); root.parent_id = uuid_zero(); root.name = "";
    cl.inventory_folders[uuid_str(root.id)] = root;           /* the root is there, nameless: it must not be offered */
    add_folder(&cl, 2, 1, "Objects");
    add_folder(&cl, 3, 1, "Body Parts");
    add_folder(&cl, 4, 2, "Furniture");
    add_item(&cl, 10, 2, "Red Cube", 6);
    add_item(&cl, 11, 2, "Lamp", 6);
    add_item(&cl, 12, 3, "Default Shape", 13);
    add_item(&cl, 13, 4, "Chair", 6);
    Friend f; f.id = id_n(50); f.name = "Friend Person"; f.online = true;
    cl.friends.push_back(f);
    Landmark lm; lm.name = "home"; lm.location = "Ocean/10/20/30"; lm.asset_id = uuid_zero();
    cl.landmarks.push_back(lm);
    cl.aliases["hi"] = "hello";

    std::vector<std::string> c;

    /* the verbs: new names only */
    c = complete(&cl, "/in");        CHECK(c == std::vector<std::string>(1, "/inv"), "/in", c);
    c = complete(&cl, "/tp");        CHECK(c == std::vector<std::string>(1, "/tp"), "/tp: no /tpto, /tprequest, /tpcrowd", c);
    c = complete(&cl, "/l");         CHECK(has(c, "/loc") && has(c, "/land") && !has(c, "/lsinv") && !has(c, "/ls") && !has(c, "/lmark"), "/l", c);
    c = complete(&cl, "/");          CHECK(!has(c, "/say") && !has(c, "/where") && !has(c, "/script") && has(c, "/hi") && has(c, "/scr"), "/", c);
    c = complete(&cl, "//in");       CHECK(c == std::vector<std::string>(1, "//inv"), "//in", c);

    /* sub-commands */
    c = complete(&cl, "/inv re");    CHECK(c == std::vector<std::string>(1, "rez"), "/inv re", c);
    c = complete(&cl, "/inv r");     CHECK(has(c, "rez") && has(c, "rm") && c.size() == 2, "/inv r", c);
    c = complete(&cl, "/inv ");      CHECK(c.size() == 8, "/inv  (eight sub-commands)", c);
    c = complete(&cl, "/fr a");      CHECK(c == std::vector<std::string>(1, "add"), "/fr a: not the hidden 'list'/'remove'", c);
    c = complete(&cl, "/fr ");       CHECK(c.size() == 3 && has(c, "ls") && has(c, "add") && has(c, "rm"), "/fr ", c);
    c = complete(&cl, "/mark ");     CHECK(!has(c, "list") && !has(c, "remove") && !has(c, "del") && has(c, "go") && has(c, "ls"), "/mark ", c);
    c = complete(&cl, "/chat s");    CHECK(c.size() == 2 && has(c, "say") && has(c, "shout"), "/chat s", c);
    c = complete(&cl, "/land m");    CHECK(c == std::vector<std::string>(1, "media"), "/land m", c);
    c = complete(&cl, "/obj t");     CHECK(c.size() == 2 && has(c, "touch") && has(c, "take"), "/obj t", c);
    c = complete(&cl, "/crowd n");   CHECK(c == std::vector<std::string>(1, "next"), "/crowd n", c);
    c = complete(&cl, "/tp ho");     CHECK(c == std::vector<std::string>(1, "home"), "/tp ho: the sub-command and the landmark of that name, once", c);
    c = complete(&cl, "/tp Oc");     CHECK(c == std::vector<std::string>(1, "Ocean/10/20/30"), "/tp Oc: a landmark's location", c);
    c = complete(&cl, "/tp t");      CHECK(c == std::vector<std::string>(1, "to"), "/tp t", c);

    /* arguments of sub-commands */
    c = complete(&cl, "/inv rez Red C");   CHECK(c == std::vector<std::string>(1, "Cube"), "/inv rez Red C: the word being typed", c);
    c = complete(&cl, "/inv rez L");       CHECK(c == std::vector<std::string>(1, "Lamp"), "/inv rez L", c);
    c = complete(&cl, "/inv rez p");       CHECK(has(c, "prim"), "/inv rez p", c);
    c = complete(&cl, "/inv rez prim s");  CHECK(c == std::vector<std::string>(1, "sphere") || (has(c, "sphere") && has(c, "scale=")), "/inv rez prim s", c);
    c = complete(&cl, "/inv rez prim material=s");   CHECK(c == std::vector<std::string>(1, "material=stone"), "/inv rez prim material=s", c);
    c = complete(&cl, "/inv rez prim sphere sc");    CHECK(c == std::vector<std::string>(1, "scale="), "/inv rez prim sphere sc", c);
    c = complete(&cl, "/inv attach Red Cube ri");    CHECK(has(c, "right_hand") && has(c, "right_foot") && !has(c, "left_hand"), "/inv attach Red Cube ri", c);
    c = complete(&cl, "/inv attach Red Cube le");    CHECK(has(c, "left_hand") && has(c, "left_ear"), "/inv attach Red Cube le", c);
    c = complete(&cl, "/inv attach Lam");            CHECK(c == std::vector<std::string>(1, "Lamp") , "/inv attach Lam: items, no points yet", c);
    c = complete(&cl, "/inv detach Ch");             c = complete(&cl, "/inv detach /Objects/Furniture/Ch");
    CHECK(c == std::vector<std::string>(1, "/Objects/Furniture/Chair"), "/inv detach /Objects/Furniture/Ch", c);
    c = complete(&cl, "/inv give Fri");    CHECK(c == std::vector<std::string>(1, "Friend Person"), "/inv give Fri", c);
    c = complete(&cl, "/inv give 00000000 Red C");
    CHECK(c == std::vector<std::string>(1, "Cube"), "/inv give WHO Red C", c);
    c = complete(&cl, "/inv cd Bo");       CHECK(c == std::vector<std::string>(1, "Body Parts"), "/inv cd Bo", c);
    c = complete(&cl, "/inv cd Body ");    CHECK(c == std::vector<std::string>(1, "Parts"), "/inv cd Body : a trailing blank continues the name", c);
    c = complete(&cl, "/inv rez Red ");    CHECK(c == std::vector<std::string>(1, "Cube"), "/inv rez Red : likewise", c);
    c = complete(&cl, "/inv cd Body P");   CHECK(c == std::vector<std::string>(1, "Parts"), "/inv cd Body P: the folder has a blank in it", c);
    c = complete(&cl, "/inv ls /Obj");     CHECK(c == std::vector<std::string>(1, "/Objects") || has(c, "/Objects"), "/inv ls /Obj", c);
    c = complete(&cl, "/inv cd ");         CHECK(!has(c, "") && c.size() == 3, "/inv cd : every folder, never the nameless root", c);
    c = complete(&cl, "/inv find Cu");     c = complete(&cl, "/inv rm Red C");
    CHECK(c == std::vector<std::string>(1, "Cube"), "/inv rm Red C", c);
    c = complete(&cl, "/mark go ho");      CHECK(c == std::vector<std::string>(1, "home"), "/mark go ho: names, not locations", c);
    c = complete(&cl, "/fr add Fri");      CHECK(c == std::vector<std::string>(1, "Friend Person"), "/fr add Fri", c);
    c = complete(&cl, "/tp to Fri");       CHECK(c == std::vector<std::string>(1, "Friend Person"), "/tp to Fri", c);
    c = complete(&cl, "//inv rez Red C");  CHECK(c == std::vector<std::string>(1, "Cube"), "//inv rez Red C", c);

    /* older names still complete their arguments where they did */
    c = complete(&cl, "/tpto Fri");        CHECK(c == std::vector<std::string>(1, "Friend Person"), "/tpto Fri", c);
    c = complete(&cl, "/friend ad");       CHECK(c == std::vector<std::string>(1, "add"), "/friend ad", c);

    /* nothing to offer is nothing */
    c = complete(&cl, "/inv rez Nonesuch");  CHECK(c.empty(), "/inv rez Nonesuch", c);
    c = complete(&cl, "/nosuchcommand x");   CHECK(c.empty(), "/nosuchcommand x", c);
    c = complete(&cl, "/im ");               CHECK(has(c, "Friend Person"), "/im ", c);

    printf("%s: %d of %d checks failed\n", g_failed ? "FAILED" : "all passed", g_failed, g_checks);
    return g_failed ? 1 : 0;
}
