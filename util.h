#pragma once
#include <string>

// Time
double now_s();

// String utils
std::string lower(std::string s);
std::string trim(const std::string& s);
std::string clean(const std::string& s);
std::string unquote(const std::string& s);
std::string utf8_trunc(const std::string& s, size_t max);

// CURL Callback
size_t wr_cb(char* p, size_t sz, size_t n, void* ud);
