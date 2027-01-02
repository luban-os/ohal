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
    std::function<void()>   hold;           // called, on the network's thread, as it gives a frame; set before any
    std::function<bool(const packet::Segment&)> loses;    // which of a connection's it takes and never sees, as one without memory; set before any
    user::Network           network;

    explicit Guest(user::Options options)
        : network(std::move(options), [this](Bytes frame) {
              if (hold) hold();
              const std::scoped_lock held{mutex};
              if (full) return false;
              if (loses && lost(frame)) return true;
              in.emplace_back(frame.begin(), frame.end());
              arrived.notify_all();
              return true;
          }) {}

    bool lost(Bytes frame) const {
        const auto ethernet = packet::ethernet(frame);
        const auto ip       = ethernet && ethernet->type == packet::kIpv4 ? packet::ipv4(ethernet->payload) : std::nullopt;
        const auto segment  = ip && ip->protocol == packet::kTcp ? packet::tcp(*ip) : std::nullopt;
        return segment && loses(*segment);
    }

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
        std::uint16_t to{0};    // the guest's port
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
        return Got{ip->source, d->source_port, ip->protocol, {d->payload.begin(), d->payload.end()}, d->destination_port};
    }

    static Frame query(std::string_view name, std::uint16_t type = 1) {
        Frame q = bytes(std::string_view("\x12\x34\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00", 12));
        for (const auto label : std::views::split(name, '.')) {
            q.push_back(static_cast<std::byte>(label.size()));
            q.append_range(bytes(std::string_view(label.begin(), label.end())));
        }
        for (const int b : {0, type >> 8, type & 255, 0, 1}) q.push_back(static_cast<std::byte>(b));
        return q;
    }

    // A name asked of 10.0.2.3: the answer's code and the addresses it lists.
    std::pair<int, std::vector<Ip>> ask(std::string_view name, std::uint16_t type = 1) {
        const Frame q = query(name, type);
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

// A ping of the gateway, numbered, with `size` bytes to be sent back.
Frame echo_request(std::uint16_t number, std::size_t size = 4) {
    Frame m(8 + size, std::byte{'.'});
    m[0] = std::byte{8}, m[1] = std::byte{0}, m[2] = std::byte{0}, m[3] = std::byte{0}, m[4] = std::byte{0}, m[5] = std::byte{7};
    m[6] = static_cast<std::byte>(number >> 8), m[7] = static_cast<std::byte>(number);
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < m.size(); ++i) sum += at(m, i) << (i % 2 ? 0 : 8);
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    sum = ~sum;
    m[2] = static_cast<std::byte>(sum >> 8), m[3] = static_cast<std::byte>(sum);
    return m;
}
void ping(Guest& guest, std::uint16_t number, std::size_t size = 4) {
    guest.send(user::kGateway, packet::kIcmp, echo_request(number, size));
}
// The number of the next answer to a ping; nothing where the next packet is none.
std::optional<std::uint32_t> pinged(Guest& guest) {
    const auto got = guest.packet_in();
    if (!got || got->protocol != packet::kIcmp || got->body.size() < 8 || at(got->body, 0) != 0) return std::nullopt;
    return at(got->body, 6) << 8 | at(got->body, 7);
}

// The network's thread, kept where it gives its next frame until `release`: what the guest sends meanwhile waits.
struct Held {
    std::binary_semaphore entered{0}, left{0};
    std::atomic<bool>     armed{true};
    void install(Guest& guest) {
        guest.hold = [this] {
            if (!armed.exchange(false)) return;
            entered.release();
            std::ignore = left.try_acquire_for(kPatience);
        };
        ping(guest, 0);
        expect(fatal(entered.try_acquire_for(kPatience)));
    }
    void release() { left.release(); }
};

// What waits for events a case cannot be told of: a count of them that reaches `wanted`.
bool reaches(const std::function<std::size_t()>& count, std::size_t wanted) {
    const auto until = std::chrono::steady_clock::now() + kPatience;
    while (count() < wanted && std::chrono::steady_clock::now() < until) std::this_thread::yield();
    return count() == wanted;
}

