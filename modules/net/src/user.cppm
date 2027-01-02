// openhal.net.user: a network for a guest without any right on the host. The guest's frames are answered
// here: ARP, IPv4, ICMP echo of the gateway, DHCP, DNS, UDP and TCP; TCP is an end of its own, and what the
// guest sends goes on ordinary connections of openkal's. Every name and every address with its port is first
// put to the function its owner gives, or, where the owner opens the connections itself, to that function
// alone; the host's own loopback is reached only where that was said. Nobody comes to the guest but whom its owner
// brings (`open`, `datagram`): so guests are on one network where their owner joins what each asks for to another.
//
// The network the guest sees is 10.0.2.0/24: itself at .15, the gateway at .2, names at .3.
//
// One thread does all of it, but for the two things openkal only waits for, opening a connection and
// resolving a name, each on a thread of its own, at most 64 and 16 at a time. Everything held is bounded.
// A card that says whether the guest had room loses no frame (openhal §9.16); a guest may, as where it has no memory
// for one, and tells nobody. What of a connection it does not acknowledge is sent again, after a second and then ever
// more seldom, for as long as the connection is there: a machine that is held still answers late and not never.
export module openhal.net.user;

import std;
import openkal.conn;
import openkal.datagram;
import openkal.event;
import openkal.stream;
import openkal.timeout;
import openkal.types;
export import openhal.net.packet;    // the types the interface is written in

export namespace openhal::net::user {

using packet::Ip;

// Whether the guest may do one of two things, asked with all that is known:
//   - look up `host`, a name: `address` is empty and `port` 0;
//   - reach `address` (in text, as the host system will be given it: 127.0.0.1 for the gateway's) at `port`,
//     by TCP or UDP: `host` is a name the guest resolved that address from, asked for each such name until one
//     is allowed, or the address again where there is none.
// So an owner that rules by name alone reads `host`, and one that will not have an allowed name lead to this
// computer or to a private address reads `address` too. Asked on the network's thread, which waits for the
// answer: an owner that must ask a person says no now and yes when the guest tries again.
using May = std::function<bool(std::string_view host, std::string_view address, std::uint16_t port)>;
// The addresses of a name. It may wait, and is called on threads of its own, which may end after the network.
using Resolve = std::function<std::vector<Ip>(const std::string& name)>;
// Gives the guest a frame; false when it has no room for one now, and `room` says when it has. Called on the
// network's thread.
using ToGuest = std::function<bool(packet::Bytes frame)>;

// Opens the connection for a host and a port and gives it, or says that it does not. Called on the threads
// that connect, and may wait; the connection is the network's from then on, and a thread that answers after the
// network is gone has its connection released.
using Connect = std::function<std::optional<kal_conn>(const std::string& host, std::uint16_t port)>;

// A datagram the guest sent, to an address or to all (255.255.255.255, or the last of its own network, 10.0.2.255). Called on
// the network's thread, and does not wait.
using SendDatagram = std::function<void(std::uint16_t from_port, Ip to, std::uint16_t port, packet::Bytes payload)>;

struct Options {
    May                       may;        // none: nothing may be reached
    // Where given, it alone decides, and `may` is not asked for a connection: a name is given an address of its
    // own without asking any resolver, so that a connection to that address is a connection to that name and to
    // nothing else; a connection to an address the guest came by otherwise is for that address as text; and UDP
    // but for names is refused, or is the owner's too:
    Connect                   connect;
    SendDatagram              datagram;    // beside `connect`
    Resolve                   resolve;    // none: the host's own resolver
    std::map<std::string, Ip> names;      // answered from here, asking neither the host nor `may`
    bool                      loopback { false };    // the host's loopback is reached as the gateway's address
    std::uint16_t             mtu { 1500 };
};

inline constexpr Ip          kGuest = packet::ip(10, 0, 2, 15), kGateway = packet::ip(10, 0, 2, 2), kNames = packet::ip(10, 0, 2, 3);
inline constexpr packet::Mac kGatewayAddress {0x52, 0x54, 0x00, 0x12, 0x35, 0x02};

class Network {
public:
    Network(Options options, ToGuest to_guest);
    Network(const Network&) = delete;
    ~Network();

    // A frame the guest sent, from any context; dropped where too many wait already.
    void from_guest(packet::Bytes frame);
    // The guest, which had no room, has some again.
    void room();
    // Somebody comes to the guest: it finds a connection from `from` to its `port`. The connection is the network's from then on,
    // and is closed where the guest takes none there, or does not answer within five seconds; `took` says which it was, on the
    // network's thread, and is not called where the network ends first.
    void open(Ip from, std::uint16_t port, kal_conn conn, std::function<void(bool)> took = {});
    // A datagram for the guest's `port`; dropped where it is larger than the MTU, or too many wait.
    void datagram(Ip from, std::uint16_t from_port, std::uint16_t port, packet::Bytes payload);
    // How often the network's thread has woken: a quiet network's seldom does.
    std::uint64_t rounds() const;

private:
    class Stack;
    std::unique_ptr<Stack> stack_;
};

}  // namespace openhal::net::user

// What one system's unit (src/native/) provides: its resolver.
namespace openhal::net::user::native {

std::vector<Ip> resolve(const std::string& name);

}  // namespace openhal::net::user::native

module :private;

