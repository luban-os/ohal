// Where there is no resolver of a host's to ask: a network answers from the names it is given, or from the
// resolver its owner gives.
module openhal.net.user;

import std;
import openhal.net.packet;

namespace openhal::net::user::native {

std::vector<Ip> resolve(const std::string&) { return {}; }

}  // namespace openhal::net::user::native
