/* xml.h - a tiny XML parser, enough for LLSD and XML-RPC */
#pragma once

#include <string>
#include <vector>

struct XNode {
    std::string        name;
    std::string        text;
    std::vector<XNode> kids;
};

bool        xml_parse(const std::string& s, XNode* root);
std::string xml_escape(const std::string& s);