namespace openhal::net::user {

namespace {

constexpr std::size_t   kMostUnsent = 64;        // for a guest whose address is asked for
constexpr std::size_t   kMostFrames = 1024;      // from the guest and for it, waiting
constexpr std::size_t   kMostConnections = 256, kMostConnecting = 64, kMostFlows = 64, kMostResolving = 16, kMostNamed = 4096;
// Where the addresses of names are taken from when the owner connects: 198.18.0.0/15, which no network of the
// world uses (RFC 2544).
constexpr Ip            kNamed = packet::ip(198, 18, 0, 0), kNamedMask = 0xfffe0000u;
constexpr std::size_t   kBuffer = 65535;         // what a connection holds for the host, and the window it offers
constexpr std::size_t   kReadAhead = 64;         // frames waiting for the guest before the host is read no further
constexpr std::uint64_t kMailTag = 0;            // a connection's tags begin at 256
constexpr std::uint64_t kRead = 1, kWrite = 2;
constexpr auto          kFlowIdle = std::chrono::seconds(60);
constexpr auto          kAskAgain = std::chrono::seconds(1);    // the guest, that is to take a connection
constexpr int           kAsks = 5;
constexpr auto          kSendAgain = std::chrono::milliseconds(1000), kSendRarest = std::chrono::milliseconds(30'000);    // what the guest says nothing of (RFC 6298)
constexpr std::uint16_t kFirstPort = 49152;      // of those that come to the guest (RFC 6335)
// openkal has no datagram a queue waits for, so a flow is asked: at once after it was used, then ever rarer.
constexpr auto          kPollSoonest = std::chrono::milliseconds(2), kPollRarest = std::chrono::milliseconds(64);

using Clock = std::chrono::steady_clock;

// What other threads hand the network's: run there, in order. It outlives the network, so that a thread that
// ends late finds it closed.
struct Mail {
    std::mutex                        mutex;
    bool                              open { true };
    kal_event                         queue {};
    std::deque<std::function<void()>> letters;
    std::size_t                       frames { 0 };

    void post(std::function<void()> letter, bool frame = false) {
        const std::scoped_lock held{mutex};
        if (!open || (frame && frames >= kMostFrames)) return;
        frames += frame;
        letters.push_back(std::move(letter));
        if (letters.size() == 1) kal_event_post(queue, kMailTag);    // the reader takes them all
    }
};

// A connection a thread opened, released unless the network took it.
struct Opened {
    kal_conn conn {};
    int      condition { kal_err_closed };
    bool     taken { false };
    ~Opened() {
        if (condition == kal_ok && !taken) kal::conn::close(conn);
    }
};

kal_endpoint endpoint(Ip address, std::uint16_t port) {
    kal_endpoint e{};
    for (int i = 0; i < 4; ++i) e.addr[i] = static_cast<kal_u8>(address >> (24 - 8 * i));
    e.addr_len = 4;
    e.port = port;
    return e;
}

struct Key {
    std::uint16_t guest_port { 0 };
    Ip            destination { 0 };
    std::uint16_t port { 0 };
    auto operator<=>(const Key&) const = default;
};

// Bytes that are kept until the guest has acknowledged them, in the order they came: those under way, and after them those that have not gone.
class Kept {
public:
    std::span<const std::byte> under_way() const { return std::span(bytes_).subspan(first_, went_); }
    std::span<const std::byte> waiting() const { return std::span(bytes_).subspan(first_ + went_); }
    void comes(std::span<const std::byte> bytes) { bytes_.append_range(bytes); }
    void goes(std::size_t count) { went_ += count; }
    // The first so many of those under way. What stays is moved seldom: no more bytes than went since it was last.
    void arrives(std::size_t count) {
        first_ += count, went_ -= count;
        if (first_ * 2 < bytes_.size()) return;
        bytes_.erase(bytes_.begin(), bytes_.begin() + static_cast<std::ptrdiff_t>(first_)), first_ = 0;
    }

private:
    std::vector<std::byte> bytes_;
    std::size_t            first_ { 0 }, went_ { 0 };
};

struct Connection {
    std::uint64_t id { 0 };
    Key           key;
    kal_conn      conn {};
    bool          connected { false }, dead { false };
    std::uint32_t acknowledged { 0 }, next { 0 }, expected { 0 };    // ours acknowledged and sent; the guest's next
    std::uint16_t window { 0 }, mss { 536 };
    std::vector<std::byte> to_host, writing;
    Kept                   kept;    // the host's bytes for the guest
    std::array<std::byte, 16384> received;
    // When what is not acknowledged is sent again. A guest that loses a frame tells nobody, and a machine that is held still acknowledges
    // nothing for as long: it is asked ever more seldom, and the connection stays.
    std::optional<Clock::time_point> due;
    std::chrono::milliseconds patience { kSendAgain };
    std::uint32_t             lost_before { 0 };    // what was under way when something was sent again: of that each gap is filled at once
    bool                      opening { true };     // our SYN is not acknowledged
    bool held { false };    // `conn` is this one's to close
    std::function<void(bool)> took;       // of one that comes to the guest, until the guest answers
    std::chrono::steady_clock::time_point again;
    int  asks { 0 };
    bool reading { false }, writing_now { false };
    bool guest_closed { false }, shut { false }, host_ended { false }, closed { false };    // the last: our FIN sent

    Connection() = default;
    Connection(const Connection&) = delete;
    ~Connection() {
        if (held) kal::conn::close(conn);
    }
    // What it has to be told: bytes, our SYN or FIN, or that it is to say how much room it has.
    bool owes() const { return connected && !dead && (next != acknowledged || (!kept.waiting().empty() && window == 0)); }
    std::uint16_t offered() const { return static_cast<std::uint16_t>(kBuffer - std::min(kBuffer, to_host.size() + writing.size())); }
    kal_stream stream() const { return kal::conn::stream_of(conn); }
};

struct Flow {
    kal_datagram              socket {};
    Ip                        reached { 0 };
    Clock::time_point         used, due;
    std::chrono::milliseconds interval { kPollSoonest };
};

}  // namespace

class Network::Stack {
public:
    Stack(Options options, ToGuest to_guest) : options_(std::move(options)), to_guest_(std::move(to_guest)), mail_(std::make_shared<Mail>()) {
        if (!options_.resolve) options_.resolve = native::resolve;
        if (kal_event_open(&mail_->queue) != kal_ok) return;    // no queue: the guest's frames find nobody
        thread_ = std::thread([this] { run(); });
    }

