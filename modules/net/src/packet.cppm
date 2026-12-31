// openhal.net.packet: the frames a user network answers and makes: Ethernet, ARP, IPv4 with ICMP, UDP and
// TCP, and the two protocols it serves itself, DHCP and DNS. Every reader takes untrusted bytes and gives
// nothing where they are not what they claim.
export module openhal.net.packet;

import std;

export namespace openhal::net::packet {

using Bytes = std::span<const std::byte>;
using Frame = std::vector<std::byte>;
using Mac = std::array<std::uint8_t, 6>;
using Ip = std::uint32_t;    // an IPv4 address, the first byte highest

constexpr Ip ip(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) { return a << 24 | b << 16 | c << 8 | d; }
std::string text(Ip address);
std::optional<Ip> read_ip(std::string_view text);    // four numbers with points between, and nothing else

inline constexpr std::uint16_t kArp = 0x0806, kIpv4 = 0x0800;
inline constexpr std::uint8_t  kIcmp = 1, kTcp = 6, kUdp = 17;
inline constexpr std::uint8_t  kFin = 1, kSyn = 2, kRst = 4, kPsh = 8, kAck = 16;    // TCP's flags

struct Ethernet {
    Mac           destination {}, source {};
    std::uint16_t type { 0 };
    Bytes         payload;
};
std::optional<Ethernet> ethernet(Bytes frame);

struct Arp {
    std::uint16_t operation { 0 };    // 1 asks, 2 answers
    Mac           sender {};
    Ip            sender_ip { 0 }, target_ip { 0 };
};
std::optional<Arp> arp(Bytes payload);

// An IPv4 packet whole in one frame: a fragment is not given.
struct Ipv4 {
    Ip            source { 0 }, destination { 0 };
    std::uint8_t  protocol { 0 };
    Bytes         header, payload;
};
std::optional<Ipv4> ipv4(Bytes payload);

struct Segment {
    std::uint16_t                source_port { 0 }, destination_port { 0 };
    std::uint32_t                sequence { 0 }, acknowledged { 0 };
    std::uint8_t                 flags { 0 };
    std::uint16_t                window { 0 };
    std::optional<std::uint16_t> mss;    // of a SYN
    Bytes                        payload;
};
std::optional<Segment> tcp(const Ipv4& packet);

struct Datagram {
    std::uint16_t source_port { 0 }, destination_port { 0 };
    Bytes         payload;
};
std::optional<Datagram> udp(const Ipv4& packet);

struct Dhcp {
    std::uint8_t  type { 0 };    // option 53: 1 discover, 3 request
    std::uint32_t transaction { 0 };
    std::uint16_t flags { 0 };
    Mac           client {};
};
std::optional<Dhcp> dhcp(Bytes payload);

struct Query {
    std::uint16_t id { 0 }, flags { 0 };
    // In lower case, without the last dot: letters, digits, `-`, `_` and `.`. Empty where what was asked is no
    // such name, so that nothing later reads it as another one than the owner was asked about.
    std::string   name;
    std::uint16_t type { 0 };
    Frame         question;    // as asked, to be said again in the answer
};
// A query of one question; nothing for what does not read as one.
std::optional<Query> dns(Bytes payload);

// ── what is made ────────────────────────────────────────────────────

Frame arp_answer(const Arp& asked, const Mac& own);
// Who has `ip`? To every card, from `own`, whose address is `own_ip`.
Frame arp_question(const Mac& own, Ip own_ip, Ip ip);
// A frame holding an IPv4 packet with `body` of `protocol`.
Frame ip_frame(const Mac& to, const Mac& from, Ip source, Ip destination, std::uint8_t protocol, Bytes body);
// A segment with its checksum; `mss` goes with a SYN.
Frame segment(Ip source, Ip destination, const Segment& header, Bytes payload);
Frame datagram(Ip source, Ip destination, std::uint16_t source_port, std::uint16_t destination_port, Bytes payload);
Frame echo_reply(Bytes request);    // of an ICMP echo request
Frame unreachable(const Ipv4& refused);    // ICMP: administratively prohibited

struct Lease {
    Ip            yours { 0 }, server { 0 }, mask { 0 }, router { 0 }, dns { 0 };
    std::uint16_t mtu { 1500 };
};
// The answer to `asked` of DHCP message type `type` (2 offers, 5 acknowledges).
Frame dhcp_answer(const Dhcp& asked, std::uint8_t type, const Lease& lease);
// The answer to `query`: code 0 with `addresses` for a query of them (none for any other type), or an error.
Frame dns_answer(const Query& query, std::uint8_t code, std::span<const Ip> addresses);
// The answer to what does not read as a query: FORMERR; nothing for what is no query at all.
std::optional<Frame> dns_unread(Bytes payload);

}  // namespace openhal::net::packet

