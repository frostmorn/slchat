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
#include <stdlib.h>
#include <signal.h>
#include <sys/wait.h>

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

/* ---- helpers for the /script tests ---- */
static std::string slurp(const std::string& path)
{
    std::string s;
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return s;
    char b[4096];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    fclose(f);
    return s;
}
static std::string chomp(std::string s)
{
    while (!s.empty() && (s[s.size() - 1] == '\n' || s[s.size() - 1] == '\r')) s.resize(s.size() - 1);
    return s;
}
static std::vector<std::string> split_lines(const std::string& s)
{
    std::vector<std::string> v;
    size_t p = 0;
    while (p < s.size()) {
        size_t nl = s.find('\n', p);
        if (nl == std::string::npos) nl = s.size();
        v.push_back(s.substr(p, nl - p));
        p = nl + 1;
    }
    return v;
}
static void make_script(const std::string& path, const std::string& body, mode_t mode = 0755)
{
    write_file(path, "w", body);
    chmod(path.c_str(), mode);
}
static bool wait_for_file(const std::string& path, double secs = 5.0)
{
    for (double t0 = now_s(); now_s() - t0 < secs; usleep(10000))
        if (file_size(path) > 0) return true;
    return false;
}
/* runs the reaper like the main loop does, until at most n scripts are left */
static bool wait_running(Client* c, size_t n, double secs = 5.0)
{
    for (double t0 = now_s(); now_s() - t0 < secs; usleep(10000)) {
        client_reap_scripts(c);
        if (c->running_scripts.size() <= n) return true;
    }
    return false;
}
static bool proc_alive(pid_t pid)          /* a zombie is dead for our purposes */
{
    std::string st = slurp("/proc/" + std::to_string((long)pid) + "/stat");
    size_t rp = st.rfind(')');
    return rp != std::string::npos && rp + 2 < st.size() && st[rp + 2] != 'Z';
}
static bool sunk_has(const std::string& needle)
{
    for (size_t i = 0; i < g_sunk.size(); i++)
        if (g_sunk[i].find(needle) != std::string::npos) return true;
    return false;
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

    /* script completion */
    {
        Client sc = Client();
        auto script_cands = client_complete(&sc, "/script ", 8);
        CHECK(has(script_cands, "scan") && has(script_cands, "list"));
    }


    /* /script: executable scripts run as background jobs, with list and kill */
    {
        char tmpl[] = "/tmp/slchat_test_home_XXXXXX";
        std::string home = mkdtemp(tmpl);
        std::string out = home + "/out";
        mkdir(out.c_str(), 0755);
        const char* old_home = getenv("HOME");
        std::string old_home_s = old_home ? old_home : "";
        setenv("HOME", home.c_str(), 1);
        setenv("SL_PASSWORD", "hunter2", 1);            /* must never reach a script */
        g_output_cb = test_sink;

        Client jc = Client();
        jc.first = "Job";
        jc.last = "Tester";
        jc.pipe_path = "/tmp/slpipein_Job_Tester_t";
        jc.pipe_out_path = "/tmp/slpipeout_Job_Tester_t";
        struct sockaddr_in peer;
        memset(&peer, 0, sizeof peer);
        Circuit sock;
        CHECK(circuit_init(&sock, &peer));              /* a grid socket that scripts must not inherit */

        /* first run: neither ~/.slchat nor ~/.slchat/scripts exists yet */
        client_scan_scripts(&jc);
        struct stat sdst;
        std::string sd = home + "/.slchat/scripts/";
        CHECK(stat((home + "/.slchat/scripts").c_str(), &sdst) == 0 && S_ISDIR(sdst.st_mode));

        make_script(sd + "sleeper", "#!/bin/sh\nsleep 30 &\necho $! > \"$1/child\"\nwait\n");
        make_script(sd + "trapper", "#!/bin/sh\ntrap '' TERM\necho ready > \"$1/trapper\"\nwhile :; do sleep 1; done\n");
        make_script(sd + "holder",  "#!/bin/sh\nexec sleep 30\n");
        make_script(sd + "quick",   "#!/bin/sh\nexit 0\n");
        make_script(sd + "fail3",   "#!/bin/sh\nexit 3\n");
        make_script(sd + "loud",    "#!/bin/sh\nhead -c 1000000 /dev/zero | tr '\\0' x\nhead -c 100000 /dev/zero | tr '\\0' y >&2\n");
        make_script(sd + "Mixed",   "#!/bin/sh\necho mixed > \"$1/mixed\"\n");
        /* the probes go through a pipe: redirecting their own stdout would show up in /proc/$$/fd/1 */
        make_script(sd + "envdump", "#!/bin/sh\nenv > \"$1/env\"\nls /proc/$$/fd | cat > \"$1/fds\"\n"
                                    "readlink /proc/$$/fd/0 | cat > \"$1/fd0\"\nreadlink /proc/$$/fd/1 | cat > \"$1/fd1\"\n"
                                    "readlink /proc/$$/fd/2 | cat > \"$1/fd2\"\n");
        make_script(sd + "noshebang", "echo hi\n");
        make_script(sd + "plain",   "#!/bin/sh\nexit 0\n", 0644);   /* not executable */

        client_scan_scripts(&jc);
        CHECK(has(jc.available_scripts, "sleeper") && has(jc.available_scripts, "Mixed"));
        CHECK(!has(jc.available_scripts, "plain"));

        g_sunk.clear();
        client_command(&jc, "/script");
        CHECK(sunk_has("usage: /script") && sunk_has("  sleeper"));

        /* a script sees the session, not the account password; stdio is /dev/null; no grid socket */
        g_sunk.clear();
        client_command(&jc, "/script envdump " + out);
        CHECK(wait_for_file(out + "/fd2"));
        CHECK(wait_running(&jc, 0));
        std::string env = slurp(out + "/env");
        CHECK(env.find("SL_NAME=Job Tester\n") != std::string::npos);
        CHECK(env.find("SL_PIPE_IN=/tmp/slpipein_Job_Tester_t\n") != std::string::npos);
        CHECK(env.find("SL_PIPE_OUT=/tmp/slpipeout_Job_Tester_t\n") != std::string::npos);
        CHECK(env.find("SL_PASSWORD") == std::string::npos && env.find("hunter2") == std::string::npos);
        CHECK(chomp(slurp(out + "/fd0")) == "/dev/null");
        CHECK(chomp(slurp(out + "/fd1")) == "/dev/null");
        CHECK(chomp(slurp(out + "/fd2")) == "/dev/null");
        CHECK(!has(split_lines(slurp(out + "/fds")), std::to_string(sock.fd)));

        /* stdout and stderr are not displayed (and a script writing a lot is not blocked on them) */
        g_sunk.clear();
        client_command(&jc, "/script loud");
        CHECK(wait_running(&jc, 0));
        for (size_t i = 0; i < g_sunk.size(); i++) CHECK(g_sunk[i].size() < 200);
        CHECK(!sunk_has("xxxx") && !sunk_has("yyyy"));
        CHECK(sunk_has("exited (0)"));

        /* exit status is reported, and finished scripts are not listed */
        g_sunk.clear();
        client_command(&jc, "/script quick");
        client_command(&jc, "/script fail3");
        CHECK(wait_running(&jc, 0));
        CHECK(sunk_has("script quick [") && sunk_has("exited (0)") && sunk_has("exited (3)"));
        g_sunk.clear();
        client_command(&jc, "/script list");
        CHECK(g_sunk.size() == 1 && g_sunk[0] == "* no scripts running");

        /* names keep their case */
        client_command(&jc, "/script Mixed " + out);
        CHECK(wait_for_file(out + "/mixed"));
        CHECK(wait_running(&jc, 0));

        /* refused launches leave nothing behind */
        g_sunk.clear();
        client_command(&jc, "/script ../scripts/quick");
        CHECK(sunk_has("invalid script name"));
        client_command(&jc, "/script plain");
        CHECK(sunk_has("not found or not executable"));
        client_command(&jc, "/script nosuchthing");
        client_command(&jc, "/script noshebang");
        CHECK(sunk_has("failed to start script noshebang"));
        CHECK(jc.running_scripts.empty());

        /* list: <launch time> <pid> <script> <args> */
        g_sunk.clear();
        client_command(&jc, "/script sleeper " + out + " a b");
        CHECK(wait_for_file(out + "/child"));
        int started_pid = 0;
        for (size_t i = 0; i < g_sunk.size(); i++) sscanf(g_sunk[i].c_str(), "* started sleeper [pid %d]", &started_pid);
        CHECK(started_pid > 0);
        g_sunk.clear();
        client_command(&jc, "/script list");
        int h = -1, mi = -1, s = -1, lpid = 0, rows = 0;
        char nm[64] = "";
        for (size_t i = 0; i < g_sunk.size(); i++) {
            if (sscanf(g_sunk[i].c_str(), " %d:%d:%d %d %63s", &h, &mi, &s, &lpid, nm) == 5) {
                rows++;
                CHECK(h >= 0 && h < 24 && mi >= 0 && mi < 60 && s >= 0 && s < 60);
                CHECK(lpid == started_pid && std::string(nm) == "sleeper");
                CHECK(g_sunk[i].size() >= (out + " a b").size() &&
                      g_sunk[i].compare(g_sunk[i].size() - (out + " a b").size(), std::string::npos, out + " a b") == 0);
            }
        }
        CHECK(rows == 1);

        /* kill only touches our own running scripts */
        g_sunk.clear();
        client_command(&jc, "/script kill " + std::to_string((long)getpid()));  /* would be fatal if it did */
        CHECK(sunk_has("no running script with pid"));
        client_command(&jc, "/script kill 1");
        client_command(&jc, "/script kill");
        client_command(&jc, "/script kill abc");
        client_command(&jc, "/script kill 0");
        client_command(&jc, "/script kill -5");
        CHECK(jc.running_scripts.size() == 1);

        /* kill takes the script and what it started */
        pid_t child = (pid_t)atol(slurp(out + "/child").c_str());
        CHECK(child > 0 && proc_alive(child));
        g_sunk.clear();
        client_command(&jc, "/script kill " + std::to_string(started_pid));
        CHECK(sunk_has("sent SIGTERM to sleeper"));
        CHECK(wait_running(&jc, 0));
        CHECK(sunk_has("killed by signal 15"));
        bool child_gone = false;
        for (double t0 = now_s(); now_s() - t0 < 3.0 && !child_gone; usleep(10000)) child_gone = !proc_alive(child);
        CHECK(child_gone);
        g_sunk.clear();
        client_command(&jc, "/script list");
        CHECK(g_sunk.size() == 1 && g_sunk[0] == "* no scripts running");
        g_sunk.clear();
        client_command(&jc, "/script kill " + std::to_string(started_pid));     /* already gone */
        CHECK(sunk_has("no running script with pid"));

        /* a script that ignores SIGTERM: the second kill is SIGKILL */
        client_command(&jc, "/script trapper " + out);
        CHECK(wait_for_file(out + "/trapper"));
        CHECK(jc.running_scripts.size() == 1);
        std::string tpid = std::to_string((long)jc.running_scripts[0].pid);
        g_sunk.clear();
        client_command(&jc, "/script kill " + tpid);
        CHECK(sunk_has("sent SIGTERM"));
        usleep(300000);
        client_reap_scripts(&jc);
        CHECK(jc.running_scripts.size() == 1);                                  /* still there */
        client_command(&jc, "/script kill " + tpid);
        CHECK(sunk_has("sent SIGKILL"));
        CHECK(wait_running(&jc, 0));
        CHECK(sunk_has("killed by signal 9"));

        /* completion: sub-commands and script names; and /s still completes to /say first */
        auto sc = client_complete(&jc, "/script ", 8);
        CHECK(has(sc, "scan") && has(sc, "list") && has(sc, "kill") && has(sc, "sleeper"));
        auto sk = client_complete(&jc, "/script ki", 10);
        CHECK(sk.size() == 1 && sk[0] == "kill");
        auto s1 = client_complete(&jc, "/s", 2);
        CHECK(!s1.empty() && s1[0] == "/say");

        /* a runaway writer cannot start scripts without end */
        std::vector<pid_t> pids;
        for (int i = 0; i < 32; i++) {
            client_command(&jc, "/script holder");
        }
        CHECK(jc.running_scripts.size() == 32);
        for (size_t i = 0; i < jc.running_scripts.size(); i++) pids.push_back(jc.running_scripts[i].pid);
        g_sunk.clear();
        client_command(&jc, "/script holder");
        CHECK(sunk_has("too many scripts running") && jc.running_scripts.size() == 32);

        /* on exit the scripts are told to stop, and are not left in the table */
        client_kill_scripts(&jc);
        CHECK(jc.running_scripts.empty());
        int stopped = 0;
        for (size_t i = 0; i < pids.size(); i++) {
            for (double t0 = now_s(); now_s() - t0 < 3.0; usleep(10000)) {
                int st = 0;
                if (waitpid(pids[i], &st, WNOHANG) == pids[i]) {
                    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM) stopped++;
                    break;
                }
            }
        }
        CHECK(stopped == 32);

        circuit_close(&sock);
        g_output_cb = nullptr;
        unsetenv("SL_PASSWORD");
        if (old_home) setenv("HOME", old_home_s.c_str(), 1); else unsetenv("HOME");
        std::string rm = "rm -rf '" + home + "'";
        if (system(rm.c_str()) != 0) printf("note: could not remove %s\n", home.c_str());
    }

    printf(fails ? "%d FAILED\n" : "all tests passed\n", fails);
    return fails ? 1 : 0;
}
