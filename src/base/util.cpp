#include "base/util.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

double now_s()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* remote text may contain terminal escapes: neutralise control bytes */
std::string clean(const std::string& s)
{
    std::string o = s;
    for (size_t i = 0; i < o.size(); i++) {
        unsigned char c = (unsigned char)o[i];
        if ((c < 0x20 && c != '\n') || c == 0x7f) o[i] = '?';
    }
    return o;
}

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

std::string unquote(const std::string& s)
{
    if (s.size() >= 2 && s[0] == '"' && s[s.size() - 1] == '"') return s.substr(1, s.size() - 2);
    return s;
}

std::string lower(std::string s)
{
    for (size_t i = 0; i < s.size(); i++) s[i] = (char)tolower((unsigned char)s[i]);
    return s;
}

/* cut to max bytes without splitting a UTF-8 sequence */
std::string utf8_trunc(const std::string& s, size_t max)
{
    if (s.size() <= max) return s;
    size_t n = max;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return s.substr(0, n);
}

/* the longest prefix of s of at most max bytes that does not end inside a UTF-8 character
 * (a string that is no UTF-8 at all is cut at max bytes) */
static std::string cut_prefix(const std::string& s, size_t max)
{
    std::string part = utf8_trunc(s, max);
    return part.empty() ? s.substr(0, max) : part;
}

std::vector<std::string> pack_lines(const std::vector<std::string>& lines, size_t max)
{
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string rest = lines[i];
        while (rest.size() > max) {                     /* too long for any message: cut it up */
            std::string part = cut_prefix(rest, max);
            rest.erase(0, part.size());
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
            out.push_back(part);
        }
        if (cur.empty())                                cur = rest;
        else if (cur.size() + 1 + rest.size() <= max)   cur += "\n" + rest;
        else                                            { out.push_back(cur); cur = rest; }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

void split_word(const std::string& s, std::string* word, std::string* rest)
{
    size_t a = 0;
    while (a < s.size() && isspace((unsigned char)s[a])) a++;
    size_t b = a;
    while (b < s.size() && !isspace((unsigned char)s[b])) b++;
    *word = s.substr(a, b - a);
    *rest = trim(s.substr(b));
}

bool match_prefix(const std::string& str, const std::string& prefix) {
    if (str.size() < prefix.size()) return false;
    if (str.compare(0, prefix.size(), prefix) == 0) return true;
    if (lower(str).compare(0, prefix.size(), lower(prefix)) == 0) return true;
    return false;
}

std::string config_path(const std::string& filename) {
    const char* home = getenv("HOME");
    std::string dir = home ? std::string(home) + "/.slchat" : ".slchat";
    struct stat st;
    if (stat(dir.c_str(), &st) != 0) {
        mkdir(dir.c_str(), 0700);
    } else if (S_ISDIR(st.st_mode) && st.st_uid == getuid() && (st.st_mode & 077) != 0) {
        chmod(dir.c_str(), 0700);                       /* made by an older version */
    }
    return dir + "/" + filename;
}

FILE* config_open_write(const std::string& filename)
{
    int fd = open(config_path(filename).c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return NULL;
    fchmod(fd, 0600);
    FILE* f = fdopen(fd, "w");
    if (!f) close(fd);
    return f;
}

bool config_read_lines(const std::string& filename, std::vector<std::string>* lines)
{
    FILE* f = fopen(config_path(filename).c_str(), "r");
    if (!f) return false;
    char* buf = NULL;                                   /* whole lines, however long: a split line */
    size_t cap = 0;                                     /* would turn the tail of a command into chat */
    while (getline(&buf, &cap, f) >= 0) {
        std::string line = trim(buf);
        if (!line.empty() && line[0] != '#') lines->push_back(line);
    }
    free(buf);
    fclose(f);
    return true;
}

void take_lines(const std::string& data, std::string* partial, double* partial_at, double now,
                double idle, std::vector<std::string>* lines)
{
    if (!data.empty()) {
        std::string chunk = *partial + data;
        partial->clear();
        size_t pos = 0;
        for (;;) {
            size_t nl = chunk.find('\n', pos);
            if (nl == std::string::npos) { *partial = chunk.substr(pos); break; }
            std::string line = chunk.substr(pos, nl - pos);
            if (!line.empty() && line[line.size() - 1] == '\r') line.resize(line.size() - 1);
            lines->push_back(line);
            pos = nl + 1;
        }
        *partial_at = now;
    } else if (!partial->empty() && now - *partial_at >= idle) {
        std::string line = *partial;
        partial->clear();
        if (!line.empty() && line[line.size() - 1] == '\r') line.resize(line.size() - 1);
        lines->push_back(line);
    }
}

std::string random_hex(size_t bytes)
{
    std::vector<unsigned char> raw(bytes, 0);
    FILE* f = fopen("/dev/urandom", "rb");
    size_t got = f ? fread(raw.data(), 1, bytes, f) : 0;
    if (f) fclose(f);
    if (got != bytes) {                                 /* no urandom: unique enough, not secret */
        unsigned long x = (unsigned long)(now_s() * 1e9) ^ ((unsigned long)getpid() << 16);
        for (size_t i = got; i < bytes; i++) { x = x * 1103515245u + 12345u; raw[i] = (unsigned char)(x >> 16); }
    }
    static const char hex[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < bytes; i++) { out += hex[raw[i] >> 4]; out += hex[raw[i] & 15]; }
    return out;
}

std::string file_name_part(const std::string& s, size_t max)
{
    std::string o = s.substr(0, max);
    for (size_t i = 0; i < o.size(); i++) {
        unsigned char c = (unsigned char)o[i];
        if (!(c < 128 && (isalnum(c) || c == '-' || c == '_'))) o[i] = '_';
    }
    return o;
}