// An owner that opens connections itself: each is one end of a pair, and the case has the other.
struct Owner {
    std::mutex               mutex;
    std::condition_variable  opened;
    std::vector<std::string> asked;    // `host:port`
    std::vector<kal_conn>    ends;     // the case's, in the order they were asked for
    std::string              refuses;
    bool                     waits{false};

    static user::Connect connect(std::shared_ptr<Owner> owner) {
        return [owner](const std::string& host, std::uint16_t port) -> std::optional<kal_conn> {
            std::unique_lock held{owner->mutex};
            owner->asked.push_back(std::format("{}:{}", host, port));
            owner->opened.wait_for(held, kPatience, [&] { return !owner->waits; });
            if (host == owner->refuses) return std::nullopt;
            const auto pair = kal::conn::pair(kal::conn::stream);
            if (pair.e != kal_ok) return std::nullopt;
            owner->ends.push_back(pair.b);
            return pair.a;
        };
    }
    std::size_t count() {
        const std::scoped_lock held{mutex};
        return asked.size();
    }
    bool has(std::string_view what) {
        const std::scoped_lock held{mutex};
        return std::ranges::contains(asked, what);
    }
    void release() {
        const std::scoped_lock held{mutex};
        waits = false;
        opened.notify_all();
    }
    ~Owner() {
        for (const auto end : ends) kal::conn::close(end);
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

// Without a resolver of its owner's the network asks the system's. A name that is an address in text is one it answers
// on every system without asking anybody.
UTest Net__TheSystemsResolverIsAskedWhereNoneIsGiven{"Net.TheSystemsResolverIsAskedWhereNoneIsGiven", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Asked asked;
    user::Options options;
    options.may = asked.answering(true);
    Guest guest(std::move(options));
    expect(guest.ask("192.0.2.7") == std::pair{0, std::vector<Ip>{packet::ip(192, 0, 2, 7)}});
}};

// A resolver may know no loopback, as where no file names one; its names are known without it.
UTest Net__LocalhostNeedsNoResolver{"Net.LocalhostNeedsNoResolver", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Asked asked;
    user::Options options;
    options.may = asked.answering(true);
    options.loopback = true;
    options.resolve = [](const std::string&) { return std::vector<Ip>{}; };
    Guest guest(std::move(options));
    expect(guest.ask("localhost") == std::pair{0, std::vector<Ip>{packet::ip(10, 0, 2, 2)}});
    expect(guest.ask("a.localhost") == std::pair{0, std::vector<Ip>{packet::ip(10, 0, 2, 2)}});
    expect(asked.has("localhost", "", 0));    // its owner is still asked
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

// A guest may lose a frame its card has taken, as where it has no memory for one. Nobody tells of that: what it does not acknowledge is sent
// again, each after it was lost, and what was lost together comes without a wait for each.
UTest Net__WhatTheGuestLostIsSentAgain{"Net.WhatTheGuestLostIsSentAgain", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    std::string data(40'000, ' ');
    for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<char>('a' + i % 23);
    Server server([&](kal_conn conn) { kal_stream_write(kal::conn::stream_of(conn), data.data(), data.size()); });
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    int opens = 0, carries = 0, ends = 0;
    guest.loses = [&](const packet::Segment& s) {
        if (s.flags & packet::kSyn) return ++opens == 1;
        if (s.flags & packet::kFin) return ++ends == 1;
        if (!s.payload.empty()) return ++carries >= 3 && carries <= 12;
        return false;
    };
    Tcp        tcp{guest, 40010, user::kGateway, server.port};
    const auto began = std::chrono::steady_clock::now();
    tcp.segment(packet::kSyn);
    while (!tcp.open && tcp.step()) {}    // what the server says comes before the answer that was lost
    expect(fatal(tcp.open)) << "the answer to its opening";
    expect(fatal(tcp.receive(data.size()))) << tcp.received.size();
    expect(tcp.received == data) << "in its order, and once";
    while (!tcp.ended && tcp.step()) {}
    expect(tcp.ended && opens == 2 && ends == 2) << std::format("{} openings, {} ends", opens, ends);
    const auto took = std::chrono::steady_clock::now() - began;
    expect(took < std::chrono::seconds{8}) << "what was lost together comes without a wait for each: " << std::chrono::duration_cast<std::chrono::milliseconds>(took);
}};

// So is its word that there is room again: whoever has something for it asks.
UTest Net__AGuestWithoutRoomIsAsked{"Net.AGuestWithoutRoomIsAsked", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Server server([](kal_conn conn) { kal_stream_write(kal::conn::stream_of(conn), "hello", 5); });
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    Tcp   tcp{guest, 40011, user::kGateway, server.port};
    tcp.offered = 0;
    expect(fatal(tcp.connect()));
    expect(fatal(tcp.step())) << "it is asked";
    expect(tcp.received.empty() && !tcp.ended);
    tcp.offered = 65535;
    tcp.segment(packet::kAck);    // as it answers what has no place in the connection
    expect(tcp.receive(5) && tcp.received == "hello");
}};

// What was acknowledged is not said again, and costs nothing while it is quiet.
UTest Net__WhatTheGuestHasIsSentOnce{"Net.WhatTheGuestHasIsSentOnce", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    std::binary_semaphore over{0};
    Server server([&](kal_conn conn) {
        kal_stream_write(kal::conn::stream_of(conn), "hello", 5);
        std::ignore = over.try_acquire_for(kPatience);
    });
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    std::atomic<int> segments{0};
    guest.loses = [&](const packet::Segment&) { return ++segments, false; };
    Tcp tcp{guest, 40012, user::kGateway, server.port};
    expect(fatal(tcp.connect() && tcp.receive(5)));
    std::this_thread::sleep_for(std::chrono::milliseconds{200});
    const auto said = segments.load();
    const auto went = guest.network.rounds();
    std::this_thread::sleep_for(std::chrono::milliseconds{2500});
    expect(eq(segments.load(), said)) << "nothing is sent again";
    expect(guest.network.rounds() - went <= 2) << guest.network.rounds() - went;
    over.release();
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

// Where the owner opens the connections itself, it alone decides, and a name has an address of its own: no
// resolver is asked, and a connection to the address is one to the name.
UTest Net__AnOwnerThatConnectsIsAskedByNameAndNothingElseLeaves{"Net.AnOwnerThatConnectsIsAskedByNameAndNothingElseLeaves",
    tag{"net"}, clause{"HAL-NET-USER"}, [] {
    const auto owner = std::make_shared<Owner>();
    owner->refuses = "no.test";
    std::atomic<int> elsewhere{0};
    user::Options options;
    options.connect = Owner::connect(owner);
    options.may = [&](std::string_view, std::string_view, std::uint16_t) { return ++elsewhere, true; };
    options.resolve = [&](const std::string&) -> std::vector<Ip> { return ++elsewhere, std::vector<Ip>{packet::ip(192, 0, 2, 1)}; };
    options.names = {{"given.test", packet::ip(192, 0, 2, 9)}};
    Guest guest(std::move(options));
    const auto one = guest.ask("one.test"), two = guest.ask("two.test"), no = guest.ask("no.test");
    expect(fatal(one.second.size() == 1u && two.second.size() == 1u && no.second.size() == 1u));
    expect(eq(one.second[0] >> 17, packet::ip(198, 18, 0, 0) >> 17) && one.second[0] != two.second[0]);
    expect(guest.ask("One.Test") == one) << "the same for the same name";
    expect(guest.ask("one.test", 28) == std::pair{0, std::vector<Ip>{}});
    expect(guest.ask("given.test") == std::pair{0, std::vector<Ip>{packet::ip(192, 0, 2, 9)}});

    Tcp tcp{guest, 40200, one.second[0], 443};
    expect(fatal(tcp.connect()));
    expect(owner->has("one.test:443"));
    expect(tcp.send("hello"));
    std::array<char, 16> buffer;
    const auto end = kal::conn::stream_of(owner->ends.at(0));
    expect(eq(kal_stream_read(end, buffer.data(), buffer.size()), kal_intptr{5}));
    expect(std::string_view(buffer.data(), 5) == "hello");
    expect(eq(kal_stream_write(end, "world", 5), kal_intptr{5}));
    expect(tcp.receive(5) && tcp.received == "world");

    Tcp literal{guest, 40201, packet::ip(192, 0, 2, 7), 80}, given{guest, 40202, packet::ip(192, 0, 2, 9), 81};
    expect(literal.connect() && given.connect());
    expect(owner->has("192.0.2.7:80") && owner->has("given.test:81"));
    Tcp refused{guest, 40203, no.second[0], 80};
    expect(!refused.connect() && refused.reset);
    expect(owner->has("no.test:80"));

    // An address of no name, this computer, and a datagram: nobody is asked.
    const auto before = owner->count();
    Tcp never{guest, 40204, packet::ip(198, 18, 200, 1), 80}, here{guest, 40205, user::kGateway, 80};
    expect(!never.connect() && never.reset);
    expect(!here.connect() && here.reset);
    guest.send_udp(packet::ip(192, 0, 2, 7), 4003, 9999, bytes("out?"));
    const auto unreachable = guest.packet_in();
    expect(unreachable && unreachable->protocol == packet::kIcmp && at(unreachable->body, 0) == 3u);
    expect(eq(owner->count(), before));
    expect(eq(elsewhere.load(), 0));
}};

// Somebody whom the owner brings comes to the guest, which takes them at one port and at no other.
UTest Net__AnAddressIsReadAsItIsWritten{"Net.AnAddressIsReadAsItIsWritten", tag{"net"}, [] {
    for (const auto to : {packet::ip(0, 0, 0, 0), packet::ip(10, 77, 1, 15), packet::ip(255, 255, 255, 255)}) expect(packet::read_ip(packet::text(to)) == std::optional(to));
    for (const auto* no : {"", "10", "10.0.2", "10.0.2.", "10.0.2.256", "10.0.2.15.", "10.0.2.15 ", "10.0.2.-1", "a.b.c.d", "::1", "10.0.2.0015"}) expect(!packet::read_ip(no)) << no;
}};

UTest Net__WhoeverTheOwnerBringsComesToTheGuest{"Net.WhoeverTheOwnerBringsComesToTheGuest", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Guest guest(user::Options{});
    ping(guest, 1);
    expect(eq(pinged(guest).value_or(0), 1u)) << "the network knows the guest's card by what it sent";
    constexpr Ip kFrom = packet::ip(192, 168, 1, 12);
    std::promise<bool> took;
    const auto pair = kal::conn::pair(kal::conn::stream);
    expect(fatal(pair.e == kal_ok));
    guest.network.open(kFrom, 7411, pair.a, [&](bool is) { took.set_value(is); });
    const auto asked = guest.packet_in();
    const auto syn   = asked ? packet::tcp(packet::Ipv4{asked->from, user::kGuest, packet::kTcp, {}, asked->body}) : std::nullopt;
    expect(fatal(syn && eq(asked->from, kFrom) && syn->flags == packet::kSyn && eq(syn->destination_port, 7411) && syn->mss.has_value()));
    Tcp tcp{guest, 7411, kFrom, syn->source_port};
    tcp.expected = syn->sequence + 1;
    tcp.segment(packet::kSyn | packet::kAck);
    expect(tcp.step() && eq(tcp.acknowledged, tcp.sent)) << "what it answered was heard";
    expect(took.get_future().get());
    const auto end = kal::conn::stream_of(pair.b);
    expect(eq(kal_stream_write(end, "from outside", 12), kal_intptr{12}) && tcp.receive(12) && tcp.received == "from outside");
    expect(tcp.send("from the guest"));
    std::array<char, 32> buffer;
    expect(eq(kal::timeout::read(end, buffer.data(), buffer.size(), kBound), kal_intptr{14}) && std::string_view(buffer.data(), 14) == "from the guest");
    kal::conn::close(pair.b);
    while (!tcp.ended && tcp.step()) {}
    expect(tcp.ended);

    // Where the guest takes nobody it says so, and whoever came finds the end of the connection.
    std::promise<bool> refused;
    const auto other = kal::conn::pair(kal::conn::stream);
    guest.network.open(kFrom, 7412, other.a, [&](bool is) { refused.set_value(is); });
    const auto again = guest.packet_in();
    const auto s     = again ? packet::tcp(packet::Ipv4{again->from, user::kGuest, packet::kTcp, {}, again->body}) : std::nullopt;
    expect(fatal(s && s->flags == packet::kSyn && s->source_port != syn->source_port));
    Tcp nobody{guest, 7412, kFrom, s->source_port};
    nobody.expected = s->sequence + 1, nobody.sent = 0;
    nobody.segment(packet::kRst | packet::kAck);
    expect(!refused.get_future().get());
    expect(eq(kal::timeout::read(kal::conn::stream_of(other.b), buffer.data(), buffer.size(), kBound), kal_intptr{0}));
    kal::conn::close(other.b);
}};

// A guest that says nothing is asked five times, a second apart, and then nobody waits for it.
UTest Net__AGuestThatDoesNotAnswerIsAskedAgain{"Net.AGuestThatDoesNotAnswerIsAskedAgain", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Guest guest(user::Options{});
    ping(guest, 1);
    static_cast<void>(pinged(guest));
    std::promise<bool> took;
    const auto pair = kal::conn::pair(kal::conn::stream);
    guest.network.open(packet::ip(192, 168, 1, 12), 7411, pair.a, [&](bool is) { took.set_value(is); });
    std::set<std::uint32_t> places;
    for (int i = 0; i < 5; ++i) {
        const auto asked = guest.packet_in();
        const auto s     = asked ? packet::tcp(packet::Ipv4{asked->from, user::kGuest, packet::kTcp, {}, asked->body}) : std::nullopt;
        expect(fatal(s && s->flags == packet::kSyn)) << i;
        places.insert(s->sequence);
    }
    expect(eq(places.size(), 1uz) && !took.get_future().get());
    kal::conn::close(pair.b);
}};

