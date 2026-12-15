/* parcel.h - /parcelmedia: ask the sim about the parcel we stand on and report the answer */
#pragma once

#include "session/client.h"

int32_t send_parcel_request(Client* cl);                   /* returns the SequenceID the answer will carry */
void    parcel_say(Client* cl, const std::vector<std::string>& lines);
void    on_parcel_properties(Client* cl, int32_t result, int32_t seq, int32_t local_id, uint32_t flags,
                             const std::string& name,
                             const std::string& music, const std::string& media);