module :private;

namespace openhal::net::packet {

namespace {

std::uint32_t at8(Bytes b, std::size_t at) { return std::to_integer<std::uint32_t>(b[at]); }
std::uint16_t at16(Bytes b, std::size_t at) { return static_cast<std::uint16_t>(at8(b, at) << 8 | at8(b, at + 1)); }
std::uint32_t at32(Bytes b, std::size_t at) { return std::uint32_t{at16(b, at)} << 16 | at16(b, at + 2); }

void put8(Frame& f, std::uint32_t v) { f.push_back(static_cast<std::byte>(v)); }
void put16(Frame& f, std::uint32_t v) { put8(f, v >> 8), put8(f, v); }
void put32(Frame& f, std::uint32_t v) { put16(f, v >> 16), put16(f, v); }
void put(Frame& f, Bytes b) { f.append_range(b); }
void put(Frame& f, const Mac& mac) {
    for (const auto b : mac) put8(f, b);
}
void set16(Frame& f, std::size_t at, std::uint16_t v) {
    f[at] = static_cast<std::byte>(v >> 8);
    f[at + 1] = static_cast<std::byte>(v);
}

Mac mac_at(Bytes b, std::size_t at) {
    Mac mac;
    for (std::size_t i = 0; i < 6; ++i) mac[i] = static_cast<std::uint8_t>(at8(b, at + i));
    return mac;
}

// The ones' complement sum of 16-bit words, before it is folded and turned over.
std::uint32_t summed(Bytes b, std::uint32_t sum = 0) {
    std::size_t i = 0;
    for (; i + 1 < b.size(); i += 2) sum += at16(b, i);
    if (i < b.size()) sum += at8(b, i) << 8;
    return sum;
}
std::uint16_t folded(std::uint32_t sum) {
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return static_cast<std::uint16_t>(~sum);
}
std::uint32_t pseudo(Ip source, Ip destination, std::uint8_t protocol, std::size_t length) {
    return (source >> 16) + (source & 0xffff) + (destination >> 16) + (destination & 0xffff) + protocol + static_cast<std::uint32_t>(length);
}

}  // namespace

std::string text(Ip a) { return std::format("{}.{}.{}.{}", a >> 24, a >> 16 & 255, a >> 8 & 255, a & 255); }

std::optional<Ip> read_ip(std::string_view text) {
    Ip out = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned one = 0;
        const auto [end, wrong] = std::from_chars(text.data(), text.data() + text.size(), one);
        const auto length = static_cast<std::size_t>(end - text.data());
        if (wrong != std::errc{} || one > 255 || length > 3) return std::nullopt;
        out = out << 8 | one;
        text.remove_prefix(length);
        if (i < 3 && !text.starts_with('.')) return std::nullopt;
        if (i < 3) text.remove_prefix(1);
    }
    return text.empty() ? std::optional(out) : std::nullopt;
}

std::optional<Ethernet> ethernet(Bytes frame) {
    if (frame.size() < 14) return std::nullopt;
    return Ethernet{mac_at(frame, 0), mac_at(frame, 6), at16(frame, 12), frame.subspan(14)};
}

std::optional<Arp> arp(Bytes p) {
    // Ethernet and IPv4: hardware 1, protocol 0x0800, addresses of 6 and 4.
    if (p.size() < 28 || at16(p, 0) != 1 || at16(p, 2) != kIpv4 || at8(p, 4) != 6 || at8(p, 5) != 4) return std::nullopt;
    return Arp{at16(p, 6), mac_at(p, 8), at32(p, 14), at32(p, 24)};
}

std::optional<Ipv4> ipv4(Bytes p) {
    if (p.size() < 20 || at8(p, 0) >> 4 != 4) return std::nullopt;
    const std::size_t header = (at8(p, 0) & 15) * 4, total = at16(p, 2);
    if (header < 20 || total < header || total > p.size() || folded(summed(p.first(header))) != 0) return std::nullopt;
    if (at16(p, 6) & 0x3fff) return std::nullopt;    // more fragments, or an offset
    return Ipv4{at32(p, 12), at32(p, 16), static_cast<std::uint8_t>(at8(p, 9)), p.first(header), p.subspan(header, total - header)};
}

