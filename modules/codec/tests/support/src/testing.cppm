// openhal.codec.testing: what the cases of video share: a provider in this process, pictures that move, and what became of each.
export module openhal.codec.testing;

import std;
export import openhal.client.video;
export import openhal.link;

export namespace openhal::codec::testing {

// A provider on a thread of its own, which `serves` one end, and its user.
struct Room {
    std::jthread                   provides;
    std::shared_ptr<client::Video> video;
    explicit Room(std::function<void(std::shared_ptr<link::End>)> serves);
};

// The same for openhal's own check, without a client between.
struct Harness {
    explicit Harness(std::function<void(std::shared_ptr<link::End>)> serves);
    std::span<std::byte>   memory(std::uint64_t bytes);
    void                   send(const Message& m);
    std::optional<Message> receive();

    std::jthread                               provides;
    std::shared_ptr<link::End>                 end;
    std::optional<link::Inbox>                 inbox;
    std::vector<std::shared_ptr<link::Shared>> made;
};

enum class Shows { page, film, colours };
// A page of text that scrolls, and a square that moves over it; what changes everywhere; or broad stripes of one colour each.
void draw(std::span<std::byte> pixels, std::size_t stride, std::uint32_t width, std::uint32_t height, int at, Shows shows = Shows::page);
// How alike two pictures are, in decibels.
double alike(const client::Coder::Place& a, const client::Coder::Place& b, std::uint32_t width, std::uint32_t height);
// The same of the middles of `colours`, where no neighbour's colour is mixed in.
int off(const client::Coder::Place& a, const client::Coder::Place& b, std::uint32_t width, std::uint32_t height, bool deep);

// An encoder and a decoder of one form.
struct Pair {
    struct Wish {
        std::string   form;
        std::uint32_t width { 320 }, height { 240 }, kind { kind::halved };
        Pace          pace {};
        Shows         shows { Shows::page };
        std::uint32_t device { 0 };            // that encodes
    };
    struct Went {
        bool        whole { false };
        std::size_t bytes { 0 };
        double      alike { 0 };
        int         off { 0 };                 // of `colours`: the greatest difference in the middle of a stripe, of 255 or of 1023
        std::string failed;
    };
    struct Change { bool whole { false }, loses { false }, spoils { false }; };

    Pair(Room& room, const Wish& wish);
    // One picture through both: it may be asked for whole, its bytes not come to the other side, or come there damaged.
    Went go(int at, Change change);
    Went go(int at) { return go(at, Change{}); }

    Wish                           is;
    std::shared_ptr<client::Coder> out, in;
};

}  // namespace openhal::codec::testing

module :private;

