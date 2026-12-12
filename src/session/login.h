/* login.h - XML-RPC login: fills in the identity, the first circuit, the friends and the inventory root */
#pragma once

#include "session/client.h"

bool client_login(Client* cl, const std::string& uri, const std::string& user,
                  const std::string& password, const std::string& start,
                  bool agree_tos, const std::string& mfa_token,
                  const std::string& mfa_hash, std::string* reason,
                  std::string* message, std::string* new_mfa_hash);