    ~Stack() {
        mail_->post([this] { quit_ = true; });
        if (thread_.joinable()) thread_.join();
        std::deque<std::function<void()>> unread;
        {
            const std::scoped_lock held{mail_->mutex};
            mail_->open = false;
            unread.swap(mail_->letters);
        }
        if (mail_->queue.h) kal::event::close(mail_->queue);
    }

    void from_guest(packet::Bytes frame) {
        if (frame.size() > static_cast<std::size_t>(options_.mtu) + 18) return;
        mail_->post([this, copy = packet::Frame(frame.begin(), frame.end())] { frame_in(copy); }, true);
    }
    void room() {
        mail_->post([] {});
    }
    std::uint64_t rounds() const { return rounds_; }
    void open(Ip from, std::uint16_t port, kal_conn conn, std::function<void(bool)> took) {
        auto opened = std::make_shared<Opened>();
        opened->conn = conn, opened->condition = kal_ok;
        mail_->post([this, from, port, opened, took = std::move(took)]() mutable { come(from, port, *opened, std::move(took)); });
    }
    void datagram(Ip from, std::uint16_t from_port, std::uint16_t port, packet::Bytes payload) {
        if (payload.size() + 28 > options_.mtu) return;
        mail_->post([this, from, from_port, port, copy = packet::Frame(payload.begin(), payload.end())] {
            reply(from, packet::kUdp, packet::datagram(from, kGuest, from_port, port, copy));
        }, true);
    }

private:
    // ── the thread ──────────────────────────────────────────────────

    void run() {
        while (!quit_) {
            ++rounds_;
            for (const auto& [id, connection] : connections_) pump(*connection);
            const bool sent = send_out();    // what was sent leaves room to read more: go round again
            reap();
            wait(sent ? std::optional(std::chrono::milliseconds(0)) : until_something_is_due());
            poll_flows();
            ask_again();
            send_again();
        }
        // Everything submitted is taken back before its memory goes.
        for (const auto& [id, connection] : connections_) kill(*connection);
        const auto until = Clock::now() + std::chrono::seconds(2);
        while (!connections_.empty() && Clock::now() < until) {
            reap();
            wait(std::chrono::milliseconds(10));
        }
        for (const auto& [key, flow] : flows_) kal_close(kal_handle{kal::kind::datagram, flow.socket.h});
        flows_.clear();
    }

    // Until the first flow, or a guest that is to take a connection, is to be asked again; no bound where there is none. A flow's
    // idle end is seen then too, since none waits longer than kPollRarest.
    std::optional<std::chrono::milliseconds> until_something_is_due() const {
        auto due = Clock::time_point::max();
        for (const auto& c : connections_ | std::views::values)
            if (c->due) due = std::min(due, *c->due);
        if (flows_.empty() && coming_.empty() && due == Clock::time_point::max()) return std::nullopt;
        for (const auto& flow : flows_ | std::views::values) due = std::min(due, flow.due);
        for (const auto id : coming_)
            if (const auto at = connections_.find(id); at != connections_.end()) due = std::min(due, at->second->again);
        if (due == Clock::time_point::max()) return std::chrono::milliseconds(0);
        return std::max(std::chrono::ceil<std::chrono::milliseconds>(due - Clock::now()), std::chrono::milliseconds(0));
    }

    // Waits for what comes next, without a bound where none is given.
    void wait(std::optional<std::chrono::milliseconds> at_most) {
        std::array<kal_completion, 16> done;
        done.fill(kal::event::blank());
        const auto count = kal_event_wait(mail_->queue, done.data(), done.size(),
                                          at_most ? static_cast<kal_u64>(std::chrono::nanoseconds(*at_most).count()) : kal::event::forever);
        std::deque<std::function<void()>> letters;
        {
            const std::scoped_lock held{mail_->mutex};
            letters.swap(mail_->letters);
            mail_->frames = 0;
        }
        for (const auto& letter : letters) letter();
        for (std::int64_t i = 0; i < count; ++i)
            if (done[static_cast<std::size_t>(i)].tag != kMailTag) completed(done[static_cast<std::size_t>(i)]);
    }

    // ── frames ──────────────────────────────────────────────────────

