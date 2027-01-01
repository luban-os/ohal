// The whole way of a picture of 3840 by 2160 to a display of another computer, with the hardware of this one at both ends: a program draws,
// what it drew is encoded, goes over a network, is decoded and given to whoever shows it. OPENHAL_TEST_MEASURE says how many a second.
//
// Between two computers that are there: OPENHAL_TEST_LENDS=<port> at the one that shows, OPENHAL_TEST_AT=<address>:<port> at the one that draws.
// Each says which picture it had when, by its own clock.
import std;
import mcpplibs.mtest;
import openhal.client.displays;
import openhal.codec.system;
import openhal.codec.testing;
import openhal.display.provider;
import openhal.far.displays;
import openhal.far.lends;
import openhal.far.testing;
import openhal.link.talk;
import openkal.conn;
import openkal.stream;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::far;
using namespace openhal::far::testing;
namespace d = openhal::display;
using openhal::codec::testing::Shows;

namespace {

constexpr std::uint32_t kWidth = 3840, kHeight = 2160, kMarks = 12, kMark = 48;

// A picture's number, written on it so that it is read whatever a codec makes of it.
void marks(std::uint32_t* row0, std::size_t stride, std::uint32_t number) {
    for (std::uint32_t b = 0; b < kMarks; ++b)
        for (std::uint32_t y = 0; y < kMark; ++y) std::ranges::fill(std::span(row0 + y * stride + b * kMark, kMark), (number >> b & 1) != 0 ? 0xffffffffu : 0xff000000u);
}

// A display nobody sees, which notes when it was given which picture and says at its next one that it is shown.
class Notes final : public d::Backend {
public:
    explicit Notes(std::uint32_t rate) : rate_{rate}, seen(4096) {}
    std::vector<std::string> parts() const override { return {"display"}; }
    bool copies() const override { return false; }
    void begin(d::Talk& talk) override {
        talk_ = &talk;
        const d::Mode mode{kWidth, kHeight, rate_ * 1000};
        talk.there(1, {.kind = Kind::Display, .id = "1", .name = "a screen"}, d::Display{.display = 1, .origin = d::Origin::virtual_, .mode = mode.packed(), .modes = {mode.packed()}});
    }
    void frame(std::uint32_t, std::uint64_t number, d::Picture picture, std::vector<d::Rect>) override {
        std::uint32_t of = 0;
        for (std::uint32_t b = 0; b < kMarks; ++b) {
            std::uint32_t pixel;
            std::memcpy(&pixel, picture.at(static_cast<std::int32_t>(b * kMark + kMark / 2), kMark / 2), 4);
            of |= (pixel >> 8 & 255) > 128 ? 1u << b : 0;
        }
        if (of < seen.size() && seen[of] == 0) seen[of] = link::now(), ++count;
        const auto period = 1'000'000'000 / rate_;
        due_ = std::max(link::now(), (link::now() / period + 1) * period), number_ = number;
        const std::lock_guard held{mutex_};
    }
    void pointer(const d::Pointer&, std::optional<d::Picture>) override {}
    void set(const d::Set&, std::optional<d::Picture>) override {}
    void told(const d::Message&) override {}
    void wait() override {
        std::unique_lock held{mutex_};
        const auto until = due_ ? std::chrono::nanoseconds{due_ > link::now() ? due_ - link::now() : 0} : std::chrono::nanoseconds{100ms};
        changed_.wait_for(held, until, [&] { return rung_; });
        rung_ = false;
        held.unlock();
        if (due_ && link::now() >= due_) talk_->say(d::Shown{1, number_, std::exchange(due_, 0)});
    }
    void wake() override {
        {
            const std::lock_guard held{mutex_};
            rung_ = true;
        }
        changed_.notify_all();
    }
    std::uint32_t              rate_;
    std::vector<std::uint64_t> seen;
    std::atomic<int>           count { 0 };

private:
    d::Talk*                talk_ { nullptr };
    std::uint64_t           due_ { 0 }, number_ { 0 };
    std::mutex              mutex_;
    std::condition_variable changed_;
    bool                    rung_ { false };
};

std::expected<link::Provider, std::string> ours() {
    struct Serves {
        std::unique_ptr<codec::Backend> backend;
        std::jthread                    on;
    };
    auto ends = link::End::pair();
    auto has  = codec::hardware();
    if (!ends || !has) return std::unexpected(has ? ends.error() : has.error());
    auto serves = std::make_shared<Serves>(*std::move(has));
    serves->on = std::jthread{[&backend = *serves->backend, end = std::move(ends->second)] { codec::serve(end, backend); }};
    return link::Provider{std::move(ends->first), std::move(serves)};
}
std::shared_ptr<link::End> provided(d::Backend& backend, std::jthread& on) {
    auto ends = link::End::pair();
    on = std::jthread{[&backend, end = std::move(ends->second)] { d::serve(end, backend, std::span<const std::string>{}); }};
    return std::move(ends->first);
}

// A film of so many pictures upon the first display, as quickly as it takes them: when each was given to it, when the hundredth was, and how long
// drawing took of all.
struct Drew {
    std::vector<std::uint64_t> gave;
    std::uint64_t              begun { 0 }, draws { 0 };
};
Drew draws_a_film(const std::shared_ptr<client::Displays>& user, std::uint32_t count) {
    constexpr int kDrawn = 24;
    static const auto drawn = [] {
        std::vector<std::vector<std::byte>> all;
        for (int i = 0; i < kDrawn; ++i) codec::testing::draw(all.emplace_back(std::size_t{kWidth} * 4 * kHeight), std::size_t{kWidth} * 4, kWidth, kHeight, i * 2, Shows::film);
        return all;
    }();
    client::Pictures pictures{user, 1};
    Drew did{.gave = std::vector<std::uint64_t>(count + 1)};
    for (std::uint32_t n = 1; n <= count; ++n) {
        auto canvas = pictures.next(kWidth, kHeight);
        while (!canvas) {
            const auto said = user->wait(20s);
            if (!said) break;
            if (const auto* shown = std::get_if<d::Shown>(&*said)) pictures.shown(*shown);
            canvas = pictures.next(kWidth, kHeight);
        }
        if (!expect(canvas.has_value())) break;
        const auto starts = link::now();
        std::memcpy(canvas->bytes.data(), drawn[n % kDrawn].data(), drawn[0].size());
        marks(canvas->row(0), canvas->stride / 4, n);
        did.gave[n] = link::now(), did.draws += did.gave[n] - starts;
        if (n == 100) did.begun = did.gave[n];
        pictures.show({});
    }
    return did;
}

}  // namespace