// One that sent nothing yet, as a server that waits, is asked for the address of its card; what was for it comes then.
UTest Net__AGuestThatWasSilentIsFound{"Net.AGuestThatWasSilentIsFound", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Guest guest(user::Options{});
    constexpr Ip kFrom = packet::ip(192, 168, 1, 12);
    const auto pair = kal::conn::pair(kal::conn::stream);
    guest.network.open(kFrom, 7411, pair.a, {});
    const auto first = guest.next();
    const auto ethernet = first ? packet::ethernet(*first) : std::nullopt;
    const auto asked = ethernet && ethernet->type == packet::kArp ? packet::arp(ethernet->payload) : std::nullopt;
    expect(fatal(asked && asked->operation == 1 && asked->target_ip == user::kGuest && asked->sender == user::kGatewayAddress && (ethernet->destination[0] & 1)));
    guest.network.datagram(kFrom, 6000, 7412, bytes("I am"));
    guest.network.from_guest(packet::arp_answer(*asked, kMine));
    const auto syn = guest.packet_in();
    const auto s   = syn ? packet::tcp(packet::Ipv4{syn->from, user::kGuest, packet::kTcp, {}, syn->body}) : std::nullopt;
    expect(s && s->flags == packet::kSyn && eq(s->destination_port, 7411));
    const auto told = guest.packet_in();
    expect(told && eq(told->to, 7412) && eq(text(told->body), "I am"));
    kal::conn::close(pair.b);
}};