    void push(packet::Frame frame) {
        if (out_.size() < kMostFrames) out_.push_back(std::move(frame));
    }
    bool send_out() {
        bool sent = false;
        for (; !out_.empty() && to_guest_(out_.front()); out_.pop_front()) sent = true;
        return sent;
    }
    void reply(Ip from, std::uint8_t protocol, packet::Bytes body) {
        // A guest that was silent until somebody came is asked for its card's address first: a frame for another card is
        // dropped by it, and a frame for every card is no connection's.
        if (guest_ == packet::Mac{}) {
            push(packet::arp_question(kGatewayAddress, kGateway, kGuest));
            if (unsent_.size() < kMostUnsent) unsent_.push_back({from, protocol, packet::Frame(body.begin(), body.end())});
            return;
        }
        push(packet::ip_frame(guest_, kGatewayAddress, from, kGuest, protocol, body));
    }

    void frame_in(const packet::Frame& frame) {
        const auto ethernet = packet::ethernet(frame);
        if (!ethernet || (ethernet->destination != kGatewayAddress && !(ethernet->destination[0] & 1))) return;
        guest_ = ethernet->source;
        for (auto& one : std::exchange(unsent_, {})) reply(one.from, one.protocol, one.body);
        if (ethernet->type == packet::kArp) {
            const auto arp = packet::arp(ethernet->payload);
            if (arp && arp->operation == 1 && (arp->target_ip == kGateway || arp->target_ip == kNames))
                push(packet::arp_answer(*arp, kGatewayAddress));
            return;
        }
        if (ethernet->type != packet::kIpv4) return;
        const auto ip = packet::ipv4(ethernet->payload);
        if (!ip) return;
        if (ip->protocol == packet::kUdp) {
            if (const auto datagram = packet::udp(*ip)) udp_in(*ip, *datagram);
            return;
        }
        if (ip->source != kGuest) return;    // nobody else is on this network
        if (ip->protocol == packet::kTcp) {
            if (const auto segment = packet::tcp(*ip)) tcp_in(*ip, *segment);
        } else if (ip->protocol == packet::kIcmp && (ip->destination == kGateway || ip->destination == kNames)
                   && ip->payload.size() >= 8 && ip->payload[0] == std::byte{8}) {
            reply(ip->destination, packet::kIcmp, packet::echo_reply(ip->payload));
        }
    }

    // ── what may be reached ─────────────────────────────────────────

    // The host's address a guest's destination stands for; nothing for what is no destination.
    std::optional<Ip> reached(Ip destination) const {
        if (destination == kGateway) return options_.loopback ? std::optional(packet::ip(127, 0, 0, 1)) : std::nullopt;
        const auto first = destination >> 24;
        const bool own = (destination & 0xffffff00u) == (kGateway & 0xffffff00u);
        if (own || first == 0 || first == 127 || first >= 224) return std::nullopt;
        return destination;
    }

    bool allowed(Ip destination, Ip host, std::uint16_t port) const {
        if (!options_.may) return false;
        const auto address = packet::text(host);
        const auto named = names_.find(destination);
        if (named == names_.end()) return options_.may(address, address, port);
        return std::ranges::any_of(named->second, [&](const std::string& name) { return options_.may(name, address, port); });
    }

    // ── DHCP and DNS ────────────────────────────────────────────────

    void udp_in(const packet::Ipv4& ip, const packet::Datagram& datagram) {
        if (datagram.destination_port == 67) return dhcp_in(datagram.payload);
        if (ip.source != kGuest) return;
        if (ip.destination == kNames && datagram.destination_port == 53) return dns_in(datagram);
        flow_out(ip, datagram);
    }

    void dhcp_in(packet::Bytes payload) {
        const auto asked = packet::dhcp(payload);
        if (!asked || (asked->type != 1 && asked->type != 3)) return;
        const packet::Lease lease{.yours = kGuest, .server = kGateway, .mask = packet::ip(255, 255, 255, 0),
                                  .router = kGateway, .dns = kNames, .mtu = options_.mtu};
        const auto answer = packet::dhcp_answer(*asked, asked->type == 1 ? 2 : 5, lease);
        const auto everyone = packet::ip(255, 255, 255, 255);
        push(packet::ip_frame(asked->client, kGatewayAddress, kGateway, everyone, packet::kUdp,
                              packet::datagram(kGateway, everyone, 67, 68, answer)));
    }

    void answer_dns(const packet::Query& query, std::uint16_t port, std::uint8_t code, std::span<const Ip> addresses) {
        const auto answer = packet::dns_answer(query, code, addresses);
        reply(kNames, packet::kUdp, packet::datagram(kNames, kGuest, 53, port, answer));
    }

    // The addresses the guest is told, and remembered as those of the name.
    std::vector<Ip> told(const std::string& name, std::span<const Ip> found) {
        std::vector<Ip> out;
        for (auto address : found) {
            if (address >> 24 == 127) {
                if (!options_.loopback) continue;
                address = kGateway;
            }
            if (address >> 24 == 0) continue;
            out.push_back(address);
            if (names_.size() >= kMostNamed && !names_.contains(address)) names_.erase(names_.begin());
            auto& names = names_[address];
            if (names.size() < 16) names.insert(name);
        }
        return out;
    }

