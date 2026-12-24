// openhal.net.user driven by a guest of the test's own: a small stack that asks for its address, looks up
// names, pings, and opens connections to servers on the loopback, behind a function that records what it was
// asked.
import std;
import mcpplibs.mtest;
import openkal.conn;
import openkal.datagram;
import openkal.stream;
import openkal.timeout;
import openkal.types;
import openhal.net.packet;
import openhal.net.user;

using namespace mcpplibs::mtest;
using namespace openhal::net;
using packet::Bytes;
using packet::Frame;
using packet::Ip;

namespace {

constexpr packet::Mac kMine{0x02, 0, 0, 0, 0, 0x15};
constexpr auto        kPatience = std::chrono::seconds(10);
constexpr std::uint64_t kBound = 10'000'000'000;    // for what openkal waits

Frame bytes(std::string_view s) {
    Frame f(s.size());
    std::ranges::transform(s, f.begin(), [](char c) { return static_cast<std::byte>(c); });
    return f;
}
std::string text(Bytes b) { return std::string(reinterpret_cast<const char*>(b.data()), b.size()); }
std::uint32_t at(Bytes b, std::size_t i) { return std::to_integer<std::uint32_t>(b[i]); }

// The test's own sum, so that what the network makes is not judged by what made it.
bool sums(Bytes b, std::uint32_t start = 0) {
    std::uint32_t sum = start;
    for (std::size_t i = 0; i < b.size(); ++i) sum += at(b, i) << (i % 2 ? 0 : 8);
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return sum == 0xffff;
}
bool sound(Bytes frame) {
    const auto ethernet = packet::ethernet(frame);
    if (!ethernet || ethernet->type != packet::kIpv4) return ethernet.has_value();
    const auto p = ethernet->payload;
    if (p.size() < 20 || !sums(p.first(20))) return false;
    const std::size_t length = (at(p, 2) << 8 | at(p, 3)) - 20;
    const auto body = p.subspan(20, length);
    if (at(p, 9) == packet::kIcmp) return sums(body);
    std::uint32_t pseudo = at(p, 9) + static_cast<std::uint32_t>(length);
    for (std::size_t i = 12; i < 20; i += 2) pseudo += at(p, i) << 8 | at(p, i + 1);
    return sums(body, pseudo);
}

// Who has `address`? Asked of everyone.
Frame who_has(Ip address) {
    Frame f(42, std::byte{0xff});
    std::size_t i = 6;
    for (const int v : {2, 0, 0, 0, 0, 0x15, 0x08, 0x06, 0, 1, 0x08, 0, 6, 4, 0, 1, 2, 0, 0, 0, 0, 0x15, 10, 0, 2, 15, 0, 0, 0, 0, 0, 0})
        f[i++] = static_cast<std::byte>(v);
    for (int shift = 24; shift >= 0; shift -= 8) f[i++] = static_cast<std::byte>(address >> shift);
    return f;
}

struct Guest {
    std::mutex              mutex;
    std::condition_variable arrived;
    std::deque<Frame>       in;
    bool                    full{false};    // a card with no buffer
    user::Network           network;

    explicit Guest(user::Options options)
        : network(std::move(options), [this](Bytes frame) {
              const std::scoped_lock held{mutex};
              if (full) return false;
              in.emplace_back(frame.begin(), frame.end());
              arrived.notify_all();
              return true;
          }) {}

    std::optional<Frame> next() {
        std::unique_lock held{mutex};
        if (!arrived.wait_for(held, kPatience, [this] { return !in.empty(); })) return std::nullopt;
        auto frame = std::move(in.front());
        in.pop_front();
        expect(sound(frame)) << "a frame whose sums are wrong";
        return frame;
    }

    void send(Ip to, std::uint8_t protocol, Bytes body, Ip from = user::kGuest) {
        network.from_guest(packet::ip_frame(user::kGatewayAddress, kMine, from, to, protocol, body));
    }
    void send_udp(Ip to, std::uint16_t from_port, std::uint16_t to_port, Bytes body) {
        send(to, packet::kUdp, packet::datagram(user::kGuest, to, from_port, to_port, body));
    }

