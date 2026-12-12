#include "base/output.h"

#include <stdarg.h>
#include <stdio.h>

void (*g_output_tee)(const std::string& line) = NULL;
std::vector<std::string>* g_captured_lines = NULL;
void (*g_output_cb)(const std::string& line) = NULL;

void say_line(const char* fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::string s(buf);
    if (g_output_tee) g_output_tee(s);
    if (g_captured_lines) {
        g_captured_lines->push_back(s);
        return;
    }
    if (g_output_cb) {
        g_output_cb(s);
    } else {
        printf("%s\n", s.c_str());
        fflush(stdout);
    }
}

void vlog(const char* fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    printf("[v] ");
    say_line("%s", buf);
}