    void dns_in(const packet::Datagram& datagram) {
        const auto query = packet::dns(datagram.payload);
        const auto port = datagram.source_port;
        if (!query) {
            if (const auto unread = packet::dns_unread(datagram.payload))
                reply(kNames, packet::kUdp, packet::datagram(kNames, kGuest, 53, port, *unread));
            return;
        }
        if (query->name.empty()) return answer_dns(*query, port, 3, {});    // what is no name exists nowhere
        if (const auto given = options_.names.find(query->name); given != options_.names.end())
            return answer_dns(*query, port, 0, told(query->name, {&given->second, 1}));
        if (options_.connect) return name_dns(*query, port);
        if (!options_.may || !options_.may(query->name, "", 0)) return answer_dns(*query, port, 5, {});    // refused
        if (query->type != 1) return answer_dns(*query, port, 0, {});    // no address of any other kind here
        // RFC 6761: these names are the loopback whatever a resolver says, and so where there is no resolver.
        if (query->name == "localhost" || query->name.ends_with(".localhost")) {
            constexpr Ip loopback = packet::ip(127, 0, 0, 1);
            return answer_dns(*query, port, 0, told(query->name, {&loopback, 1}));
        }
        if (resolving_ >= kMostResolving) return;    // the guest asks again
        ++resolving_;
        std::thread([this, mail = mail_, resolve = options_.resolve, query = *query, port] {
            auto found = resolve(query.name);
            mail->post([this, query, port, found = std::move(found)] {
                --resolving_;
                if (found.empty()) return answer_dns(query, port, 3, {});    // no such name
                answer_dns(query, port, 0, told(query.name, found));
            });
        }).detach();
    }

    // An address of the name's own, the same for as long as the network is; none is given to another name.
    void name_dns(const packet::Query& query, std::uint16_t port) {
        if (query.type != 1) return answer_dns(query, port, 0, {});
        auto at = given_.find(query.name);
        if (at == given_.end()) {
            if (given_.size() >= kMostNamed) return answer_dns(query, port, 2, {});    // no more: the server fails
            const Ip address = kNamed + static_cast<Ip>(given_.size()) + 1;
            at = given_.emplace(query.name, address).first;
            names_[address] = {query.name};
        }
        answer_dns(query, port, 0, {&at->second, 1});
    }

    // ── UDP ─────────────────────────────────────────────────────────

    void flow_out(const packet::Ipv4& ip, const packet::Datagram& datagram) {
        const Key key{datagram.source_port, ip.destination, datagram.destination_port};
        auto at = flows_.find(key);
        if (at == flows_.end()) {
            if (options_.connect && options_.datagram) return options_.datagram(datagram.source_port, ip.destination, datagram.destination_port, datagram.payload);
            const auto host = reached(ip.destination);
            if (options_.connect || !host || !allowed(ip.destination, *host, datagram.destination_port))
                return reply(kGateway, packet::kIcmp, packet::unreachable(ip));
            if (flows_.size() >= kMostFlows) close_flow(std::ranges::min_element(flows_, {}, [](const auto& f) { return f.second.used; }));
            Flow flow{.reached = *host};
            if (kal_datagram_open(nullptr, &flow.socket) != kal_ok) return;
            at = flows_.emplace(key, flow).first;
        }
        at->second.used = at->second.due = Clock::now();
        at->second.interval = kPollSoonest;
        const auto to = endpoint(at->second.reached, datagram.destination_port);
        kal_datagram_send_to(at->second.socket, datagram.payload.data(), datagram.payload.size(), &to);
    }

    void close_flow(std::map<Key, Flow>::iterator flow) {
        kal_close(kal_handle{kal::kind::datagram, flow->second.socket.h});
        flows_.erase(flow);
    }

    // What has arrived for a flow from where it was sent.
    void receive_flow(const Key& key, Flow& flow) {
        std::array<std::byte, 65535> bytes;
        const auto expected = endpoint(flow.reached, key.port);
        for (int i = 0; i < 16; ++i) {
            kal_endpoint from{};
            // The shortest bound there is: zero would be no bound at all.
            const auto n = kal_timeout_recv_from(flow.socket, bytes.data(), bytes.size(), &from, 1);
            if (n < 0) return;
            if (from.addr_len != 4 || from.port != expected.port || !std::ranges::equal(std::span(from.addr, 4), std::span(expected.addr, 4)))
                continue;
            if (static_cast<std::size_t>(n) + 28 > options_.mtu) continue;    // the guest takes no fragments from here
            flow.used = Clock::now();
            flow.interval = kPollSoonest;
            reply(key.destination, packet::kUdp,
                  packet::datagram(key.destination, kGuest, key.port, key.guest_port, std::span(bytes).first(static_cast<std::size_t>(n))));
        }
    }

    void poll_flows() {
        const auto now = Clock::now();
        for (auto at = flows_.begin(); at != flows_.end();) {
            auto& flow = at->second;
            if (now >= flow.due) {
                receive_flow(at->first, flow);
                flow.due = now + flow.interval;
                flow.interval = std::min(flow.interval * 2, kPollRarest);
            }
            const auto next = std::next(at);
            if (now - flow.used > kFlowIdle) close_flow(at);
            at = next;
        }
    }

    // ── TCP ─────────────────────────────────────────────────────────