    // The next datagram for the guest: where it came from, and what it holds.
    struct Got {
        Ip            from{0};
        std::uint16_t port{0};
        std::uint8_t  protocol{0};
        Frame         body;
    };
    std::optional<Got> packet_in() {
        auto frame = next();
        while (frame && packet::ethernet(*frame)->type != packet::kIpv4) frame = next();
        if (!frame) return std::nullopt;
        const auto ip = packet::ipv4(packet::ethernet(*frame)->payload);
        if (!ip) return std::nullopt;
        if (ip->protocol != packet::kUdp) return Got{ip->source, 0, ip->protocol, {ip->payload.begin(), ip->payload.end()}};
        const auto d = packet::udp(*ip);
        if (!d) return std::nullopt;
        return Got{ip->source, d->source_port, ip->protocol, {d->payload.begin(), d->payload.end()}};
    }

    // A name asked of 10.0.2.3: the answer's code and the addresses it lists.
    std::pair<int, std::vector<Ip>> ask(std::string_view name, std::uint16_t type = 1) {
        Frame q = bytes(std::string_view("\x12\x34\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00", 12));
        for (const auto label : std::views::split(name, '.')) {
            q.push_back(static_cast<std::byte>(label.size()));
            q.append_range(bytes(std::string_view(label.begin(), label.end())));
        }
        for (const int b : {0, type >> 8, type & 255, 0, 1}) q.push_back(static_cast<std::byte>(b));
        send_udp(user::kNames, 5353, 53, q);
        const auto got = packet_in();
        if (!got || got->port != 53 || got->body.size() < q.size()) return {-1, {}};
        std::vector<Ip> addresses;
        const Bytes a = got->body;
        for (std::size_t i = 0, record = q.size(); i < (at(a, 6) << 8 | at(a, 7)) && record + 16 <= a.size(); ++i, record += 16)
            addresses.push_back(at(a, record + 12) << 24 | at(a, record + 13) << 16 | at(a, record + 14) << 8 | at(a, record + 15));
        return {static_cast<int>(at(a, 3) & 15), addresses};
    }
};

// The guest's end of one connection: it keeps to the window it is given and acknowledges what arrives.
struct Tcp {
    Guest&        guest;
    std::uint16_t port;
    Ip            to;
    std::uint16_t to_port;
    std::uint32_t sent{1000}, acknowledged{1000}, expected{0};
    std::uint16_t window{0};
    std::uint16_t offered{65535};
    std::string   received;
    bool          open{false}, ended{false}, reset{false};

    void segment(std::uint8_t flags, Bytes payload = {}) {
        packet::Segment s{.source_port = port, .destination_port = to_port, .sequence = sent, .acknowledged = expected,
                          .flags = flags, .window = offered};
        if (flags & packet::kSyn) s.mss = 1460;
        guest.send(to, packet::kTcp, packet::segment(user::kGuest, to, s, payload));
        sent += static_cast<std::uint32_t>(payload.size()) + ((flags & (packet::kSyn | packet::kFin)) ? 1 : 0);
    }

    // Takes the next segment of this connection.
    bool step() {
        const auto got = guest.packet_in();
        if (!got || got->protocol != packet::kTcp) return false;
        const auto s = packet::tcp(packet::Ipv4{got->from, user::kGuest, packet::kTcp, {}, got->body});
        if (!s || got->from != to || s->source_port != to_port || s->destination_port != port) return false;
        if (s->flags & packet::kRst) {
            reset = true;
            if (s->flags & packet::kAck) expect(eq(s->acknowledged, sent));
            return true;
        }
        if (s->flags & packet::kSyn) {
            open = true;
            expected = s->sequence + 1;
            acknowledged = s->acknowledged;
            window = s->window;
            segment(packet::kAck);
            return true;
        }
        acknowledged = s->acknowledged;
        window = s->window;
        const bool fin = s->flags & packet::kFin;
        if (s->sequence == expected && (!s->payload.empty() || fin)) {
            received += text(s->payload);
            expected += static_cast<std::uint32_t>(s->payload.size()) + fin;
            ended = ended || fin;
            segment(packet::kAck);
        }
        return true;
    }