std::optional<Segment> tcp(const Ipv4& packet) {
    const Bytes s = packet.payload;
    if (s.size() < 20 || folded(summed(s, pseudo(packet.source, packet.destination, kTcp, s.size()))) != 0) return std::nullopt;
    const std::size_t header = (at8(s, 12) >> 4) * 4;
    if (header < 20 || header > s.size()) return std::nullopt;
    Segment out{at16(s, 0), at16(s, 2), at32(s, 4), at32(s, 8), static_cast<std::uint8_t>(at8(s, 13) & 0x3f), at16(s, 14), {},
                s.subspan(header)};
    for (std::size_t i = 20; i < header;) {
        const auto kind = at8(s, i);
        if (kind == 0) break;
        if (kind == 1) {
            ++i;
            continue;
        }
        if (i + 1 >= header || at8(s, i + 1) < 2 || i + at8(s, i + 1) > header) break;
        if (kind == 2 && at8(s, i + 1) == 4) out.mss = at16(s, i + 2);
        i += at8(s, i + 1);
    }
    return out;
}

std::optional<Datagram> udp(const Ipv4& packet) {
    const Bytes d = packet.payload;
    if (d.size() < 8) return std::nullopt;
    const std::size_t length = at16(d, 4);
    if (length < 8 || length > d.size()) return std::nullopt;
    if (at16(d, 6) && folded(summed(d.first(length), pseudo(packet.source, packet.destination, kUdp, length))) != 0) return std::nullopt;
    return Datagram{at16(d, 0), at16(d, 2), d.subspan(8, length - 8)};
}

std::optional<Dhcp> dhcp(Bytes p) {
    if (p.size() < 241 || at8(p, 0) != 1 || at8(p, 1) != 1 || at8(p, 2) != 6 || at32(p, 236) != 0x63825363) return std::nullopt;
    Dhcp out{0, at32(p, 4), at16(p, 10), mac_at(p, 28)};
    for (std::size_t i = 240; i + 1 < p.size() && at8(p, i) != 255;) {
        const auto option = at8(p, i);
        if (option == 0) {
            ++i;
            continue;
        }
        const std::size_t length = at8(p, i + 1);
        if (i + 2 + length > p.size()) break;
        if (option == 53 && length == 1) out.type = static_cast<std::uint8_t>(at8(p, i + 2));
        i += 2 + length;
    }
    return out.type ? std::optional(out) : std::nullopt;
}