UTest CodecHardware__AFilmOnAnotherComputer{"CodecHardware.AFilmOnAnotherComputer", tag{"codec"}, tag{"hardware"}, clause{"HAL-DISPLAY"}, [] {
    const auto* const asked = std::getenv("OPENHAL_TEST_MEASURE");
    if (!asked || !*asked) return skip("OPENHAL_TEST_MEASURE says how many pictures a second");
    if (const auto has = codec::hardware(); !has) return skip(has.error());
    const auto rate = static_cast<std::uint32_t>(std::atoi(asked));
    constexpr int kPictures = 600;
    for (const auto& [name, network] : {std::pair{"1 Gbit/s, 0.5 ms there and back", Network{.each_way = 250us, .bytes_a_second = 125'000'000}}, std::pair{"50 Mbit/s, 30 ms there and back", Network{.each_way = 15ms, .bytes_a_second = 6'250'000}},
                                         std::pair{"22 Mbit/s without a wire, which stands still four times a second", Network{.each_way = 2ms, .bytes_a_second = 2'800'000, .stands = 90ms, .every = 200ms}}}) {
        Notes there{rate};
        std::jthread provides;
        auto [way, other] = between<Way>(network);
        auto lent = lend_displays(other, {provided(there, provides), nullptr}, {.at = "study"}, ours);
        if (!expect(lent.has_value())) return;
        std::jthread lends{[&] { (*lent)->run(); }};
        auto near = displays(way, 10s, ours);
        if (!expect(near.has_value())) return;
        std::jthread serves;    // gone before what it serves is
        auto user = client::Displays::at({provided(**near, serves), nullptr}).value_or(nullptr);
        user->say(d::Take{1, 0});
        std::this_thread::sleep_for(1500ms);         // both cards are ready
        const auto [gave, begun, draws] = draws_a_film(user, kPictures);
        const auto drew = static_cast<double>(link::now() - begun) / 1e9;
        std::this_thread::sleep_for(500ms);
        std::vector<double> took;
        for (int n = 100; n <= kPictures; ++n) if (there.seen[static_cast<std::size_t>(n)] != 0) took.push_back(static_cast<double>(there.seen[static_cast<std::size_t>(n)] - gave[static_cast<std::size_t>(n)]) / 1e6);
        if (const auto* const say = std::getenv("OPENHAL_TEST_EACH"); say && *say) {
            for (const auto& t : took) std::print("{:.0f} ", t);
            std::println("");
        }
        std::ranges::sort(took);
        std::println("{}: the program drew {:.0f} a second, {} of {} were shown; {:.1f} ms after they were drawn (99 %: {:.1f})", name, (kPictures - 100) / drew, took.size(), kPictures - 99,
                     took.empty() ? 0 : took[took.size() / 2], took.empty() ? 0 : took[took.size() * 99 / 100]);
        std::println("  the first was seen after {:.0f} ms; drawing took {:.2f} ms each", there.seen[1] != 0 ? static_cast<double>(there.seen[1] - gave[1]) / 1e6 : -1, static_cast<double>(draws) / kPictures / 1e6);
        expect(took.size() > 300);
        user.reset();
        (*lent)->end();
    }
}};