namespace openhal::codec::testing {

using namespace std::chrono_literals;

Room::Room(std::function<void(std::shared_ptr<link::End>)> serves) {
    auto ends = link::End::pair();
    provides  = std::jthread{std::move(serves), std::move(ends->second)};
    if (auto met = client::Video::at({std::move(ends->first), nullptr})) video = *std::move(met);
}

Harness::Harness(std::function<void(std::shared_ptr<link::End>)> serves) {
    auto ends = link::End::pair();
    provides  = std::jthread{std::move(serves), std::move(ends->second)};
    end       = std::move(ends->first);
    inbox.emplace(end);
}
std::span<std::byte> Harness::memory(std::uint64_t bytes) {
    auto shared = link::Shared::make(bytes);
    return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
}
void Harness::send(const Message& m) { end->send(encode(m), provider::handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
std::optional<Message> Harness::receive() {
    const auto received = inbox->wait(10s);
    if (!received) return std::nullopt;
    auto m = decode(received->bytes);
    return m ? std::optional(*std::move(m)) : std::nullopt;
}

void draw(std::span<std::byte> pixels, std::size_t stride, std::uint32_t width, std::uint32_t height, int at, Shows shows) {
    for (std::uint32_t y = 0; y < height; ++y) {
        auto* const row = reinterpret_cast<std::uint32_t*>(pixels.data() + std::size_t{y} * stride);
        if (shows == Shows::film) {
            for (std::uint32_t x = 0; x < width; ++x) {
                const std::uint32_t light = 40 + ((((x + at * 8) >> 4) * 73 ^ ((y + at * 4) >> 4) * 151) % 160) + ((x * 31 + y * 17 + at * 7) & 15);
                row[x] = 0xff000000u | light << 16 | (light * 3 / 4) << 8 | (255 - light);
            }
            continue;
        }
        if (shows == Shows::colours) {
            constexpr std::array kStripes{0xffe02020u, 0xff20e020u, 0xff2020e0u, 0xff20d0d0u, 0xffd020d0u, 0xffd0d020u, 0xffffffffu, 0xff000000u, 0xff808080u};
            for (std::uint32_t x = 0; x < width; ++x) row[x] = kStripes[(x / 64 + y / 64) % kStripes.size()];
            continue;
        }
        const auto line = y + static_cast<std::uint32_t>(at) * 4;
        for (std::uint32_t x = 0; x < width; ++x) {
            const bool ink = line / 8 % 3 == 0 && (x / 6 * 7 + line / 24 * 13) % 5 < 3;
            const auto left = 40 + static_cast<std::uint32_t>(at) * 3 % (width - 110);
            const bool box = x > left && x < left + 60 && y > 40 && y < 100;
            row[x] = box ? 0xff2060e0u : ink ? 0xff202020u : 0xfff8f8f8u;
        }
    }
}

double alike(const client::Coder::Place& a, const client::Coder::Place& b, std::uint32_t width, std::uint32_t height) {
    std::uint64_t sum = 0;
    for (std::size_t y = 0; y < height; ++y) {
        const auto* const one = reinterpret_cast<const std::uint8_t*>(a.picture.data() + y * a.stride);
        const auto* const two = reinterpret_cast<const std::uint8_t*>(b.picture.data() + y * b.stride);
        for (std::size_t x = 0; x < std::size_t{width} * 4; ++x) sum += static_cast<std::uint64_t>((one[x] - two[x]) * (one[x] - two[x]));
    }
    return 10 * std::log10(255.0 * 255.0 / std::max(static_cast<double>(sum) / (std::size_t{width} * height * 4), 1e-9));
}

int off(const client::Coder::Place& a, const client::Coder::Place& b, std::uint32_t width, std::uint32_t height, bool deep) {
    int most = 0;
    for (std::size_t y = 32; y < height; y += 64)
        for (std::size_t x = 32; x < width; x += 64) {
            std::uint32_t one, two;
            std::memcpy(&one, &a.picture[y * a.stride + x * 4], 4), std::memcpy(&two, &b.picture[y * b.stride + x * 4], 4);
            const int bits = deep ? 10 : 8, all = (1 << bits) - 1;
            for (int c = 0; c < 3; ++c) most = std::max(most, std::abs(static_cast<int>(one >> c * bits & all) - static_cast<int>(two >> c * bits & all)));
        }
    return most;
}

Pair::Pair(Room& room, const Wish& wish) : is{wish} {
    const auto one = [&](Way way) { return room.video->coder({.way = way, .form = wish.form, .kind = wish.kind, .width = wish.width, .height = wish.height, .pace = wish.pace, .device = way == Way::encodes ? wish.device : 0}).value_or(nullptr); };
    out = one(Way::encodes);
    in  = one(Way::decodes);
}

Pair::Went Pair::go(int at, Change change) {
    const auto from = out->place(5s);
    if (!from) return {.failed = out->closed().value_or("there is no place")};
    draw(from->picture, from->stride, is.width, is.height, at, is.shows);
    out->give(*from, 0, change.whole);
    const auto coded = out->done(20s);
    if (!coded) return {.failed = out->closed().value_or("it is not encoded")};
    Went went{.whole = coded->whole, .bytes = coded->place.bytes.size(), .failed = coded->failed};
    if (!change.loses && went.failed.empty()) {
        const auto to = in->place(5s);
        if (!to) return {.failed = in->closed().value_or("there is no place")};
        std::ranges::copy(coded->place.bytes, to->bytes.begin());
        if (change.spoils) for (std::size_t i = 0; i < went.bytes; i += 7) to->bytes[i] ^= std::byte{0x5a};
        in->give(*to, static_cast<std::uint32_t>(went.bytes));
        const auto shown = in->done(20s);
        went.failed = shown ? shown->failed : in->closed().value_or("it is not decoded");
        if (shown) {
            went.alike = testing::alike(coded->place, shown->place, is.width, is.height);
            if (is.shows == Shows::colours) went.off = off(coded->place, shown->place, is.width, is.height, is.kind == kind::deep || is.kind == kind::deep_full);
            in->let_go(shown->place);
        }
    }
    out->let_go(coded->place);
    return went;
}

}  // namespace openhal::codec::testing