// Datagrams are the owner's to bring as well: one to all, and one for the guest.
UTest Net__TheOwnerBringsDatagrams{"Net.TheOwnerBringsDatagrams", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    const auto               owner = std::make_shared<Owner>();
    std::mutex               lock;
    std::condition_variable  came;
    std::vector<std::string> sent;
    user::Options            options;
    options.connect  = Owner::connect(owner);
    options.datagram = [&](std::uint16_t from, Ip to, std::uint16_t port, Bytes payload) {
        const std::scoped_lock held{lock};
        sent.push_back(std::format("{}>{}:{} {}", from, packet::text(to), port, text(payload)));
        came.notify_all();
    };
    Guest guest(std::move(options));
    guest.send_udp(packet::ip(255, 255, 255, 255), 5000, 7412, bytes("who is there"));
    guest.send_udp(packet::ip(192, 168, 1, 9), 5000, 7413, bytes("you"));
    {
        std::unique_lock held{lock};
        expect(fatal(came.wait_for(held, kPatience, [&] { return sent.size() == 2; })));
        expect(eq(sent[0], "5000>255.255.255.255:7412 who is there") && eq(sent[1], "5000>192.168.1.9:7413 you"));
    }
    guest.network.datagram(packet::ip(192, 168, 1, 9), 6000, 7412, bytes("I am"));
    const auto got = guest.packet_in();
    expect(got && eq(got->from, packet::ip(192, 168, 1, 9)) && eq(got->port, 6000) && eq(got->to, 7412) && eq(text(got->body), "I am"));
    guest.network.datagram(packet::ip(192, 168, 1, 9), 6000, 7412, Frame(1473));
    ping(guest, 3);
    expect(eq(pinged(guest).value_or(0), 3u)) << "one larger than a frame is not given";
}};

