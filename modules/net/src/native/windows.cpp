// openhal.net.user's resolver on Windows: the system's own, loaded when it is first asked, so that nothing
// is linked for a network that is given its own.
module;

#include <cstdlib>    // before windows.h, which GCC's modules otherwise meet first
#include <winsock2.h>
#include <ws2tcpip.h>

module openhal.net.user;

import std;
import openhal.net.packet;

namespace openhal::net::user::native {

namespace {

struct Sockets {
    decltype(&::getaddrinfo)  find { nullptr };
    decltype(&::freeaddrinfo) release { nullptr };
};

template <class F>
void bind(F& into, HMODULE library, const char* name) {
    into = reinterpret_cast<F>(reinterpret_cast<void*>(::GetProcAddress(library, name)));
}

const Sockets& sockets() {
    static const Sockets loaded = [] {
        Sockets out;
        const HMODULE library = ::LoadLibraryExW(L"ws2_32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) return out;
        decltype(&::WSAStartup) start = nullptr;
        bind(start, library, "WSAStartup");
        WSADATA data{};
        if (!start || start(MAKEWORD(2, 2), &data) != 0) return out;
        bind(out.find, library, "getaddrinfo");
        bind(out.release, library, "freeaddrinfo");
        return out;
    }();
    return loaded;
}

}  // namespace

std::vector<Ip> resolve(const std::string& name) {
    const auto& s = sockets();
    std::vector<Ip> out;
    ::addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;    // each address once
    ::addrinfo* found = nullptr;
    if (!s.find || !s.release || s.find(name.c_str(), nullptr, &hints, &found) != 0) return out;
    for (const auto* one = found; one && out.size() < 16; one = one->ai_next) {
        const auto& address = reinterpret_cast<const ::sockaddr_in*>(one->ai_addr)->sin_addr;
        const auto* b = reinterpret_cast<const unsigned char*>(&address);    // in the network's order
        out.push_back(packet::ip(b[0], b[1], b[2], b[3]));
    }
    s.release(found);
    return out;
}

}  // namespace openhal::net::user::native
