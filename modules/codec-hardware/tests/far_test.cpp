// The whole way of a picture of 3840 by 2160 to a display of another computer, with the hardware of this one at both ends: a program draws,
// what it drew is encoded, goes over a network, is decoded and given to whoever shows it. OPENHAL_TEST_MEASURE says how many a second.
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

}  // namespace

UTest CodecHardware__AFilmOnAnotherComputer{"CodecHardware.AFilmOnAnotherComputer", tag{"codec"}, tag{"hardware"}, clause{"HAL-DISPLAY"}, [] {
    const auto* const asked = std::getenv("OPENHAL_TEST_MEASURE");
    if (!asked || !*asked) return skip("OPENHAL_TEST_MEASURE says how many pictures a second");
    if (const auto has = codec::hardware(); !has) return skip(has.error());
    const auto rate = static_cast<std::uint32_t>(std::atoi(asked));
    constexpr int kPictures = 600, kDrawn = 24;
    std::vector<std::vector<std::byte>> drawn;
    for (int i = 0; i < kDrawn; ++i) codec::testing::draw(drawn.emplace_back(std::size_t{kWidth} * 4 * kHeight), std::size_t{kWidth} * 4, kWidth, kHeight, i * 2, Shows::film);
    for (const auto& [name, network] : {std::pair{"1 Gbit/s, 0.5 ms there and back", Network{.each_way = 250us, .bytes_a_second = 125'000'000}}, std::pair{"50 Mbit/s, 30 ms there and back", Network{.each_way = 15ms, .bytes_a_second = 6'250'000}}}) {
        Notes there{rate};
        std::jthread provides, serves;
        auto [way, other] = between<Way>(network);
        auto lent = lend_displays(other, {provided(there, provides), nullptr}, {.at = "study"}, ours);
        if (!expect(lent.has_value())) return;
        std::jthread lends{[&] { (*lent)->run(); }};
        auto near = displays(way, 10s, ours);
        if (!expect(near.has_value())) return;
        auto user = client::Displays::at({provided(**near, serves), nullptr}).value_or(nullptr);
        user->say(d::Take{1, 0});
        client::Pictures pictures{user, 1};
        std::this_thread::sleep_for(1500ms);         // both cards are ready
        std::vector<std::uint64_t> gave(kPictures + 1);
        std::uint64_t begun = 0, draws = 0;
        for (std::uint32_t n = 1; n <= kPictures; ++n) {
            auto canvas = pictures.next(kWidth, kHeight);
            while (!canvas) {
                const auto said = user->wait(5s);
                if (!said) break;
                if (const auto* shown = std::get_if<d::Shown>(&*said)) pictures.shown(*shown);
                canvas = pictures.next(kWidth, kHeight);
            }
            if (!expect(canvas.has_value())) break;
            const auto starts = link::now();
            std::memcpy(canvas->bytes.data(), drawn[n % kDrawn].data(), drawn[0].size());
            marks(canvas->row(0), canvas->stride / 4, n);
            gave[n] = link::now(), draws += gave[n] - starts;
            if (n == 100) begun = gave[n];
            pictures.show({});
        }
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
        std::println("  drawing took {:.2f} ms each", static_cast<double>(draws) / kPictures / 1e6);
        expect(took.size() > 300);
        user.reset();
        (*lent)->end();
    }
}};