// The bounds of the network, each at the bound and one past it.
UTest Net__ConnectionsAndThoseBeingOpenedAreBounded{"Net.ConnectionsAndThoseBeingOpenedAreBounded",
    tag{"net"}, clause{"HAL-NET-USER"}, [] {
    const auto owner = std::make_shared<Owner>();
    owner->waits = true;
    Guest guest({.connect = Owner::connect(owner)});
    const auto to = packet::ip(192, 0, 2, 7);
    for (std::uint16_t i = 0; i < 64; ++i) Tcp{guest, static_cast<std::uint16_t>(41000 + i), to, 80}.segment(packet::kSyn);
    Tcp early{guest, 41064, to, 80};
    expect(!early.connect() && early.reset) << "64 being opened";
    expect(reaches([&] { return owner->count(); }, 64));
    owner->release();
    for (int i = 0; i < 64; ++i) {
        const auto got = guest.packet_in();
        expect(fatal(got && got->protocol == packet::kTcp && got->body.size() >= 20));
        expect(eq(at(got->body, 13), std::uint32_t{packet::kSyn | packet::kAck}));
    }
    std::uint32_t open = 0;
    for (std::uint16_t i = 64; i < 256; ++i) open += Tcp{guest, static_cast<std::uint16_t>(41100 + i), to, 80}.connect();
    expect(eq(open, 192u));    // 256 with the first
    Tcp more{guest, 42000, to, 80};
    expect(!more.connect() && more.reset) << "256 open";
    Tcp{guest, 41000, to, 80}.stray(1001, packet::kRst);
    // Its place is free once what it waited for has been taken back, which the guest is not told of.
    std::uint16_t next = 42001;
    bool taken = false;
    for (const auto until = std::chrono::steady_clock::now() + kPatience; !taken && std::chrono::steady_clock::now() < until;)
        taken = Tcp{guest, next++, to, 80}.connect();
    expect(taken) << "one that ended leaves its place";
}};