namespace {
// A connection between two computers.
class Wire final : public Way {
public:
    explicit Wire(kal_conn at) : at_{at}, stream_{kal_stream_of({kal::kind::conn, at.h})} {}
    ~Wire() override { kal_close({kal::kind::conn, at_.h}); }
    bool send(std::span<const std::byte> bytes) override {
        while (!bytes.empty()) {
            const auto n = kal_stream_write(stream_, bytes.data(), bytes.size());
            if (n <= 0) return false;
            bytes = bytes.subspan(static_cast<std::size_t>(n));
        }
        return true;
    }
    std::size_t receive(std::span<std::byte> into) override { return static_cast<std::size_t>(std::max<kal_intptr>(kal_stream_read(stream_, into.data(), into.size()), 0)); }
    void shut() override { kal_conn_shutdown(at_, 3); }

private:
    kal_conn   at_;
    kal_stream stream_;
};
// `192.168.1.5:47812`, or a port alone: at every address of this computer.
std::optional<kal_endpoint> place_of(std::string_view text) {
    kal_endpoint out{};
    std::vector<unsigned> numbers;
    for (const auto* at = text.data(); at < text.data() + text.size(); ++at) {
        const auto [end, error] = std::from_chars(at, text.data() + text.size(), numbers.emplace_back());
        if (error != std::errc{}) return std::nullopt;
        at = end;
    }
    if (numbers.size() != 1 && numbers.size() != 5) return std::nullopt;
    out.addr_len = 4, out.port = static_cast<decltype(out.port)>(numbers.back());
    for (std::size_t i = 0; i + 1 < numbers.size(); ++i) out.addr[i] = static_cast<unsigned char>(numbers[i]);
    return out;
}
std::uint64_t by_the_clock() { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count()); }
}  // namespace

UTest CodecHardware__AFilmBetweenTwoComputers{"CodecHardware.AFilmBetweenTwoComputers", tag{"codec"}, tag{"hardware"}, clause{"HAL-DISPLAY"}, [] {
    const auto* const lends = std::getenv("OPENHAL_TEST_LENDS");
    const auto* const at    = std::getenv("OPENHAL_TEST_AT");
    const auto* const rate  = std::getenv("OPENHAL_TEST_MEASURE");
    if (!rate || (!lends && !at)) return skip("OPENHAL_TEST_LENDS and OPENHAL_TEST_AT say which two");
    const auto end = place_of(lends ? lends : at);
    if (!expect(end.has_value())) return;
    const kal_place place{.size = sizeof(kal_place), .dir = {}, .name = nullptr, .len = 0, .endpoint = &*end};
    kal_conn        wire{};
    // Of the clock a person's day goes by, what this program's is behind.
    const auto behind = by_the_clock() - link::now() / 1000;
    if (lends) {
        kal_listener listens{};
        if (!expect(kal_conn_listen(0, &place, &listens) == kal_ok && kal_conn_accept(listens, &wire) == kal_ok)) return;
        kal_close({kal::kind::listener, listens.h});
        Notes there{static_cast<std::uint32_t>(std::atoi(rate))};
        std::jthread provides;
        auto lent = lend_displays(std::make_shared<Wire>(wire), {provided(there, provides), nullptr}, {.at = "study"}, ours);
        if (!expect(lent.has_value())) return;
        const auto how = (*lent)->run();    // of a program that ends, `borrower`
        expect(how == Ended::borrower) << (*lent)->why();
        for (std::size_t n = 0; n < there.seen.size(); ++n) if (there.seen[n] != 0) std::println("SEEN {} {}", n, there.seen[n] / 1000 + behind);
        return;
    }
    if (!expect(kal_conn_open(0, &place, &wire) == kal_ok)) return;
    auto near = displays(std::make_shared<Wire>(wire), 10s, ours);
    if (!expect(near.has_value())) return;
    std::jthread serves;
    auto user = client::Displays::at({provided(**near, serves), nullptr}).value_or(nullptr);
    if (!expect(user != nullptr)) return;
    // It is taken once it is there, which a network tells of when it does.
    for (bool there = false; !there;) {
        const auto said = user->wait(10s);
        if (!expect(said.has_value())) return;
        there = std::holds_alternative<d::Display>(*said);
    }
    user->say(d::Take{1, 0});
    std::this_thread::sleep_for(1500ms);
    const auto did = draws_a_film(user, 1200);
    for (std::size_t n = 1; n < did.gave.size(); ++n) std::println("GAVE {} {}", n, did.gave[n] / 1000 + behind);
    std::this_thread::sleep_for(500ms);
}};
