/* tests.cpp - unit tests for the protocol helpers (no network needed) */
#include "sl.h"
#include "core.h"
#include "net.h"
#include "inv.h"
#include "cmd.h"
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static std::vector<std::string> g_sunk;
static void test_sink(const std::string& l) { g_sunk.push_back(l); }
static void write_file(const std::string& path, const char* mode, const std::string& text)
{
    FILE* f = fopen(path.c_str(), mode);
    if (f) { fwrite(text.data(), 1, text.size(), f); fclose(f); }
}
static long file_size(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 ? (long)st.st_size : -1;
}
static bool has(const std::vector<std::string>& v, const std::string& s)
{
    return std::find(v.begin(), v.end(), s) != v.end();
}

int main()
{
    /* md5: RFC 1321 vectors */
    CHECK(md5_hex("", 0) == "d41d8cd98f00b204e9800998ecf8427e");
    CHECK(md5_hex("abc", 3) == "900150983cd24fb0d6963f7d28e17f72");
    const char* m = "12345678901234567890123456789012345678901234567890123456789012345678901234567890";
    CHECK(md5_hex(m, strlen(m)) == "57edf4a22be3c955ac49da2e2107b67a");

    /* base64 */
    CHECK(b64_decode("aGVsbG8=") == "hello");
    CHECK(b64_decode("AQIDBA==") == std::string("\x01\x02\x03\x04", 4));

    /* uuid */
    Uuid u;
    CHECK(uuid_parse("11111111-2222-3333-4444-555555555555", &u));
    CHECK(uuid_str(u) == "11111111-2222-3333-4444-555555555555");
    CHECK(!uuid_parse("nope", &u));
    Uuid a, b;
    uuid_parse("ffffffff-0000-0000-0000-000000000001", &a);
    uuid_parse("0000ffff-0000-0000-0000-000000000003", &b);
    CHECK(uuid_str(uuid_xor(a, b)) == "ffff0000-0000-0000-0000-000000000002");
    CHECK(uuid_is_zero(uuid_zero()));

    /* buffers */
    Buf w;
    put_u8(w, 7); put_u16(w, 0x1234); put_u32(w, 0xdeadbeef); put_u64(w, 0x0102030405060708ULL);
    put_f32(w, 1.5f); put_str1(w, "hi"); put_str2(w, "yo");
    CHECK(w[1] == 0x34 && w[2] == 0x12);                 /* little endian */
    Rd r; rd_init(&r, &w[0], w.size());
    CHECK(rd_u8(&r) == 7);
    CHECK(rd_u16(&r) == 0x1234);
    CHECK(rd_u32(&r) == 0xdeadbeefu);
    CHECK(rd_u64(&r) == 0x0102030405060708ULL);
    CHECK(rd_f32(&r) == 1.5f);
    CHECK(rd_str1(&r) == "hi");
    CHECK(rd_str2(&r) == "yo");
    CHECK(!r.err);
    rd_u8(&r);
    CHECK(r.err);                                        /* overrun detected */

    /* zerocode round trip */
    uint8_t raw[] = {1,0,0,0,2,0,3,0,0,0,0,0,0,0,0,0,0,9};
    Buf enc, dec;
    zero_encode(raw, sizeof raw, &enc);
    CHECK(enc.size() < sizeof raw);
    CHECK(zero_decode(&enc[0], enc.size(), &dec));
    CHECK(dec.size() == sizeof raw && memcmp(&dec[0], raw, sizeof raw) == 0);
    uint8_t big[600]; memset(big, 0, sizeof big);
    zero_encode(big, sizeof big, &enc);
    CHECK(zero_decode(&enc[0], enc.size(), &dec) && dec.size() == 600);
    uint8_t bad[] = {5, 0};
    CHECK(!zero_decode(bad, 2, &dec));

    /* LLSD: event queue reply with binary fields */
    const char* eq =
        "<?xml version=\"1.0\"?><llsd><map><key>events</key><array><map>"
        "<key>message</key><string>TeleportFinish</string><key>body</key><map>"
        "<key>Info</key><array><map><key>SimIP</key><binary encoding=\"base64\">CgAAAg==</binary>"
        "<key>SimPort</key><integer>13005</integer><key>SeedCapability</key>"
        "<string>https://sim.example/cap?a=1&amp;b=2</string></map></array></map></map></array>"
        "<key>id</key><integer>42</integer></map></llsd>";
    Val v;
    CHECK(llsd_parse(eq, &v));
    CHECK(val_int(val_get(&v, "id")) == 42);
    const Val* ev = val_at(val_get(&v, "events"), 0);
    CHECK(val_str(val_get(ev, "message")) == "TeleportFinish");
    const Val* info = val_at(val_get(val_get(ev, "body"), "Info"), 0);
    CHECK(val_get(info, "SimIP")->s == std::string("\x0a\x00\x00\x02", 4));
    CHECK(val_int(val_get(info, "SimPort")) == 13005);
    CHECK(val_str(val_get(info, "SeedCapability")) == "https://sim.example/cap?a=1&b=2");
    Val bad2;
    CHECK(!llsd_parse("<llsd><map><key>x</key>", &bad2));

    /* XML-RPC login response */
    const char* lr =
        "<?xml version=\"1.0\"?><methodResponse><params><param><value><struct>"
        "<member><name>login</name><value><string>true</string></value></member>"
        "<member><name>circuit_code</name><value><i4>123456</i4></value></member>"
        "<member><name>sim_ip</name><value>127.0.0.1</value></member>"
        "<member><name>look_at</name><value><array><data><value><double>1.5</double></value></data></array></value></member>"
        "<member><name>flag</name><value><boolean>1</boolean></value></member>"
        "</struct></value></param></params></methodResponse>";
    std::string fault;
    CHECK(xmlrpc_parse_response(lr, &v, &fault));
    CHECK(val_str(val_get(&v, "login")) == "true");
    CHECK(val_int(val_get(&v, "circuit_code")) == 123456);
    CHECK(val_str(val_get(&v, "sim_ip")) == "127.0.0.1");
    CHECK(val_get(val_at(val_get(&v, "look_at"), 0)->t == Val::REAL ? &v : NULL, "x") == NULL);
    CHECK(val_get(&v, "flag")->b);
    const char* fl =
        "<methodResponse><fault><value><struct><member><name>faultString</name>"
        "<value><string>boom</string></value></member></struct></value></fault></methodResponse>";
    CHECK(!xmlrpc_parse_response(fl, &v, &fault) && fault == "boom");

    /* Friend list sorting */
    std::vector<Friend> test_friends;
    Uuid id1 = uuid_zero();
    test_friends.push_back({id1, "Bob", false});
    test_friends.push_back({id1, "Alice", true});
    test_friends.push_back({id1, "Charlie", false});
    std::sort(test_friends.begin(), test_friends.end(), FriendCompare());
    CHECK(test_friends[0].name == "Alice");
    CHECK(test_friends[1].name == "Bob");
    CHECK(test_friends[2].name == "Charlie");

    /* MSG_TeleportFinish buffer parsing */
    Buf tp_buf;
    Uuid tp_agent; uuid_parse("11111111-1111-1111-1111-111111111111", &tp_agent);
    put_uuid(tp_buf, tp_agent);
    put_u32(tp_buf, 123);
    put_u32(tp_buf, 0x0100007fu);
    put_u16(tp_buf, 13005);
    put_u64(tp_buf, 0x1000000020000000ULL);
    put_u8(tp_buf, 13);
    put_u32(tp_buf, 0);

    Rd tpr; rd_init(&tpr, &tp_buf[0], tp_buf.size());
    Uuid r_agent = rd_uuid(&tpr);
    uint32_t r_loc = rd_u32(&tpr);
    uint32_t r_ip = rd_u32(&tpr);
    uint16_t r_port = rd_u16(&tpr);
    uint64_t r_handle = rd_u64(&tpr);
    uint8_t r_access = rd_u8(&tpr);
    uint32_t r_flags = rd_u32(&tpr);

    CHECK(uuid_eq(r_agent, tp_agent));
    CHECK(r_loc == 123);
    CHECK(r_ip == 0x0100007fu);
    CHECK(r_port == 13005);
    CHECK(r_handle == 0x1000000020000000ULL);
    CHECK(r_access == 13);
    CHECK(r_flags == 0);
    CHECK(!tpr.err);

    /* Inventory path and item autocomplete */
    Client test_cl;
    Uuid root_id = uuid_zero();
    Uuid sub_id; uuid_parse("22222222-2222-2222-2222-222222222222", &sub_id);
    test_cl.inventory_root_id = root_id;
    InventoryFolder f_root; f_root.id = root_id; f_root.name = "My Inventory"; f_root.parent_id = uuid_zero();
    InventoryFolder f_sub; f_sub.id = sub_id; f_sub.name = "Objects"; f_sub.parent_id = root_id;
    test_cl.inventory_folders[uuid_str(root_id)] = f_root;
    test_cl.inventory_folders[uuid_str(sub_id)] = f_sub;

    InventoryItem item1;
    item1.id = sub_id;
    item1.folder_id = sub_id;
    item1.name = "Awesome Sword";
    test_cl.inventory_items.push_back(item1);

    auto folder_cands = client_complete(&test_cl, "/ls Obj", 7);
    CHECK(!folder_cands.empty());
    CHECK(folder_cands[0] == "Objects");

    auto item_cands = client_complete(&test_cl, "/objseek Aw", 10);
    CHECK(!item_cands.empty());
    CHECK(item_cands[0] == "Awesome Sword");

    /* slpipein: a drop box.  Only /where is piped so that nothing is sent to a sim. */
    {
        Client pipe_cl = Client();
        pipe_cl.pipe_path = "/tmp/slpipein_Pipe_User_test";
        g_output_cb = test_sink;
        unlink(pipe_cl.pipe_path.c_str());

        write_file(pipe_cl.pipe_path, "w", "");
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 0);

        write_file(pipe_cl.pipe_path, "a", "/where\n/where\r\n\n  \n");   /* 2 commands, blank lines, CRLF */
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 2);
        CHECK(file_size(pipe_cl.pipe_path) == 0);                       /* consumed */
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 2);                                      /* and not replayed */

        /* echo msg > file: the file is rewritten each time, whatever its length was */
        g_sunk.clear();
        write_file(pipe_cl.pipe_path, "w", "/where\n");
        client_check_pipe(&pipe_cl);
        write_file(pipe_cl.pipe_path, "w", "/where\n");                 /* identical rewrite */
        client_check_pipe(&pipe_cl);
        write_file(pipe_cl.pipe_path, "w", "/where\n/where\n/where\n"); /* longer than anything before */
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 5);

        /* rm + recreate, with or without a reused inode */
        unlink(pipe_cl.pipe_path.c_str());
        write_file(pipe_cl.pipe_path, "w", "/where\n");
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 6);

        /* a line is kept until its newline arrives, or until the writer has been quiet for a while */
        write_file(pipe_cl.pipe_path, "a", "/whe");
        client_check_pipe(&pipe_cl);
        write_file(pipe_cl.pipe_path, "a", "re\n");
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 7);                                      /* "/where" in two writes */
        write_file(pipe_cl.pipe_path, "a", "/where");                   /* no newline */
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 7);
        pipe_cl.pipe_leftover_at = now_s() - 2.0;
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 8);
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 8);

        /* NULs left by a writer that kept its old file offset do not matter */
        write_file(pipe_cl.pipe_path, "a", std::string("\0\0\0/where\n", 10));
        client_check_pipe(&pipe_cl);
        CHECK(g_sunk.size() == 9);

        /* a symlink in /tmp must not be followed by the monitor */
        unlink(pipe_cl.pipe_path.c_str());
        std::string victim = "/tmp/slpipein_victim_test";
        write_file(victim, "w", "/where\n");
        CHECK(symlink(victim.c_str(), pipe_cl.pipe_path.c_str()) == 0);
        client_check_pipe(&pipe_cl);
        CHECK(file_size(victim) == 7);                                  /* untouched */
        unlink(victim.c_str());
        unlink(pipe_cl.pipe_path.c_str());
        g_output_cb = nullptr;
    }

    /* completion: "//cmd" completes like "/cmd" and keeps its extra slash */
    {
        Client cc = Client();
        Uuid fid; uuid_parse("aaaaaaaa-0000-0000-0000-000000000001", &fid);
        cc.friends.push_back({fid, "Alice Liddell", false});
        std::vector<std::string> one = client_complete(&cc, "/wh", 3);
        CHECK(has(one, "/where") && has(one, "/whisper"));
        std::vector<std::string> two = client_complete(&cc, "//wh", 4);
        CHECK(has(two, "//where") && has(two, "//whisper"));
        CHECK(two.size() == one.size());
        bool all_slashed = !two.empty();
        for (size_t k = 0; k < two.size(); k++) all_slashed = all_slashed && two[k].compare(0, 2, "//") == 0;
        CHECK(all_slashed);
        CHECK(client_complete(&cc, "//", 2).size() == client_complete(&cc, "/", 1).size());
        CHECK(client_complete(&cc, "///wh", 5).empty());
        CHECK(client_complete(&cc, "/zzz", 4).empty());
        std::vector<std::string> arg1 = client_complete(&cc, "/im Ali", 7);
        CHECK(has(arg1, "Alice Liddell"));
        CHECK(client_complete(&cc, "//im Ali", 8) == arg1);             /* args: no slash added */
        CHECK(has(client_complete(&cc, "//parcel", 8), "//parcelmedia"));
    }

    printf(fails ? "%d FAILED\n" : "all tests passed\n", fails);
    return fails ? 1 : 0;
}