UTest Net__WhatAConnectionHoldsForTheHostIsBounded{"Net.WhatAConnectionHoldsForTheHostIsBounded",
    tag{"net"}, clause{"HAL-NET-USER"}, [] {
    const auto owner = std::make_shared<Owner>();    // its end is never read
    Guest guest({.connect = Owner::connect(owner)});
    Tcp tcp{guest, 43000, packet::ip(192, 0, 2, 7), 80};
    expect(fatal(tcp.connect()));
    expect(eq(tcp.window, 65535));
    const std::uint32_t first = tcp.sent;
    Held held;
    held.install(guest);
    // More than the window, all at the network before it can pass any of it on.
    const std::string data(1460, 'd');
    for (int i = 0; i < 45; ++i) tcp.segment(packet::kAck, bytes(data));
    held.release();
    expect(pinged(guest) == 0u);
    for (int i = 0; i < 45; ++i) expect(fatal(tcp.step()));
    expect(eq(tcp.acknowledged - first, 65535u));
    expect(eq(tcp.window, 0));
}};

UTest Net__FramesThatWaitAreBounded{"Net.FramesThatWaitAreBounded", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    {    // From the guest: 1024.
        Guest guest({});
        Held held;
        held.install(guest);
        for (int i = 0; i < 24; ++i) guest.network.from_guest(who_has(packet::ip(10, 0, 2, 99)));    // answered by nobody
        for (std::uint16_t i = 1; i <= 1025; ++i) ping(guest, i);
        held.release();
        std::uint32_t expected = 0;
        while (expected <= 1000 && pinged(guest) == expected) ++expected;
        expect(eq(expected, 1001u));
        ping(guest, 2000);
        expect(pinged(guest) == 2000u) << "the rest was dropped";
    }
    {    // For a guest that has no room: 1024.
        // A datagram after each lot, which a server here hears: the network has then seen all of it.
        const auto address = loopback();
        const auto server = kal::datagram::open(address);
        expect(fatal(server.e == kal_ok));
        const auto port = static_cast<std::uint16_t>(kal::datagram::local(server.d).ep.port);
        Asked asked;
        Guest guest({.may = asked.answering(true), .loopback = true});
        {
            const std::scoped_lock lock{guest.mutex};
            guest.full = true;
        }
        for (int lot = 0; lot < 3; ++lot) {
            for (std::uint16_t i = 0; i < 600; ++i) ping(guest, static_cast<std::uint16_t>(lot * 600 + i));
            guest.send_udp(user::kGateway, 4005, port, bytes("seen?"));
            std::array<char, 16> buffer;
            expect(fatal(kal::timeout::recv_from(server.d, buffer.data(), buffer.size(), kBound).n > 0));
        }
        {
            const std::scoped_lock lock{guest.mutex};
            guest.full = false;
        }
        guest.network.room();
        std::uint32_t given = 0;
        while (given < 1024 && pinged(guest)) ++given;
        expect(eq(given, 1024u));
        ping(guest, 2000);
        expect(pinged(guest) == 2000u);
        kal_close(kal_handle{kal::kind::datagram, server.d.h});
    }
    // A frame is as long as the guest's largest and a tag.
    Guest guest({});
    constexpr std::size_t kHeaders = 14 + 20 + 8;
    ping(guest, 1, 1500 + 18 - kHeaders);
    expect(pinged(guest) == 1u);
    ping(guest, 2, 1500 + 19 - kHeaders);
    ping(guest, 3);
    expect(pinged(guest) == 3u);
}};

