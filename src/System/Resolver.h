#pragma once

#include <string>
#include <vector>

#include "IpAddress.h"

namespace System {

// All the addresses of a name in the order the system prefers, or the address itself. Never empty: throws if there is
// nothing. Blocks the thread.
std::vector<IpAddress> resolve(const std::string& host);

}