    // A segment at a place of its own, out of the run of what was sent: a probe, or a mistake. It
    // acknowledges `ahead` bytes more than have arrived.
    void stray(std::uint32_t sequence, std::uint8_t flags = packet::kAck, std::uint32_t ahead = 0) {
        const packet::Segment s{.source_port = port, .destination_port = to_port, .sequence = sequence, .acknowledged = expected + ahead,
                                .flags = flags, .window = offered};
        guest.send(to, packet::kTcp, packet::segment(user::kGuest, to, s, {}));
    }
    bool connect() {
        segment(packet::kSyn);
        return step() && open;
    }
    // Sends all of `data`, as the window takes it.
    bool send(std::string_view data) {
        std::size_t done = 0;
        while (done < data.size()) {
            const std::uint32_t outstanding = sent - acknowledged;
            if (outstanding >= window) {
                if (!step() || reset) return false;
                continue;
            }
            const auto n = std::min<std::size_t>({data.size() - done, 1460, window - outstanding});
            segment(packet::kAck | packet::kPsh, bytes(data.substr(done, n)));
            done += n;
        }
        return true;
    }
    bool receive(std::size_t size) {
        while (received.size() < size && !ended)
            if (!step() || reset) return false;
        return received.size() >= size;
    }
};

kal_endpoint loopback(std::uint16_t port = 0) {
    kal_endpoint e{};
    e.addr[0] = 127, e.addr[3] = 1;
    e.addr_len = 4;
    e.port = port;
    return e;
}

// A server on the loopback that takes one connection and does `work` with its stream.
struct Server {
    kal_listener  listener{};
    std::uint16_t port{0};
    std::thread   thread;

    explicit Server(std::function<void(kal_conn)> work = {}) {
        const auto address = loopback();
        const auto made = kal::conn::listen(kal::conn::stream, kal::conn::at(address));
        if (made.e != kal_ok) return;
        listener = made.l;
        port = static_cast<std::uint16_t>(kal::conn::local(listener).ep.port);
        if (!work) return;
        thread = std::thread([this, work = std::move(work)] {
            const auto one = kal::timeout::accept(listener, kBound);
            if (one.e != kal_ok) return;
            work(one.c);
            kal::conn::close(one.c);
        });
    }
    ~Server() {
        if (thread.joinable()) thread.join();
        if (listener.h) kal::conn::close(listener);
    }
};

// What the server reads until the guest stops sending; then it says so and closes.
void echo(kal_conn conn) {
    std::array<char, 4096> buffer;
    const auto stream = kal::conn::stream_of(conn);
    std::size_t total = 0;
    for (;;) {
        const auto n = kal_stream_read(stream, buffer.data(), buffer.size());
        if (n <= 0) break;
        total += static_cast<std::size_t>(n);
        if (kal_stream_write(stream, buffer.data(), static_cast<kal_uintptr>(n)) != n) return;
    }
    const auto end = std::format("end after {}", total);
    kal_stream_write(stream, end.data(), end.size());
}

// What the owner was asked: a name alone is `name/:0`, a connection `host/address:port`.
struct Asked {
    std::mutex               mutex;
    std::vector<std::string> all;
    user::May answering(bool answer) {
        return [this, answer](std::string_view host, std::string_view address, std::uint16_t port) {
            const std::scoped_lock held{mutex};
            all.push_back(std::format("{}/{}:{}", host, address, port));
            return answer;
        };
    }
    bool has(std::string_view host, std::string_view address, std::uint16_t port) {
        const std::scoped_lock held{mutex};
        return std::ranges::contains(all, std::format("{}/{}:{}", host, address, port));
    }
};

}  // namespace

UTest Net__AGuestIsGivenItsAddressAndPingsItsGateway{"Net.AGuestIsGivenItsAddressAndPingsItsGateway",
    tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Guest guest({});
    guest.network.from_guest(who_has(user::kGateway));
    const auto answer = guest.next();
    expect(fatal(answer.has_value()));
    const auto arp = packet::arp(packet::ethernet(*answer)->payload);
    expect(fatal(arp.has_value()));
    expect(eq(arp->operation, 2) && arp->sender == user::kGatewayAddress && eq(arp->sender_ip, user::kGateway));

    // DHCP: discover, then request.
    for (const auto [type, expected] : {std::pair{1, 2}, std::pair{3, 5}}) {
        Frame m(240);
        m[0] = std::byte{1}, m[1] = std::byte{1}, m[2] = std::byte{6}, m[4] = std::byte{0x42};
        std::ranges::copy(bytes(std::string_view("\x02\0\0\0\0\x15", 6)), m.begin() + 28);
        std::ranges::copy(bytes("\x63\x82\x53\x63"), m.begin() + 236);
        for (const int b : {53, 1, type, 255}) m.push_back(static_cast<std::byte>(b));
        const auto everyone = packet::ip(255, 255, 255, 255);
        guest.send(everyone, packet::kUdp, packet::datagram(0, everyone, 68, 67, m), 0);
        const auto got = guest.packet_in();
        expect(fatal(got.has_value() && got->port == 67 && got->body.size() > 250));
        const Bytes a = got->body;
        expect(eq(at(a, 4), 0x42u) && eq(at(a, 16), 10u) && eq(at(a, 19), 15u));    // yours
        std::map<int, std::vector<int>> options;
        for (std::size_t i = 240; i + 1 < a.size() && at(a, i) != 255; i += 2 + at(a, i + 1))
            for (std::size_t k = 0; k < at(a, i + 1); ++k) options[at(a, i)].push_back(static_cast<int>(at(a, i + 2 + k)));
        expect(options[53] == std::vector<int>{expected});
        expect(options[3] == std::vector{10, 0, 2, 2} && options[6] == std::vector{10, 0, 2, 3});
        expect(options[1] == std::vector{255, 255, 255, 0} && options[26] == std::vector{5, 220});
    }

    // Ping the gateway.
    Frame echo_request = bytes(std::string_view("\x08\x00\x00\x00\x00\x07\x00\x01ping", 12));
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < echo_request.size(); i += 2) sum += at(echo_request, i) << 8 | at(echo_request, i + 1);
    sum = ~((sum & 0xffff) + (sum >> 16));
    echo_request[2] = static_cast<std::byte>(sum >> 8), echo_request[3] = static_cast<std::byte>(sum);
    guest.send(user::kGateway, packet::kIcmp, echo_request);
    const auto pong = guest.packet_in();
    expect(fatal(pong.has_value()));
    expect(eq(at(pong->body, 0), 0u) && text(Bytes(pong->body).subspan(8)) == "ping");
}};