    void send_segment(const Key& key, std::uint32_t sequence, std::uint32_t acknowledged, std::uint8_t flags, std::uint16_t window,
                      packet::Bytes payload = {}) {
        packet::Segment header{.source_port = key.port, .destination_port = key.guest_port, .sequence = sequence,
                               .acknowledged = acknowledged, .flags = flags, .window = window};
        if (flags & packet::kSyn) header.mss = static_cast<std::uint16_t>(options_.mtu - 40);
        reply(key.destination, packet::kTcp, packet::segment(key.destination, kGuest, header, payload));
    }
    void emit(Connection& c, std::uint8_t flags, packet::Bytes payload = {}) {
        send_segment(c.key, c.next, c.expected, flags, c.offered(), payload);
        c.next += static_cast<std::uint32_t>(payload.size()) + ((flags & (packet::kSyn | packet::kFin)) ? 1 : 0);
    }

    // A reset for a segment that has no connection here.
    void refuse(const Key& key, const packet::Segment& s) {
        if (s.flags & packet::kAck) return send_segment(key, s.acknowledged, 0, packet::kRst, 0);
        const auto length = static_cast<std::uint32_t>(s.payload.size()) + ((s.flags & packet::kSyn) ? 1 : 0) + ((s.flags & packet::kFin) ? 1 : 0);
        send_segment(key, 0, s.sequence + length, packet::kRst | packet::kAck, 0);
    }

    void kill(Connection& c) {
        if (c.dead) return;
        c.dead = true;
        settle(c, false);
        if (c.reading) kal_event_cancel(mail_->queue, c.id | kRead);
        if (c.writing_now) kal_event_cancel(mail_->queue, c.id | kWrite);
        keys_.erase(c.key);
    }
    void reset(Connection& c) {
        emit(c, packet::kRst | packet::kAck);
        kill(c);
    }
    void reap() {
        std::erase_if(connections_, [](const auto& entry) {
            const auto& c = *entry.second;
            return c.dead && !c.reading && !c.writing_now;
        });
    }

    // How a connection to `destination` is opened, on a thread of its own; nothing for one that is refused.
    std::function<void(Opened&)> way(Ip destination, std::uint16_t port) {
        const auto host = reached(destination);
        if (!host) return {};
        if (!options_.connect) {
            if (!allowed(destination, *host, port)) return {};
            return [to = endpoint(*host, port)](Opened& opened) {
                const kal_place at = kal::conn::at(to);
                opened.condition = kal_conn_open(kal::conn::stream.bits, &at, &opened.conn);
            };
        }
        const auto named = names_.find(destination);
        if (named == names_.end() && (destination & kNamedMask) == kNamed) return {};    // an address of no name
        const auto name = named == names_.end() ? packet::text(*host) : *named->second.begin();
        return [connect = options_.connect, name, port](Opened& opened) {
            if (const auto made = connect(name, port)) opened.conn = *made, opened.condition = kal_ok;
        };
    }

    void open(const Key& key, const packet::Segment& s) {
        if (connections_.size() >= kMostConnections || connecting_ >= kMostConnecting) return refuse(key, s);
        auto connect = way(key.destination, key.port);
        if (!connect) return refuse(key, s);
        auto connection = std::make_unique<Connection>();
        connection->id = ++last_id_ << 8;
        connection->key = key;
        connection->expected = s.sequence + 1;
        connection->next = connection->acknowledged = static_cast<std::uint32_t>(random_());
        connection->window = s.window;
        connection->mss = std::clamp<std::uint16_t>(s.mss.value_or(536), 64, static_cast<std::uint16_t>(options_.mtu - 40));
        const auto id = connection->id;
        keys_[key] = id;
        connections_[id] = std::move(connection);
        ++connecting_;
        std::thread([this, mail = mail_, id, connect = std::move(connect)] {
            auto opened = std::make_shared<Opened>();
            connect(*opened);
            mail->post([this, id, opened] { connected(id, *opened); });
        }).detach();
    }