UTest Net__LookUpsAndNamesAreBounded{"Net.LookUpsAndNamesAreBounded", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    {    // At a time: 16.
        std::atomic<std::size_t> calls{0};
        std::atomic<bool> go{false};
        user::Options options;
        options.may = [](std::string_view, std::string_view, std::uint16_t) { return true; };
        options.resolve = [&](const std::string&) -> std::vector<Ip> {
            ++calls;
            go.wait(false);
            return {packet::ip(192, 0, 2, 7)};
        };
        Guest guest(std::move(options));
        for (int i = 0; i < 17; ++i)
            guest.send_udp(user::kNames, 5353, 53, Guest::query(std::format("r{}.test", i)));
        ping(guest, 1);
        expect(pinged(guest) == 1u);    // all seventeen were seen
        expect(reaches([&] { return calls.load(); }, 16));
        go = true;
        go.notify_all();
        for (int i = 0; i < 16; ++i) expect(fatal(guest.packet_in().has_value()));
        expect(eq(guest.ask("r16.test").first, 0)) << "asked again";
        expect(eq(calls.load(), 17u)) << "the one past the bound was not looked up";
    }
    {    // Addresses made for names: 4096.
        const auto owner = std::make_shared<Owner>();
        Guest guest({.connect = Owner::connect(owner)});
        const auto first = guest.ask("n0.test");
        std::uint32_t answered = 1;
        for (int i = 1; i < 4096; ++i) answered += guest.ask(std::format("n{}.test", i)).second.size();
        expect(eq(answered, 4096u));
        expect(eq(guest.ask("n4096.test").first, 2)) << "the server fails";
        expect(guest.ask("n0.test") == first);
    }
    // Addresses remembered for their names: 4096, after which the lowest is forgotten.
    Asked asked;
    user::Options options;
    options.may = asked.answering(false);
    options.resolve = [](const std::string& name) -> std::vector<Ip> {
        return {packet::ip(172, 16, 0, 0) + static_cast<Ip>(std::stoul(name.substr(1)))};
    };
    options.may = [&](std::string_view host, std::string_view address, std::uint16_t port) {
        asked.answering(true)(host, address, port);
        return port == 0;
    };
    Guest guest(std::move(options));
    for (int i = 1; i <= 4096; ++i) expect(fatal(eq(guest.ask(std::format("m{}.test", i)).first, 0)));
    Tcp known{guest, 44000, packet::ip(172, 16, 0, 1), 80};
    expect(!known.connect() && known.reset);
    expect(asked.has("m1.test", "172.16.0.1", 80));
    expect(eq(guest.ask("m4097.test").first, 0));
    Tcp forgotten{guest, 44001, packet::ip(172, 16, 0, 1), 81};
    expect(!forgotten.connect() && forgotten.reset);
    expect(asked.has("172.16.0.1", "172.16.0.1", 81));
}};