UTest Net__ANameIsAskedOfTheOwnerBeforeTheHost{"Net.ANameIsAskedOfTheOwnerBeforeTheHost", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Asked asked;
    std::mutex mutex;
    std::vector<std::string> resolved;
    user::Options options;
    options.may = [&](std::string_view host, std::string_view address, std::uint16_t port) {
        return asked.answering(host != "secret.test")(host, address, port);
    };
    options.resolve = [&](const std::string& name) -> std::vector<Ip> {
        const std::scoped_lock held{mutex};
        resolved.push_back(name);
        if (name == "far.test") return {packet::ip(192, 0, 2, 7), packet::ip(127, 0, 0, 1)};
        return {};
    };
    options.names = {{"given.test", packet::ip(192, 0, 2, 9)}};
    Guest guest(std::move(options));
    expect(guest.ask("given.test") == std::pair{0, std::vector<Ip>{packet::ip(192, 0, 2, 9)}});
    expect(!asked.has("given.test", "", 0));
    // The host's loopback is not among a name's addresses.
    expect(guest.ask("Far.Test") == std::pair{0, std::vector<Ip>{packet::ip(192, 0, 2, 7)}});
    expect(asked.has("far.test", "", 0));
    expect(eq(guest.ask("gone.test").first, 3));      // no such name
    expect(eq(guest.ask("secret.test").first, 5));    // refused
    expect(guest.ask("far.test", 28) == std::pair{0, std::vector<Ip>{}});    // no address of another kind
    const std::scoped_lock held{mutex};
    expect(resolved == std::vector<std::string>{"far.test", "gone.test"});
}};

// A name the system's resolver would read as another one: a NUL ends it there, so that what an owner allowed by
// its end would not be what is asked of the resolver.
UTest Net__WhatIsNoNameIsNeitherAskedOfTheOwnerNorResolved{"Net.WhatIsNoNameIsNeitherAskedOfTheOwnerNorResolved",
    tag{"net"}, clause{"HAL-NET-USER"}, [] {
    std::mutex mutex;
    std::vector<std::string> asked, resolved;
    user::Options options;
    options.may = [&](std::string_view host, std::string_view, std::uint16_t) {
        const std::scoped_lock held{mutex};
        asked.emplace_back(host);
        return host.ends_with(".allowed.example");
    };
    options.resolve = [&](const std::string& name) -> std::vector<Ip> {
        const std::scoped_lock held{mutex};
        resolved.push_back(name);
        return {packet::ip(192, 0, 2, 7)};
    };
    Guest guest(std::move(options));
    using namespace std::string_view_literals;
    for (const auto name : {"172.17.0.1\0.allowed.example"sv, "evil.com\0.allowed.example"sv, "a b.allowed.example"sv,
                            "a/b.allowed.example"sv, "a%00.allowed.example"sv, "\xc3\xa9.allowed.example"sv})
        expect(eq(guest.ask(name).first, 3)) << name;    // no such name
    {
        const std::scoped_lock held{mutex};
        expect(asked.empty() && resolved.empty()) << asked.size() << resolved.size();
    }
    expect(eq(guest.ask("Ok_1-x.Allowed.Example").first, 0));
    const std::scoped_lock held{mutex};
    expect(asked == std::vector<std::string>{"ok_1-x.allowed.example"} && resolved == asked);
    // A query that does not read is said to be so: a label longer than one may be.
    guest.send_udp(user::kNames, 5353, 53, bytes("\x43\x21\1\0\0\1\0\0\0\0\0\0\xc0\x0c\0\1\0\1"sv));
    const auto got = guest.packet_in();
    expect(fatal(got && got->body.size() >= 12));
    expect(eq(at(got->body, 0), 0x43u) && eq(at(got->body, 1), 0x21u) && eq(at(got->body, 3) & 15, 1u));
}};