    // Somebody comes to the guest: it is asked as a host asks (RFC 9293 3.10.1), and answers in `answered`.
    void come(Ip from, std::uint16_t port, Opened& opened, std::function<void(bool)> took) {
        Key key{port, from, 0};
        for (int i = 0; i < kMostConnections && (key.port == 0 || keys_.contains(key)); ++i) {
            key.port = next_port_;
            next_port_ = next_port_ == 65535 ? kFirstPort : static_cast<std::uint16_t>(next_port_ + 1);
        }
        if (connections_.size() >= kMostConnections || coming_.size() >= kMostConnecting || port == 0 || keys_.contains(key)) {
            if (took) took(false);
            return;
        }
        auto connection = std::make_unique<Connection>();
        auto& c = *connection;
        c.id = ++last_id_ << 8;
        c.key = key;
        c.conn = opened.conn;
        opened.taken = c.held = true;
        c.took = took ? std::move(took) : [](bool) {};
        c.next = c.acknowledged = static_cast<std::uint32_t>(random_());
        keys_[key] = c.id;
        coming_.insert(c.id);
        connections_[c.id] = std::move(connection);
        ask(c);
    }
    void ask(Connection& c) {
        c.next = c.acknowledged;
        emit(c, packet::kSyn);
        c.again = Clock::now() + kAskAgain;
        ++c.asks;
    }
    void ask_again() {
        const auto now = Clock::now();
        for (auto at = coming_.begin(); at != coming_.end();) {
            const auto id = *at++;
            auto& c = *connections_.at(id);
            if (now < c.again) continue;
            if (c.asks < kAsks) ask(c);
            else kill(c);    // nobody is there
        }
    }
    void answered(Connection& c, const packet::Segment& s) {
        if (!(s.flags & packet::kAck) || s.acknowledged != c.next) {
            if (s.flags & packet::kAck) send_segment(c.key, s.acknowledged, 0, packet::kRst, 0);    // of another time
            return;
        }
        if (!(s.flags & packet::kSyn)) return;
        c.acknowledged = c.lost_before = s.acknowledged;
        c.opening = false;
        c.expected = s.sequence + 1;
        c.window = s.window;
        c.mss = std::clamp<std::uint16_t>(s.mss.value_or(536), 64, static_cast<std::uint16_t>(options_.mtu - 40));
        c.connected = true;
        emit(c, packet::kAck);
        settle(c, true);
    }
    // What is under way is waited for from when it went, or from when the guest was heard last.
    void watches(Connection& c) {
        if (!c.owes()) c.due.reset();
        else if (!c.due) c.due = Clock::now() + c.patience;
    }
    void send_again() {
        const auto now = Clock::now();
        for (const auto& c : connections_ | std::views::values) {
            if (!c->due || now < *c->due) continue;
            // What waits for room on its card has not gone yet.
            if (out_.empty() && c->owes()) send_first(*c), c->lost_before = c->next;
            c->patience = std::min(c->patience * 2, kSendRarest);
            c->due      = now + c->patience;
        }
    }
    // The first of what the guest has not acknowledged.
    void send_first(Connection& c) {
        const auto says = [&](std::uint32_t at, std::uint8_t flags, packet::Bytes bytes = {}) { send_segment(c.key, at, c.expected, flags, c.offered(), bytes); };
        if (c.opening) return says(c.acknowledged, packet::kSyn | packet::kAck);
        if (const auto went = c.kept.under_way(); !went.empty()) {
            const auto n = std::min<std::size_t>({went.size(), c.mss, std::max<std::size_t>(c.window, 1)});
            return says(c.acknowledged, packet::kAck | packet::kPsh, went.first(n));
        }
        if (c.next != c.acknowledged) return says(c.acknowledged, packet::kFin | packet::kAck);
        says(c.next - 1, packet::kAck);    // it answers with the room it has
    }
    // The guest has all before `to`.
    void has(Connection& c, std::uint32_t to) {
        const auto more = to - c.acknowledged;
        if (more == 0 || more > c.next - c.acknowledged) return;
        // Our SYN and our FIN are counted and are no bytes: the one is before all of them, the other after.
        c.kept.arrives(std::min<std::size_t>(more - (c.opening ? 1 : 0), c.kept.under_way().size()));
        c.opening = false;
        c.acknowledged = to;
        c.patience = kSendAgain;
        c.due.reset();
        if (static_cast<std::int32_t>(c.lost_before - to) > 0) send_first(c);
    }
    void settle(Connection& c, bool took) {
        coming_.erase(c.id);
        if (const auto told = std::exchange(c.took, nullptr)) told(took);
    }

    void connected(std::uint64_t id, Opened& opened) {
        --connecting_;
        const auto at = connections_.find(id);
        if (at == connections_.end() || at->second->dead) return;
        auto& c = *at->second;
        if (opened.condition != kal_ok) {    // refused, as the host was
            send_segment(c.key, 0, c.expected, packet::kRst | packet::kAck, 0);
            return kill(c);
        }
        c.conn = opened.conn;
        opened.taken = c.connected = c.held = true;
        c.lost_before = c.acknowledged;
        emit(c, packet::kSyn | packet::kAck);
    }

    void tcp_in(const packet::Ipv4& ip, const packet::Segment& s) {
        const Key key{s.source_port, ip.destination, s.destination_port};
        const auto at = keys_.find(key);
        if (at == keys_.end()) {
            if (s.flags & packet::kRst) return;
            if ((s.flags & (packet::kSyn | packet::kAck)) != packet::kSyn) return refuse(key, s);
            return open(key, s);
        }
        auto& c = *connections_.at(at->second);
        if (s.flags & packet::kRst) return kill(c);
        if (c.took) return answered(c, s);
        if (!c.connected) return;    // not yet said to be open: the guest sends its SYN again
        // What has no place in the connection is answered with what has (RFC 9293 3.10.7.4): that is how the
        // guest learns that an idle connection is there, and that a window it was told closed still is.
        if (s.flags & packet::kSyn) {
            if (c.next - c.acknowledged == 1 && !c.closed)    // sent again: our answer to it was not taken
                return send_segment(c.key, c.acknowledged, c.expected, packet::kSyn | packet::kAck, c.offered());
            return emit(c, packet::kAck);
        }
        if (!in_window(c, s)) return emit(c, packet::kAck);
        if (!(s.flags & packet::kAck)) return;
        if (static_cast<std::int32_t>(s.acknowledged - c.next) > 0) return emit(c, packet::kAck);    // of what was never sent
        c.window = s.window;
        has(c, s.acknowledged);
        bool answer = !s.payload.empty() || (s.flags & packet::kFin);
        // What of the payload is new: from the byte expected on, where the segment reaches it.
        const std::uint32_t seen = c.expected - s.sequence;
        if (seen < s.payload.size() && !c.guest_closed) {
            const auto fresh = s.payload.subspan(seen);
            const auto n = std::min<std::size_t>(fresh.size(), c.offered());
            c.to_host.insert(c.to_host.end(), fresh.begin(), fresh.begin() + static_cast<std::ptrdiff_t>(n));
            c.expected += static_cast<std::uint32_t>(n);
        }
        if ((s.flags & packet::kFin) && !c.guest_closed && s.sequence + static_cast<std::uint32_t>(s.payload.size()) == c.expected) {
            c.guest_closed = true;
            ++c.expected;
        }
        if (answer) emit(c, packet::kAck);
        if (over(c)) kill(c);    // at once: what comes after this segment finds no connection
    }

