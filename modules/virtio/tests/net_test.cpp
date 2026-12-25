// openhal.virtio.net driven as a guest's driver drives it: its configuration, frames both ways, what is
// dropped, and random input with a fixed seed.
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.machine;
import openhal.machine;
import openhal.virtio;
import openhal.virtio.net;
import openhal.virtio.harness;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::virtio::harness;

namespace {

constexpr virtio::Net::Address kAddress{0x02, 0, 0, 0, 0, 0x15};

// A card whose sent frames are kept, and the times it was told of room.
struct Card {
    std::vector<std::string> sent;
    int                      room{0};
    virtio::Net              net{kAddress,
                                 [this](machine::Bytes f) { sent.emplace_back(reinterpret_cast<const char*>(f.data()), f.size()); },
                                 [this] { ++room; }};
};

std::string frame(std::size_t size, char with) { return std::string(size, with); }

// One frame the guest sends, its virtio header in front.
void send(Guest& guest, const std::string& bytes, std::uint64_t at = 0x80000) {
    for (std::uint64_t i = 0; i < 12; ++i) guest.put(at + i, 0, 1);
    guest.write_text(at + 12, bytes);
    guest.add(1, {{at, 12, false}, {at + 12, static_cast<std::uint32_t>(bytes.size()), false}});
    guest.kick(1);
}

}  // namespace

UTest Virtio__ANetworkCardHoldsOpenhalsChecks{"Virtio.ANetworkCardHoldsOpenhalsChecks", tag{"virtio"}, clause{"HAL-VIRTIO-NET"}, [] {
    Card card;
    const auto report = conformance::check_device(card.net);
    expect(report.ok()) << told(report);
}};

UTest Virtio__ANetworkCardCarriesFramesBothWays{"Virtio.ANetworkCardCarriesFramesBothWays", tag{"virtio"}, clause{"HAL-VIRTIO-NET"}, [] {
    Card card;
    Guest guest(card.net);
    expect(eq(guest.read_register(0x008), 1u));
    std::array<std::byte, 12> config{};
    card.net.read(0x100, config);
    for (std::size_t i = 0; i < 6; ++i) expect(eq(std::to_integer<int>(config[i]), int{kAddress[i]}));
    expect(eq(std::to_integer<int>(config[6]), 1));    // the link is up
    expect(eq(std::to_integer<int>(config[10]) | std::to_integer<int>(config[11]) << 8, 1500));
    guest.write_register(0x14, 0);
    const auto offered = guest.read_register(0x10);
    expect((offered >> 3 & 1) != 0 && (offered >> 5 & 1) != 0 && (offered >> 16 & 1) != 0);
    expect(eq(offered & 0x7u, 0u));    // no checksum offload

    guest.start(2);
    send(guest, frame(60, 'a'));
    send(guest, frame(1518, 'b'), 0x82000);
    expect(fatal(eq(card.sent.size(), 2u)));
    expect(eq(card.sent[0], frame(60, 'a')));
    expect(eq(card.sent[1].size(), 1518u));
    expect(guest.used(1) == std::vector<std::uint32_t>{0, 0});
    send(guest, frame(13, 'c'));    // shorter than an Ethernet header
    send(guest, frame(1519, 'd'), 0x82000);    // longer than the MTU allows
    expect(eq(card.sent.size(), 2u));
    expect(eq(guest.used(1).size(), 2u));    // taken all the same

    const auto incoming = std::as_bytes(std::span("to the guest, sixty bytes or so"));
    expect(eq(card.room, 0));    // nothing has waited for room
    expect(!card.net.receive(incoming));    // no room yet
    guest.add(0, {{0x90000, 1526, true}});
    guest.kick(0);
    expect(eq(card.room, 1));
    guest.kick(0);
    expect(eq(card.room, 1));    // said once
    expect(card.net.receive(incoming));
    expect(guest.used(0) == std::vector<std::uint32_t>{static_cast<std::uint32_t>(12 + incoming.size())});
    expect(eq(guest.get(0x90000 + 10, 2), std::uint64_t{1}));    // one buffer
    expect(eq(guest.text(0x9000c, 12), std::string("to the guest")));
    expect(!card.net.receive(incoming));
    guest.add(0, {{0x90000, 20, true}});
    guest.kick(0);
    expect(card.net.receive(incoming));    // a buffer too small takes nothing, and the frame is lost
    expect(guest.used(0) == std::vector<std::uint32_t>{0});
    expect(guest.guards_untouched());
}};

UTest Virtio__AFrameMayBeAnsweredFromWithinItsSending{"Virtio.AFrameMayBeAnsweredFromWithinItsSending", tag{"virtio"}, clause{"HAL-VIRTIO-NET"}, [] {
    virtio::Net* card = nullptr;
    int answered = 0;
    virtio::Net echo(kAddress, [&](machine::Bytes f) { answered += card->receive(f); });
    card = &echo;
    Guest guest(echo);
    guest.start(2);
    guest.add(0, {{0x90000, 1526, true}});
    guest.kick(0);
    send(guest, frame(64, 'e'));
    expect(eq(answered, 1));
    expect(eq(guest.text(0x9000c, 64), frame(64, 'e')));
}};

UTest Virtio__RandomInputOfANetworkCardNeitherFailsNorReachesOutside{"Virtio.RandomInputOfANetworkCardNeitherFailsNorReachesOutside",
    tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, clause{"HAL-VIRTIO-NET"}, [] {
    const char* asked = std::getenv("OPENHAL_FUZZ_ROUNDS");
    const auto rounds = asked ? std::stoull(asked) : 100'000ull;
    std::mt19937_64 random{20261225};
    std::uint64_t sent = 0, longest = 0, finished = 0;
    virtio::Net net(kAddress, [&](machine::Bytes f) {
        ++sent;
        longest = std::max<std::uint64_t>(longest, f.size());
    });
    Guest guest(net);
    std::optional<Scribbler> other(std::in_place, guest.memory(), 20261230);
    const std::vector<std::byte> incoming(1600, std::byte{'i'});
    for (std::uint64_t round = 0; round < rounds; ++round) {
        if (net.broken() || round % 64 == 0) guest.start(2);
        const auto queue = static_cast<std::uint32_t>(random() % 2);
        guest.add(queue, {{0x80000 + random() % 64, static_cast<std::uint32_t>(random() % 24), queue == 0 || random() % 16 == 0},
                          {0x81000 + random() % 64, static_cast<std::uint32_t>(random() % 1600), queue == 0 || random() % 16 == 0}});
        if (random() % 16 == 0) guest.put(Guest::base(queue) + (random() % 0x3000) / 8 * 8, random() % 2 ? random() % kMemory : random(), 8);
        guest.kick(queue);
        if (random() % 2) net.receive(std::span(incoming).first(random() % incoming.size()));
        finished += guest.used(queue).size();
    }
    other.reset();
    net.detach();
    expect(guest.guards_untouched());
    expect(le(longest, std::uint64_t{1518}));
    expect(gt(sent, rounds / 20)) << sent;
    expect(gt(finished, rounds / 10)) << finished;
}};