// An allowed name may resolve to this computer or to a private network: the owner sees where it leads.
UTest Net__TheOwnerIsToldWhereANameLeads{"Net.TheOwnerIsToldWhereANameLeads", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Server server;    // listening, and never reached
    Asked asked;
    // Refuses every address of this computer and of 192.168.0.0/16, whatever name led there.
    user::Options options{.loopback = true};
    options.may = [&](std::string_view host, std::string_view address, std::uint16_t port) {
        asked.answering(true)(host, address, port);
        return !address.starts_with("127.") && !address.starts_with("192.168.");
    };
    options.resolve = [](const std::string& name) -> std::vector<Ip> {
        return {name == "here.allowed.example" ? packet::ip(127, 0, 0, 1) : packet::ip(192, 168, 1, 10)};
    };
    Guest guest(std::move(options));
    expect(guest.ask("here.allowed.example") == std::pair{0, std::vector<Ip>{user::kGateway}});
    expect(guest.ask("inside.allowed.example") == std::pair{0, std::vector<Ip>{packet::ip(192, 168, 1, 10)}});
    expect(asked.has("here.allowed.example", "", 0));
    Tcp here{guest, 40010, user::kGateway, server.port};
    expect(!here.connect() && here.reset);
    expect(asked.has("here.allowed.example", "127.0.0.1", server.port));
    Tcp inside{guest, 40011, packet::ip(192, 168, 1, 10), 80};
    expect(!inside.connect() && inside.reset);
    expect(asked.has("inside.allowed.example", "192.168.1.10", 80));
}};