    // Whether some of a segment lies where the connection takes bytes. A closed window still takes what
    // stands at its edge, so that its acknowledgement is heard.
    static bool in_window(const Connection& c, const packet::Segment& s) {
        const auto room = std::max<std::uint32_t>(c.offered(), 1);
        const auto length = static_cast<std::uint32_t>(s.payload.size()) + ((s.flags & packet::kFin) ? 1 : 0);
        return s.sequence - c.expected < room || (length && s.sequence + length - 1 - c.expected < room);
    }

    // Both ends have closed and the guest has all that was sent to it.
    static bool over(const Connection& c) { return c.closed && c.shut && c.acknowledged == c.next; }

    // Moves what can be moved, both ways.
    void pump(Connection& c) {
        if (c.dead || !c.connected) return;
        if (!c.writing_now && !c.to_host.empty()) {
            c.writing.swap(c.to_host);
            c.to_host.clear();
            if (kal_event_write(mail_->queue, c.stream(), c.writing.data(), c.writing.size(), c.id | kWrite) != kal_ok) return reset(c);
            c.writing_now = true;
        }
        if (c.guest_closed && !c.shut && !c.writing_now && c.to_host.empty()) {
            kal::conn::shutdown(c.conn, kal::conn::shut::write);
            c.shut = true;
        }
        send_data(c);
        if (!c.reading && !c.host_ended && c.kept.waiting().empty() && out_.size() < kReadAhead) {
            if (kal_event_read(mail_->queue, c.stream(), c.received.data(), c.received.size(), c.id | kRead) != kal_ok) return reset(c);
            c.reading = true;
        }
        if (c.host_ended && c.kept.waiting().empty() && !c.closed && out_.size() < kMostFrames) {
            emit(c, packet::kFin | packet::kAck);
            c.closed = true;
        }
        if (over(c)) return kill(c);
        watches(c);
    }

    // The host's bytes, as far as the guest's window takes them.
    void send_data(Connection& c) {
        for (auto waits = c.kept.waiting(); !waits.empty() && out_.size() < kMostFrames; waits = c.kept.waiting()) {
            const std::uint32_t outstanding = c.next - c.acknowledged;
            if (outstanding >= c.window) break;
            const auto n = std::min<std::size_t>({waits.size(), c.mss, c.window - outstanding});
            emit(c, packet::kAck | packet::kPsh, waits.first(n));
            c.kept.goes(n);
        }
    }

    void completed(const kal_completion& done) {
        const auto at = connections_.find(done.tag & ~std::uint64_t{0xff});
        if (at == connections_.end()) return;
        auto& c = *at->second;
        const bool read = (done.tag & 0xff) == kRead;
        (read ? c.reading : c.writing_now) = false;
        if (c.dead) return;
        if (done.result < 0) return reset(c);
        if (!read) {
            const bool was_full = c.offered() < c.mss;
            c.writing.clear();
            if (was_full) emit(c, packet::kAck);    // the window opened
        } else if (done.result == 0) {
            c.host_ended = true;
        } else {
            c.kept.comes(std::span(c.received).first(static_cast<std::size_t>(done.result)));
        }
    }

    Options                                              options_;
    ToGuest                                              to_guest_;
    std::shared_ptr<Mail>                                mail_;
    std::thread                                          thread_;
    bool                                                 quit_ { false };
    std::atomic<std::uint64_t>                           rounds_ { 0 };
    struct Unsent { Ip from; std::uint8_t protocol; packet::Frame body; };
    packet::Mac                                          guest_ {};    // all zeros until it has sent something
    std::vector<Unsent>                                  unsent_;      // for it, until then
    std::deque<packet::Frame>                            out_;
    std::map<std::uint64_t, std::unique_ptr<Connection>> connections_;
    std::map<Key, std::uint64_t>                         keys_;    // of those not dead
    std::map<Key, Flow>                                  flows_;
    std::map<Ip, std::set<std::string>>                  names_;    // what each address was resolved from
    std::map<std::string, Ip>                            given_;    // the addresses made for names
    std::set<std::uint64_t>                              coming_;    // connections the guest did not answer yet
    std::uint16_t                                        next_port_ { kFirstPort };
    std::size_t                                          connecting_ { 0 }, resolving_ { 0 };
    std::uint64_t                                        last_id_ { 0 };
    std::mt19937                                         random_ { std::random_device{}() };
};

Network::Network(Options options, ToGuest to_guest) : stack_(std::make_unique<Stack>(std::move(options), std::move(to_guest))) {}
Network::~Network() = default;
void Network::from_guest(packet::Bytes frame) { stack_->from_guest(frame); }
void Network::room() { stack_->room(); }
void Network::open(Ip from, std::uint16_t port, kal_conn conn, std::function<void(bool)> took) { stack_->open(from, port, conn, std::move(took)); }
void Network::datagram(Ip from, std::uint16_t from_port, std::uint16_t port, packet::Bytes payload) { stack_->datagram(from, from_port, port, payload); }
std::uint64_t Network::rounds() const { return stack_->rounds(); }

}  // namespace openhal::net::user