std::optional<Query> dns(Bytes p) {
    // A query (not a response) of one question.
    if (p.size() < 17 || (at16(p, 2) & 0x8000) || at16(p, 4) != 1) return std::nullopt;
    Query out{at16(p, 0), at16(p, 2), {}, 0, {}};
    bool named = true;
    std::size_t i = 12;
    for (; i < p.size() && at8(p, i) != 0; i += 1 + at8(p, i)) {
        const std::size_t length = at8(p, i);
        if (length > 63 || i + 1 + length >= p.size() || out.name.size() + length > 253) return std::nullopt;
        if (!out.name.empty()) out.name += '.';
        for (std::size_t k = 0; k < length; ++k) {
            const char c = static_cast<char>(at8(p, i + 1 + k));
            const char lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            named = named && ((lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9') || lower == '-' || lower == '_');
            out.name += lower;
        }
    }
    if (i + 5 > p.size()) return std::nullopt;
    if (!named) out.name.clear();
    out.type = at16(p, i + 1);
    out.question.assign(p.begin() + 12, p.begin() + static_cast<std::ptrdiff_t>(i + 5));
    return out;
}

Frame arp_answer(const Arp& asked, const Mac& own) {
    Frame f;
    put(f, asked.sender);
    put(f, own);
    put16(f, kArp);
    put16(f, 1), put16(f, kIpv4), put8(f, 6), put8(f, 4), put16(f, 2);
    put(f, own), put32(f, asked.target_ip);
    put(f, asked.sender), put32(f, asked.sender_ip);
    return f;
}

Frame arp_question(const Mac& own, Ip own_ip, Ip ip) {
    Frame f;
    Mac   all;
    all.fill(0xff);
    put(f, all);
    put(f, own);
    put16(f, kArp);
    put16(f, 1), put16(f, kIpv4), put8(f, 6), put8(f, 4), put16(f, 1);
    put(f, own), put32(f, own_ip);
    put(f, Mac{}), put32(f, ip);
    return f;
}

Frame ip_frame(const Mac& to, const Mac& from, Ip source, Ip destination, std::uint8_t protocol, Bytes body) {
    Frame f;
    put(f, to);
    put(f, from);
    put16(f, kIpv4);
    put8(f, 0x45), put8(f, 0), put16(f, static_cast<std::uint32_t>(20 + body.size()));
    put16(f, 0), put16(f, 0x4000);    // not to be fragmented
    put8(f, 64), put8(f, protocol), put16(f, 0);
    put32(f, source), put32(f, destination);
    set16(f, 24, folded(summed(Bytes(f).subspan(14, 20))));
    put(f, body);
    return f;
}

Frame segment(Ip source, Ip destination, const Segment& h, Bytes payload) {
    Frame s;
    put16(s, h.source_port), put16(s, h.destination_port);
    put32(s, h.sequence), put32(s, h.acknowledged);
    put8(s, (h.mss ? 6u : 5u) << 4), put8(s, h.flags);
    put16(s, h.window), put16(s, 0), put16(s, 0);
    if (h.mss) put8(s, 2), put8(s, 4), put16(s, *h.mss);
    put(s, payload);
    set16(s, 16, folded(summed(s, pseudo(source, destination, kTcp, s.size()))));
    return s;
}

Frame datagram(Ip source, Ip destination, std::uint16_t source_port, std::uint16_t destination_port, Bytes payload) {
    Frame d;
    put16(d, source_port), put16(d, destination_port), put16(d, static_cast<std::uint32_t>(8 + payload.size())), put16(d, 0);
    put(d, payload);
    const auto sum = folded(summed(d, pseudo(source, destination, kUdp, d.size())));
    set16(d, 6, sum ? sum : 0xffff);
    return d;
}

Frame echo_reply(Bytes request) {
    Frame r(request.begin(), request.end());
    r[0] = std::byte{0};
    set16(r, 2, 0);
    set16(r, 2, folded(summed(r)));
    return r;
}

Frame unreachable(const Ipv4& refused) {
    Frame m;
    put8(m, 3), put8(m, 13), put16(m, 0), put32(m, 0);
    put(m, refused.header);
    put(m, refused.payload.first(std::min<std::size_t>(8, refused.payload.size())));
    set16(m, 2, folded(summed(m)));
    return m;
}

Frame dhcp_answer(const Dhcp& asked, std::uint8_t type, const Lease& lease) {
    Frame m;
    put8(m, 2), put8(m, 1), put8(m, 6), put8(m, 0);
    put32(m, asked.transaction), put16(m, 0), put16(m, asked.flags);
    put32(m, 0), put32(m, lease.yours), put32(m, lease.server), put32(m, 0);
    put(m, asked.client);
    m.resize(236);
    put32(m, 0x63825363);
    const auto option = [&](std::uint8_t code, std::uint32_t value, std::uint8_t length = 4) {
        put8(m, code), put8(m, length);
        for (int i = length - 1; i >= 0; --i) put8(m, value >> (8 * i));
    };
    option(53, type, 1);
    option(54, lease.server);
    option(51, 86400);
    option(1, lease.mask);
    option(3, lease.router);
    option(6, lease.dns);
    option(26, lease.mtu, 2);
    put8(m, 255);
    if (m.size() < 300) m.resize(300);
    return m;
}

std::optional<Frame> dns_unread(Bytes p) {
    if (p.size() < 4 || (at16(p, 2) & 0x8000)) return std::nullopt;    // an answer is never answered
    Frame m;
    put16(m, at16(p, 0)), put16(m, 0x8081), put32(m, 0), put32(m, 0);
    return m;
}

Frame dns_answer(const Query& query, std::uint8_t code, std::span<const Ip> addresses) {
    const bool listed = code == 0 && query.type == 1;
    const std::size_t count = listed ? std::min<std::size_t>(addresses.size(), 16) : 0;
    Frame m;
    put16(m, query.id);
    put16(m, 0x8000u | (query.flags & 0x0100u) | 0x0080u | code);    // a response; recursion desired and available
    put16(m, 1), put16(m, static_cast<std::uint32_t>(count)), put16(m, 0), put16(m, 0);
    put(m, query.question);
    for (std::size_t i = 0; i < count; ++i) {
        put16(m, 0xc00c);    // the question's name
        put16(m, 1), put16(m, 1), put32(m, 60), put16(m, 4), put32(m, addresses[i]);
    }
    return m;
}

}  // namespace openhal::net::packet