UTest Net__AConnectionCarriesBytesBothWaysAndHalfCloses{"Net.AConnectionCarriesBytesBothWaysAndHalfCloses",
    tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Server server(echo);
    expect(fatal(server.port != 0));
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    Tcp tcp{guest, 40000, user::kGateway, server.port};
    expect(fatal(tcp.connect()));
    expect(asked.has("127.0.0.1", "127.0.0.1", server.port));
    // More than the window holds, so that both directions fill and empty it.
    std::string data(300'000, ' ');
    for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<char>('a' + i % 23);
    for (std::size_t done = 0; done < data.size(); done += 100'000) {
        expect(fatal(tcp.send(std::string_view(data).substr(done, 100'000))));
        expect(fatal(tcp.receive(done + 100'000)));
    }
    expect(tcp.received == data);
    // The guest stops sending; what the server says afterwards still arrives, and then its end.
    tcp.segment(packet::kAck | packet::kFin);
    while (!tcp.ended && tcp.step()) {}
    expect(tcp.ended);
    expect(tcp.received.substr(data.size()) == "end after 300000") << tcp.received.substr(data.size());
    // Both ends closed: what comes for it now has no connection.
    tcp.segment(packet::kAck);
    while (!tcp.reset && tcp.step()) {}
    expect(tcp.reset);
}};

// What Linux sends to learn whether the other end is there (a keepalive, and a probe of a closed window: empty,
// one byte back) and what has no place in the connection are answered with an acknowledgement, never with a
// reset (RFC 9293 3.10.7.4).
UTest Net__WhatProbesAConnectionIsAnswered{"Net.WhatProbesAConnectionIsAnswered", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    std::binary_semaphore read_now{0};
    Server server([&](kal_conn conn) {
        std::ignore = read_now.try_acquire_for(kPatience * 3);    // until then it reads nothing
        std::vector<char> buffer(65536);
        while (kal_stream_read(kal::conn::stream_of(conn), buffer.data(), buffer.size()) > 0) {}
    });
    expect(fatal(server.port != 0));
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    Tcp tcp{guest, 40100, user::kGateway, server.port};
    expect(fatal(tcp.connect()));
    const auto answered = [&] { return tcp.step() && !tcp.reset && tcp.acknowledged == tcp.sent; };
    tcp.stray(tcp.sent - 1);
    expect(fatal(answered())) << "a keepalive";
    tcp.stray(tcp.sent, packet::kAck, 100);
    expect(fatal(answered())) << "an acknowledgement of what was never sent";
    tcp.stray(tcp.sent + 100'000, packet::kSyn);
    expect(fatal(answered())) << "an opening of what is open";
    // The server stops reading: the window closes, and the probes of it are answered.
    const std::string chunk(1460, 'x');
    while (tcp.window > 0)
        if (const std::uint32_t taken = tcp.sent - tcp.acknowledged; taken < tcp.window)
            tcp.segment(packet::kAck | packet::kPsh, bytes(std::string_view(chunk).substr(0, tcp.window - taken)));
        else if (!tcp.step()) break;
    while (tcp.acknowledged != tcp.sent && tcp.step()) {}
    expect(fatal(tcp.window == 0));
    for (int probe = 0; probe < 3; ++probe) {
        tcp.stray(tcp.sent - 1);
        expect(fatal(answered())) << "a probe of a closed window";
    }
    read_now.release();
    while (tcp.window == 0 && tcp.step()) {}
    expect(tcp.window > 0 && !tcp.reset);
}};

UTest Net__AGuestThatHadNoRoomLosesNothing{"Net.AGuestThatHadNoRoomLosesNothing", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    const std::string data(20'000, 'r');
    std::binary_semaphore written{0};
    Server server([&](kal_conn conn) {
        kal_stream_write(kal::conn::stream_of(conn), data.data(), data.size());
        written.release();
    });
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    Tcp tcp{guest, 40001, user::kGateway, server.port};
    expect(fatal(tcp.connect()));
    {
        const std::scoped_lock held{guest.mutex};
        guest.full = true;
    }
    expect(written.try_acquire_for(kPatience));
    {
        const std::scoped_lock held{guest.mutex};
        guest.full = false;
    }
    guest.network.room();
    expect(tcp.receive(data.size()));
    while (!tcp.ended && tcp.step()) {}
    expect(tcp.received == data && tcp.ended);
}};

UTest Net__WhatIsNotAllowedIsRefused{"Net.WhatIsNotAllowedIsRefused", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Server server;    // listening, and never reached
    Asked asked;
    user::Options options{.may = asked.answering(false), .loopback = true};
    options.names = {{"named.test", packet::ip(192, 0, 2, 1)}};
    Guest guest(std::move(options));
    Tcp by_address{guest, 40002, user::kGateway, server.port};
    expect(!by_address.connect() && by_address.reset);
    expect(asked.has("127.0.0.1", "127.0.0.1", server.port));
    // An address the guest was told for a name is asked about by that name.
    expect(eq(guest.ask("named.test").second.size(), 1u));
    Tcp by_name{guest, 40003, packet::ip(192, 0, 2, 1), 80};
    expect(!by_name.connect() && by_name.reset);
    expect(asked.has("named.test", "192.0.2.1", 80));
    // A datagram is refused as unreachable.
    guest.send_udp(user::kGateway, 4000, server.port, bytes("x"));
    const auto got = guest.packet_in();
    expect(fatal(got.has_value()));
    expect(got->protocol == packet::kIcmp && eq(at(got->body, 0), 3u) && eq(at(got->body, 1), 13u));
}};

UTest Net__TheHostsLoopbackIsNotReachedUnlessSaid{"Net.TheHostsLoopbackIsNotReachedUnlessSaid",
    tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Server server;
    Asked asked;
    Guest guest({.may = asked.answering(true)});
    std::uint16_t port = 40004;
    for (const Ip to : {user::kGateway, packet::ip(127, 0, 0, 1), packet::ip(127, 8, 8, 8), packet::ip(0, 0, 0, 0),
                        packet::ip(224, 0, 0, 1), packet::ip(10, 0, 2, 9)}) {
        Tcp tcp{guest, port++, to, server.port};
        expect(!tcp.connect() && tcp.reset) << packet::text(to);
    }
    const std::scoped_lock held{asked.mutex};
    expect(asked.all.empty());    // there is nothing to ask about
}};

UTest Net__AConnectionTheHostRefusesIsReset{"Net.AConnectionTheHostRefusesIsReset", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    std::uint16_t port = 0;
    {
        const Server gone;    // its port, where nobody listens once it is closed
        port = gone.port;
    }
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    Tcp tcp{guest, 40010, user::kGateway, port};
    expect(!tcp.connect() && tcp.reset);
    expect(asked.has("127.0.0.1", "127.0.0.1", port));
}};

UTest Net__DatagramsGoAndTheirAnswersReturn{"Net.DatagramsGoAndTheirAnswersReturn", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    const auto address = loopback();
    const auto opened = kal::datagram::open(address);
    expect(fatal(opened.e == kal_ok));
    const auto port = static_cast<std::uint16_t>(kal::datagram::local(opened.d).ep.port);
    std::thread server([&] {
        std::array<char, 2048> buffer;
        for (int i = 0; i < 2; ++i) {
            const auto got = kal::timeout::recv_from(opened.d, buffer.data(), buffer.size(), kBound);
            if (got.n < 0) return;
            kal::datagram::send_to(opened.d, buffer.data(), static_cast<kal_uintptr>(got.n), got.from);
        }
    });
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    for (const auto* word : {"first", "second"}) {
        guest.send_udp(user::kGateway, 4001, port, bytes(word));
        const auto got = guest.packet_in();
        expect(fatal(got.has_value()));
        expect(eq(got->from, user::kGateway) && eq(got->port, port) && text(got->body) == word);
    }
    server.join();
    kal_close(kal_handle{kal::kind::datagram, opened.d.h});
}};

UTest Net__AnIdleFlowSeldomWakesTheNetwork{"Net.AnIdleFlowSeldomWakesTheNetwork", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    const auto address = loopback();
    const auto opened = kal::datagram::open(address);
    expect(fatal(opened.e == kal_ok));
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    // A flow that hears nothing back.
    guest.send_udp(user::kGateway, 4002, static_cast<std::uint16_t>(kal::datagram::local(opened.d).ep.port), bytes("anyone?"));
    std::array<char, 64> buffer;
    expect(fatal(kal::timeout::recv_from(opened.d, buffer.data(), buffer.size(), kBound).n > 0));
    // A rate, so that a machine under load, where this sleep is long, does not fail it.
    const auto before = guest.network.rounds();
    const auto from = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::seconds(1));
    const auto woken = guest.network.rounds() - before;
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
    expect(lt(woken, static_cast<std::uint64_t>(milliseconds) / 20 + 10)) << woken << "wakes in" << milliseconds << "ms";
    kal_close(kal_handle{kal::kind::datagram, opened.d.h});
}};

// Gives a damaged frame sums that are right again, so that what reads beyond them is reached too.
void resum(Frame& f) {
    const auto word = [&f](std::size_t i) { return at(f, i) << 8 | at(f, i + 1); };
    const auto set = [&f](std::size_t i, std::uint32_t sum) {
        while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
        f[i] = static_cast<std::byte>(~sum >> 8), f[i + 1] = static_cast<std::byte>(~sum);
    };
    if (f.size() < 34 || word(12) != packet::kIpv4) return;
    const std::size_t total = word(16), body = 34;
    if (total < 28 || 14 + total > f.size()) return;
    const auto sum = [&](std::size_t from, std::size_t to, std::uint32_t so) {
        for (std::size_t i = from; i < to; ++i) so += at(f, i) << ((i - from) % 2 ? 0 : 8);
        return so;
    };
    f[24] = f[25] = std::byte{0};
    set(24, sum(14, body, 0));
    const auto protocol = at(f, 23);
    const std::size_t where = protocol == packet::kTcp ? 16 : protocol == packet::kUdp ? 6 : 2;
    if (where + 2 > total - 20) return;
    f[body + where] = f[body + where + 1] = std::byte{0};
    const std::uint32_t pseudo = protocol == packet::kIcmp
                                     ? 0
                                     : sum(26, 34, 0) + protocol + static_cast<std::uint32_t>(total - 20);
    set(body + where, sum(body, 14 + total, pseudo));
}

// A server that takes every connection, greets it and keeps it until the end.
struct Crowd {
    Server                server;
    std::atomic<bool>     stop{false};
    std::thread           thread;
    std::deque<kal_conn>  taken;

    Crowd() {
        thread = std::thread([this] {
            while (!stop) {
                const auto one = kal::timeout::accept(server.listener, 20'000'000);
                if (one.e != kal_ok) continue;
                kal_stream_write(kal::conn::stream_of(one.c), "hello", 5);
                taken.push_back(one.c);
                if (taken.size() > 16) {    // few enough for any system's count of open files
                    kal::conn::close(taken.front());
                    taken.pop_front();
                }
            }
        });
    }
    ~Crowd() {
        stop = true;
        thread.join();
        for (const auto conn : taken) kal::conn::close(conn);
    }
};

// The frames the random input starts from: each kind the network reads.
std::vector<Frame> kinds(std::uint16_t open_port) {
    std::vector<Frame> out;
    const auto whole = [&out](Ip to, std::uint8_t protocol, const Frame& body) {
        out.push_back(packet::ip_frame(user::kGatewayAddress, kMine, user::kGuest, to, protocol, body));
    };
    const Ip far = packet::ip(192, 0, 2, 1);
    for (const auto& [flags, sequence] : {std::pair{packet::kSyn, 7u}, std::pair{packet::kAck, 8u},
                                          std::pair{static_cast<std::uint8_t>(packet::kFin | packet::kAck), 15u},
                                          std::pair{packet::kRst, 8u}}) {
        for (const auto& [to, port] : {std::pair{far, std::uint16_t{80}}, std::pair{user::kGateway, open_port}}) {
            packet::Segment s{.source_port = 9, .destination_port = port, .sequence = sequence, .flags = flags, .window = 100};
            if (flags == packet::kSyn) s.mss = 1460;
            whole(to, packet::kTcp, packet::segment(user::kGuest, to, s, flags == packet::kSyn ? Frame{} : bytes("payload")));
        }
    }
    whole(user::kNames, packet::kUdp, packet::datagram(user::kGuest, user::kNames, 9, 53,
          bytes(std::string_view("\0\1\1\0\0\1\0\0\0\0\0\0\3www\4test\0\0\1\0\1", 26))));
    whole(far, packet::kUdp, packet::datagram(user::kGuest, far, 9, 9, bytes("datagram")));
    Frame m(244);
    m[0] = std::byte{1}, m[1] = std::byte{1}, m[2] = std::byte{6};
    std::ranges::copy(bytes("\x63\x82\x53\x63\x35\x01\x01\xff"), m.begin() + 236);
    const Ip everyone = packet::ip(255, 255, 255, 255);
    whole(everyone, packet::kUdp, packet::datagram(user::kGuest, everyone, 68, 67, m));
    whole(user::kGateway, packet::kIcmp, bytes(std::string_view("\x08\x00\xf7\xff\0\0\0\0", 8)));
    out.push_back(who_has(user::kGateway));
    return out;
}

// Waits until the network has come to what was sent last, a question of its own, and drops what it said.
bool mark(Guest& guest) {
    guest.send_udp(user::kNames, 5353, 53, bytes(std::string_view("\x12\x34\1\0\0\1\0\0\0\0\0\0\4mark\0\0\1\0\1", 22)));
    for (;;) {
        const auto got = guest.packet_in();
        if (!got) return false;
        if (got->port == 53 && got->body.size() > 1 && at(got->body, 0) == 0x12 && at(got->body, 1) == 0x34) return true;
    }
}

UTest Net__RandomInputFromAGuestNeitherFailsNorEndsTheNetwork{"Net.RandomInputFromAGuestNeitherFailsNorEndsTheNetwork",
    tag{"net"}, clause{"HAL-NET-USER"}, [] {
    const char* wanted = std::getenv("OPENHAL_FUZZ_ROUNDS");
    const auto rounds = wanted ? std::stoull(wanted) : 100'000ull;
    Crowd crowd;
    expect(fatal(crowd.server.port != 0));
    user::Options options{.may = [open = crowd.server.port](std::string_view, std::string_view, std::uint16_t port) { return port == open; },
                          .loopback = true};
    options.resolve = [](const std::string&) { return std::vector<Ip>{}; };
    Guest guest(std::move(options));
    std::mt19937_64 random{20261226};
    const auto from = kinds(crowd.server.port);
    for (std::uint64_t round = 0; round < rounds; ++round) {
        Frame frame = from[random() % from.size()];
        if (frame.size() > 34 && random() % 2) frame[34 + 1] = static_cast<std::byte>(9 + random() % 4);    // of a few ports
        for (std::uint64_t i = random() % 4; i > 0; --i) frame[random() % frame.size()] = static_cast<std::byte>(random());
        if (random() % 8 == 0) frame.resize(random() % (frame.size() + 40));
        if (random() % 4) resum(frame);
        guest.network.from_guest(frame);
        if (round % 512 == 511) expect(fatal(mark(guest))) << "no answer after round" << round;
    }
    expect(mark(guest));
}};
