// openhal.net.user's resolver on Linux and macOS, and in an image: the C library's, as any program asks it.
module;

#include <netdb.h>
#include <netinet/in.h>

module openhal.net.user;

import std;
import openhal.net.packet;

namespace openhal::net::user::native {

std::vector<Ip> resolve(const std::string& name) {
    ::addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;    // each address once
    ::addrinfo* found = nullptr;
    std::vector<Ip> out;
    if (::getaddrinfo(name.c_str(), nullptr, &hints, &found) != 0) return out;
    for (const auto* one = found; one && out.size() < 16; one = one->ai_next) {
        const auto& address = reinterpret_cast<const ::sockaddr_in*>(one->ai_addr)->sin_addr;
        const auto* b = reinterpret_cast<const unsigned char*>(&address);    // in the network's order
        out.push_back(packet::ip(b[0], b[1], b[2], b[3]));
    }
    ::freeaddrinfo(found);
    return out;
}

}  // namespace openhal::net::user::native