UTest Net__FlowsAreBoundedAndTakeOnlyTheirOwnAnswers{"Net.FlowsAreBoundedAndTakeOnlyTheirOwnAnswers",
    tag{"net"}, clause{"HAL-NET-USER"}, [] {
    const auto address = loopback();
    const auto opened = kal::datagram::open(address), other = kal::datagram::open(address);
    expect(fatal(opened.e == kal_ok && other.e == kal_ok));
    const auto port = static_cast<std::uint16_t>(kal::datagram::local(opened.d).ep.port);
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    std::map<std::string, kal_endpoint> peers;    // where each of the guest's ports is reached from the host
    const auto send = [&](int which) {
        guest.send_udp(user::kGateway, static_cast<std::uint16_t>(5000 + which), port, bytes(std::to_string(which)));
        std::array<char, 16> buffer;
        auto got = kal::timeout::recv_from(opened.d, buffer.data(), buffer.size(), kBound);
        // Windows says first, as an error of this socket, that an earlier reply found nobody listening.
        for (int again = 0; got.n < 0 && again < 4; ++again)
            got = kal::timeout::recv_from(opened.d, buffer.data(), buffer.size(), kBound);
        expect(fatal(got.n > 0));
        peers[std::string(buffer.data(), static_cast<std::size_t>(got.n))] = got.from;
    };
    const auto reply = [&](kal_datagram from, int to, std::string_view what) {
        kal::datagram::send_to(from, what.data(), what.size(), peers[std::to_string(to)]);
    };
    for (int i = 0; i < 64; ++i) send(i);
    reply(opened.d, 0, "first");
    auto got = guest.packet_in();
    expect(fatal(got.has_value()));
    expect(eq(got->to, 5000) && text(got->body) == "first") << "all 64 are there";
    for (int i = 2; i < 64; ++i) send(i);
    send(64);    // the flow used longest ago gives its place: the second
    reply(opened.d, 1, "lost");
    reply(other.d, 2, "not the flow's");
    reply(opened.d, 2, "kept");
    got = guest.packet_in();
    expect(fatal(got.has_value()));
    expect(eq(got->to, 5002) && text(got->body) == "kept") << got->to << text(got->body);
    // A flow that is still there is reached where it was; one that gave its place is made anew.
    const auto third = peers["3"].port, second = peers["1"].port;
    send(3);
    expect(eq(peers["3"].port, third));
    send(1);
    expect(peers["1"].port != second) << second;
    kal_close(kal_handle{kal::kind::datagram, opened.d.h});
    kal_close(kal_handle{kal::kind::datagram, other.d.h});
}};

UTest Net__OnlyTheGuestsOwnAddressIsServed{"Net.OnlyTheGuestsOwnAddressIsServed", tag{"net"}, clause{"HAL-NET-USER"}, [] {
    Asked asked;
    Guest guest({.may = asked.answering(true), .loopback = true});
    const Ip other = packet::ip(10, 0, 2, 16);
    guest.send(user::kGateway, packet::kIcmp, echo_request(1), other);
    packet::Segment syn{.source_port = 45000, .destination_port = 80, .sequence = 1, .flags = packet::kSyn, .window = 1000};
    guest.send(packet::ip(192, 0, 2, 7), packet::kTcp, packet::segment(other, packet::ip(192, 0, 2, 7), syn, {}), other);
    guest.send(packet::ip(192, 0, 2, 7), packet::kUdp, packet::datagram(other, packet::ip(192, 0, 2, 7), 45001, 80, bytes("x")), other);
    guest.send(user::kNames, packet::kUdp, packet::datagram(other, user::kNames, 45002, 53, Guest::query("a.test")), other);
    ping(guest, 2);
    expect(pinged(guest) == 2u);
    const std::scoped_lock held{asked.mutex};
    expect(asked.all.empty()) << asked.all.size();
}};
