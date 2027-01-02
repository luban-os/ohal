// The devices of another computer against openhal's checks, as those of this one are: over a stream in one program, which takes as long as a
// network would. And what is there alone: what is lent and what is not, that a stream that ends is a device unplugged, and that neither side
// believes the other.
import std;
import mcpplibs.mtest;
import openhal.audio.headless;
import openhal.client.displays;
import openhal.client.sound;
import openhal.codec.vp9;
import openhal.conformance;
import openhal.conformance.audio;
import openhal.conformance.display;
import openhal.display.headless;
import openhal.far.displays;
import openhal.far.lends;
import openhal.far.sounds;
import openhal.far.testing;
import openkal.fs;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::far;
using namespace openhal::far::testing;
using namespace std::chrono_literals;
namespace d = openhal::display;
namespace a = openhal::audio;
namespace ev = openhal::input::ev;
using input::Event, d::Rect;

namespace {

// A conversation on a thread of this program: the provider, and the end of its user.
template <class Backend> std::shared_ptr<link::End> provided(Backend& backend, std::jthread& on, auto serve) {
    auto ends = link::End::pair();
    if (!ends) return nullptr;
    on = std::jthread{[&backend, serve, end = std::move(ends->second)] { serve(end, backend, std::span<const std::string>{}); }};
    return std::move(ends->first);
}

// Video by a program, for either side.
std::expected<link::Provider, std::string> by_vp9() {
    struct Serves {
        std::unique_ptr<codec::Backend> backend { codec::by_program() };
        std::jthread                    on;
    };
    auto ends = link::End::pair();
    if (!ends) return std::unexpected(ends.error());
    auto serves = std::make_shared<Serves>();
    serves->on = std::jthread{[&backend = *serves->backend, end = std::move(ends->second)] { codec::serve(end, backend); }};
    return link::Provider{std::move(ends->first), std::move(serves)};
}

// Displays and a person at them over there, lent to a program here.
struct Study {
    d::Headless                       there;
    std::jthread                      provides;
    std::shared_ptr<Way>              way, other;
    std::unique_ptr<Lent>             lent;
    std::promise<far::Ended>          how;
    std::future<far::Ended>           ended { how.get_future() };
    std::jthread                      lends;
    std::unique_ptr<d::Backend>       near;
    std::jthread                      serves;
    std::string                       why;
    std::shared_ptr<client::Displays> user;
    std::vector<std::shared_ptr<link::Shared>> made;
    bool                              first { true };

    explicit Study(d::Headless::Options options, Lending lending = {.at = "study"}, Network network = kHere, Codecs codecs = {}) : there{std::move(options)} {
        std::tie(way, other) = between<Way>(network);
        auto lender = lend_displays(other, {provided(there, provides, &d::serve), nullptr}, std::move(lending), codecs);
        if (!lender) {
            why = lender.error();
            return;
        }
        lent  = *std::move(lender);
        lends = std::jthread{[this] { how.set_value(lent->run()); }};
        auto backend = displays(way, 10s, codecs);
        if (!backend) {
            why = backend.error();
            return;
        }
        near = *std::move(backend);
        if (auto met = client::Displays::at({provided(*near, serves, &d::serve), nullptr})) user = *std::move(met);
    }
    ~Study() {
        user.reset();
        if (lent) lent->end();
    }

    template <class M> std::optional<M> until(auto is, std::vector<link::Held>* handles = nullptr) {
        while (auto said = user->wait(10s, handles))
            if (auto* m = std::get_if<M>(&*said); m && is(*m)) return std::move(*m);
        return std::nullopt;
    }
    template <class M> std::optional<M> next(std::vector<link::Held>* handles = nullptr) { return until<M>([](const M&) { return true; }, handles); }

    // openhal's harness: the user is here, the person there.
    std::span<std::byte> memory(std::uint64_t bytes) {
        auto shared = link::Shared::make(bytes);
        return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
    }
    void send(const d::Message& m) { user->say(m, handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
    std::optional<d::Message> receive() {
        if (std::exchange(first, false)) return user->hello();
        return user->wait(10s);
    }
    // A picture is on its way when its program may draw the next: it is looked at once none has come for a while.
    std::optional<conformance::Sight> sees(std::uint32_t display) {
        using Clock = std::chrono::steady_clock;
        auto s = there.sees(display);
        for (auto still = Clock::now() + 150ms, end = Clock::now() + 5s; Clock::now() < std::min(still, end);) {
            std::this_thread::sleep_for(10ms);
            auto next = there.sees(display);
            if (next && (!s || next->frames != s->frames)) still = Clock::now() + 150ms;
            s = std::move(next);
        }
        return s ? std::optional(conformance::Sight{s->width, s->height, std::move(s->pixels)}) : std::nullopt;
    }
    bool types(std::uint32_t display, std::vector<Event> events) { return there.types(display, std::move(events)), true; }
    bool points(std::uint32_t display, std::uint32_t x, std::uint32_t y) { return there.points(display, x, y), true; }
    bool resizes(std::uint32_t, std::uint32_t, std::uint32_t) { return false; }
    bool closes(std::uint32_t) { return false; }
};
static_assert(conformance::DisplayHarness<Study>);

const d::Headless::Fixed kScreen{.name = "a screen", .modes = {{320, 200, 60000}, {640, 400, 60000}}};
const d::Headless::Options kFixed{.displays = {kScreen}}, kWindows{.lends = true, .screen_width = 800, .screen_height = 600, .paced = false};
const Lending kWindow{.at = "study", .window = "A screen for the lap", .width = 320, .height = 200};

void holds(const conformance::Report& report, int least) {
    for (const auto& line : report.failed) expect(false) << line;
    expect(report.held >= least) << report.held;
}
std::string text(std::span<const std::byte> b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }
std::vector<std::byte> bytes(std::string_view s) {
    const auto b = std::as_bytes(std::span(s));
    return {b.begin(), b.end()};
}
std::string held(link::Held file, std::size_t size) {
    std::string out(size, '\0');
    const auto shared = link::Shared::keep(std::move(file), size);
    return shared && (*shared)->read(0, std::as_writable_bytes(std::span(out))) ? out : "nothing that can be read";
}

}  // namespace

UTest Far__ADisplayOfAnotherComputerIsADisplay{"Far.ADisplayOfAnotherComputerIsADisplay", tag{"far"}, clause{"HAL-FAR"}, [] {
    for (const auto& network : {kHere, kAway}) {
        Study one{kFixed, {.at = "study"}, network};
        expect(fatal(one.user != nullptr)) << one.why;
        holds(conformance::check_display(one), 14);
        Study any{kFixed, {.at = "study"}, network};
        expect(fatal(any.user != nullptr)) << any.why;
        holds(conformance::check_provider<d::Message>(any, d::kInterface), 5);
    }
    Study study{kFixed};
    expect(fatal(study.user != nullptr));
    expect(!study.user->does("far") && study.user->does("display") && study.user->does("input"));
    const auto display = study.until<provider::There>([](const auto& t) { return t.device.kind == Kind::Display; });
    expect(fatal(display.has_value()));
    expect(eq(display->device.traits.at("at"), "study"));
    const auto is = study.next<d::Display>();
    expect((is && is->origin == d::Origin::remote && is->modes.size() == 2));
}};

// What a person types and points at there is told here as their own computer would tell it: every event, in its order, and in the same reports.
UTest Far__EveryKeyIsTheSame{"Far.EveryKeyIsTheSame", tag{"far"}, clause{"HAL-FAR"}, [] {
    for (const auto& network : {kHere, kAway}) {
        d::Headless                       own{kFixed};
        std::jthread                      provides;
        auto                              met = client::Displays::at({provided(own, provides, &d::serve), nullptr});
        Study                             study{kFixed, {.at = "study"}, network};
        expect(fatal(met.has_value() && study.user != nullptr));
        std::shared_ptr<client::Displays> here = *std::move(met);
        const auto display_of = [](client::Displays& user) {
            while (const auto m = user.wait(10s))
                if (const auto* is = std::get_if<d::Display>(&*m)) return is->display;
            return 0u;
        };
        const auto mine = display_of(*here), theirs = display_of(*study.user);
        here->say(d::Take{mine, 0}), study.user->say(d::Take{theirs, 0});
        std::mt19937 any{7};
        constexpr int kTimes = 3000;
        for (int i = 0; i < kTimes; ++i) {
            const auto code = static_cast<std::uint16_t>(any() % 200 + 1);
            const auto value = static_cast<std::int32_t>(any() % 2);
            const auto x = any() % 32768, y = any() % 32768;
            const auto wheel = static_cast<std::int32_t>(any() % 240) - 120;
            for (auto* of : {&own, &study.there}) {
                const auto display = of == &own ? mine : theirs;
                if (i % 3 == 0) of->types(display, {{ev::key, code, value}});
                else if (i % 3 == 1) of->points(display, x, y);
                else of->presses(display, {{ev::rel, ev::rel_wheel_hi, wheel}});
            }
        }
        for (auto* of : {&own, &study.there}) of->types(of == &own ? mine : theirs, {{ev::key, 59, 1}});    // the last
        const auto all = [&](client::Displays& user) {
            std::vector<std::pair<std::uint32_t, std::vector<std::uint64_t>>> out;
            std::uint64_t before = 0;
            while (const auto m = user.wait(10s)) {
                const auto* r = std::get_if<input::Report>(&*m);
                if (!r) continue;
                expect(r->when >= before);
                before = r->when;
                out.emplace_back(r->device, r->events);
                if (std::ranges::contains(r->events, Event{ev::key, 59, 1}.packed())) break;
            }
            return out;
        };
        const auto as_here = all(*here), as_there = all(*study.user);
        expect(as_here.size() >= kTimes / 2) << as_here.size();
        expect(as_here == as_there) << as_here.size() << "and" << as_there.size();
    }
}};

// What is drawn here is seen there, whether it is new, scrolled or a square of it; also with more than one picture under way.
UTest Far__APictureArrivesAsItWasDrawn{"Far.APictureArrivesAsItWasDrawn", tag{"far"}, clause{"HAL-FAR"}, [] {
    for (const auto& network : {kHere, kAway}) {
        Study study{kWindows, kWindow, network};
        expect(fatal(study.user != nullptr)) << study.why;
        const auto is = study.next<d::Display>();
        expect(fatal(is.has_value()));
        expect(is->display < d::kAskedFor && is->origin == d::Origin::remote && is->modes.size() == 1);
        study.user->say(d::Take{is->display, 0});
        const auto mode = d::Mode::of(is->mode);
        client::Pictures pictures{study.user, is->display};
        std::vector<std::uint32_t> drawn(std::size_t{mode.width} * mode.height, 0xff000000);
        std::mt19937 any{11};
        const auto shows = [&](std::vector<Rect> changed) {
            const auto canvas = pictures.next(mode.width, mode.height);
            expect(fatal(canvas.has_value()));
            for (std::uint32_t y = 0; y < mode.height; ++y) std::ranges::copy(std::span(drawn).subspan(std::size_t{y} * mode.width, mode.width), canvas->row(y));
            pictures.show(std::move(changed));
            while (const auto shown = study.next<d::Shown>())
                if (pictures.shown(*shown)) break;
        };
        for (int n = 0; n < 60; ++n) {
            if (n % 5 == 0) for (auto& p : drawn) p = 0xff000000 | (any() & 0xffffff);
            else if (n % 5 == 3) {    // it is scrolled by so many rows
                const auto by = std::size_t{mode.width} * 24;
                std::ranges::copy(std::span(drawn).subspan(by), drawn.begin());
                for (auto& p : std::span(drawn).last(by)) p = 0xff204060;
            } else {
                const Rect r{static_cast<std::int32_t>(any() % 200), static_cast<std::int32_t>(any() % 100), 40, 30};
                for (auto y = r.y; y < r.y + r.height; ++y) std::ranges::fill(std::span(drawn).subspan(static_cast<std::size_t>(y) * mode.width + static_cast<std::size_t>(r.x), 40), 0xff00ff00u + static_cast<std::uint32_t>(n));
                shows({r});
                continue;
            }
            shows({});
        }
        std::optional<d::Seen> seen;
        for (const auto until = std::chrono::steady_clock::now() + 10s; std::chrono::steady_clock::now() < until; std::this_thread::sleep_for(20ms)) {
            const auto there = study.there.displays();
            expect(fatal(there.size() == 1uz));
            if (seen = study.there.sees(there[0]); seen && seen->pixels == drawn) break;
        }
        expect(seen && seen->pixels == drawn);
    }
}};

// What changes as a whole again and again goes as video, and is exact once it rests; what lies beside it is exact at any time.
UTest Far__AFilmGoesAsVideo{"Far.AFilmGoesAsVideo", tag{"far"}, clause{"HAL-FAR"}, [] {
    for (const bool all : {false, true}) {
        Study study{kWindows, {.at = "study", .window = "A film", .width = 640, .height = 360}, {.each_way = 2ms, .bytes_a_second = 20'000'000}, by_vp9};
        expect(fatal(study.user != nullptr)) << study.why;
        const auto is = study.next<d::Display>();
        expect(fatal(is.has_value()));
        study.user->say(d::Take{is->display, 0});
        const auto mode = d::Mode::of(is->mode);
        client::Pictures pictures{study.user, is->display};
        std::vector<std::uint32_t> drawn(std::size_t{mode.width} * mode.height, 0xfff0f0f0);
        const Rect film = all ? Rect{0, 0, static_cast<std::int32_t>(mode.width), static_cast<std::int32_t>(mode.height)} : Rect{160, 80, 320, 240};
        const auto draws = [&](int n) {
            for (auto y = film.y; y < film.y + film.height; ++y)
                for (auto x = film.x; x < film.x + film.width; ++x) {
                    const auto light = static_cast<std::uint32_t>(60 + (((x + n * 3) >> 4) * 73 ^ ((y + n * 2) >> 4) * 151) % 130 + ((x * 31 + y * 17 + n * 7) & 15));
                    drawn[static_cast<std::size_t>(y) * mode.width + static_cast<std::size_t>(x)] = 0xff000000u | light << 16 | light << 8 | (255 - light);
                }
        };
        const auto shows = [&](std::vector<Rect> changed) {
            const auto canvas = pictures.next(mode.width, mode.height);
            expect(fatal(canvas.has_value()));
            for (std::uint32_t y = 0; y < mode.height; ++y) std::ranges::copy(std::span(drawn).subspan(std::size_t{y} * mode.width, mode.width), canvas->row(y));
            pictures.show(std::move(changed));
            while (const auto shown = study.next<d::Shown>())
                if (pictures.shown(*shown)) break;
        };
        shows({});
        std::this_thread::sleep_for(300ms);      // whoever codes is started
        const auto& way = static_cast<Side<Way>&>(*study.way);
        std::uint64_t later = 0;
        constexpr int kPictures = 60;
        for (int n = 0; n < kPictures; ++n) {
            if (n == 30) later = way.sent();
            draws(n);
            // Beside it somebody types.
            if (!all && n % 10 == 9) for (auto& p : std::span(drawn).subspan(std::size_t{20} * mode.width + static_cast<std::size_t>(n) * 2, 8)) p = 0xff101010;
            shows(all ? std::vector<Rect>{} : std::vector{film, Rect{0, 16, static_cast<std::int32_t>(mode.width), 8}});
        }
        const auto each = (way.sent() - later) / (kPictures - 30);
        const auto raw  = static_cast<std::uint64_t>(film.width) * static_cast<std::uint64_t>(film.height) * 4;
        expect(each < raw / 5) << each << "bytes a picture of" << raw;
        const auto there = study.there.displays();
        const auto apart = [&] {
            const auto seen = study.there.sees(there.at(0));
            if (!seen || seen->pixels.size() != drawn.size()) return 999;
            int most = 0;
            std::uint64_t sum = 0;
            for (std::size_t i = 0; i < drawn.size(); ++i) {
                const auto d = std::abs(static_cast<int>(seen->pixels[i] >> 8 & 255) - static_cast<int>(drawn[i] >> 8 & 255));
                most = std::max(most, d), sum += static_cast<std::uint64_t>(d);
            }
            return most == 0 ? 0 : static_cast<int>(1 + sum / drawn.size());
        };
        // The film's last picture is much like what was drawn, before it is exact.
        int left = 999;
        for (const auto until = std::chrono::steady_clock::now() + 2s; left >= 14 && std::chrono::steady_clock::now() < until; left = apart()) std::this_thread::sleep_for(1ms);
        expect(left < 14) << left;
        for (const auto until = std::chrono::steady_clock::now() + 5s; left != 0 && std::chrono::steady_clock::now() < until; left = apart()) std::this_thread::sleep_for(20ms);
        expect(left == 0) << "once it rests nothing is lost" << left;
        // And it goes on, and rests again.
        for (int n = 0; n < 20; ++n) draws(200 + n), shows(all ? std::vector<Rect>{} : std::vector{film});
        for (const auto until = std::chrono::steady_clock::now() + 5s; (left = apart()) != 0 && std::chrono::steady_clock::now() < until;) std::this_thread::sleep_for(20ms);
        expect(left == 0) << left;
    }
}};

// A large picture over a slow way holds nothing up: what its program changes meanwhile does not wait for all of it, and in the end it is as it was
// drawn. Where somebody here makes a film of it, it is there as a whole at once.
UTest Far__ALargePictureHoldsNothingUp{"Far.ALargePictureHoldsNothingUp", tag{"far"}, clause{"HAL-FAR"}, [] {
    for (const bool encodes : {false, true}) {
        Study study{kWindows, {.at = "study", .window = "A photograph", .width = 1920, .height = 1080}, {.each_way = 2ms, .bytes_a_second = 2'500'000}, encodes ? Codecs{by_vp9} : Codecs{}};
        expect(fatal(study.user != nullptr)) << study.why;
        const auto is = study.next<d::Display>();
        expect(fatal(is.has_value()));
        study.user->say(d::Take{is->display, 0});
        const auto mode = d::Mode::of(is->mode);
        client::Pictures pictures{study.user, is->display};
        std::vector<std::uint32_t> drawn(std::size_t{mode.width} * mode.height);
        std::mt19937 dice{7};
        for (std::uint32_t y = 0; y < mode.height; ++y)
            for (std::uint32_t x = 0; x < mode.width; ++x) drawn[y * mode.width + x] = 0xff000000u | (x * 200 / mode.width) << 16 | (y * 200 / mode.height) << 8 | (dice() & 31);
        const auto paints = [&] {
            auto canvas = pictures.next(mode.width, mode.height);
            while (!canvas) {
                const auto shown = study.next<d::Shown>();
                if (!expect(shown.has_value())) return;
                pictures.shown(*shown), canvas = pictures.next(mode.width, mode.height);
            }
            for (std::uint32_t y = 0; y < mode.height; ++y) std::ranges::copy(std::span(drawn).subspan(y * mode.width, mode.width), canvas->row(y));
            pictures.show({});
        };
        // How far what is seen there is off, a colour of a pixel; 255 while nothing of its size is seen.
        const auto off = [&] {
            const auto sees = study.there.sees(study.there.displays().front());
            if (!sees || sees->width != mode.width || sees->pixels.size() != drawn.size()) return 255.;
            double sum = 0, count = 0;
            for (std::size_t i = 0; i < drawn.size(); i += 251, ++count)
                for (const int by : {0, 8, 16}) sum += std::abs(static_cast<int>(sees->pixels[i] >> by & 255) - static_cast<int>(drawn[i] >> by & 255));
            return sum / count / 3;
        };
        const auto within = [&](std::chrono::milliseconds most, auto is_so) {
            const auto from = Clock::now();
            while (!is_so())
                if (Clock::now() - from > most) return -1.;
                else std::this_thread::sleep_for(5ms);
            return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
        };
        // How much had gone over the way by then, and not how long it took: that is this machine's.
        const auto& way  = static_cast<Side<Way>&>(*study.way);
        auto        from = [&, begun = std::uint64_t{0}]() mutable { const auto now = way.sent(); return now - std::exchange(begun, now); };
        if (encodes) std::this_thread::sleep_for(300ms);    // whoever encodes is there
        from();
        paints();
        const auto there = within(20s, [&] { return off() < (encodes ? 12 : 200); });
        const auto first = from();
        // A stripe is drawn at the foot, which is the last that is made exact.
        for (auto i = drawn.size() - std::size_t{mode.width} * 20; i < drawn.size(); ++i) drawn[i] = 0xffffffffu;
        paints();
        const auto stripe = within(20s, [&] { const auto sees = study.there.sees(study.there.displays().front()); return sees && sees->pixels.size() == drawn.size() && (sees->pixels.back() & 0xf0f0f0) == 0xf0f0f0; });
        const auto later = from();
        const auto exact = within(60s, [&] { return off() == 0; });
        const auto last  = from(), all = first + later + last;
        expect(there >= 0 && stripe >= 0 && exact >= 0);
        expect(first * 2 < all) << "something like it was seen only after " << first << " bytes of " << all;
        expect(later * 2 < all) << "what was drawn later waited for what was there before: " << later << " bytes of " << all;
        if (std::getenv("OPENHAL_TEST_MEASURE")) std::println("{}: there after {:.0f} ms, a change after {:.0f} ms, exact after {:.0f} ms more", encodes ? "as a film" : "part by part", there, stripe, exact), std::println("      {} bytes, {} and {} more", first, later, last);
    }
}};

// Where no hardware encodes, a program does where that is quicker than the way: over one of 14 Mbit/s a picture as it is lasts half a second.
UTest Far__OverASlowWayAProgramMakesTheFilm{"Far.OverASlowWayAProgramMakesTheFilm", tag{"far"}, clause{"HAL-FAR"}, [] {
    Study study{kWindows, {.at = "study", .window = "A film", .width = 1920, .height = 1080}, {.each_way = 2ms, .bytes_a_second = 1'750'000}, by_vp9};
    expect(fatal(study.user != nullptr)) << study.why;
    const auto is = study.next<d::Display>();
    expect(fatal(is.has_value()));
    study.user->say(d::Take{is->display, 0});
    const auto mode = d::Mode::of(is->mode);
    client::Pictures pictures{study.user, is->display};
    const auto& way = static_cast<Side<Way>&>(*study.way);
    std::vector<std::uint64_t> sent;
    for (int n = 0; n < 24; ++n) {
        const auto canvas = pictures.next(mode.width, mode.height);
        expect(fatal(canvas.has_value()));
        for (std::uint32_t y = 0; y < mode.height; ++y)
            for (std::uint32_t x = 0; x < mode.width; ++x) {
                const auto light = 60 + (((x + static_cast<std::uint32_t>(n) * 24) >> 4) * 73 ^ ((y + static_cast<std::uint32_t>(n) * 16) >> 4) * 151) % 130 + ((x / 4 * 31 + y / 4 * 17 + static_cast<std::uint32_t>(n) * 7) & 15);
                canvas->row(y)[x] = 0xff000000u | light << 16 | light << 8 | (255 - light);
            }
        pictures.show({});
        while (const auto shown = study.next<d::Shown>())
            if (pictures.shown(*shown)) break;
        sent.push_back(way.sent());
    }
    const auto each = (sent.back() - sent[sent.size() - 9]) / 8;
    expect(each < 200'000) << each << "bytes a picture, of which one as it is has a million";
}};

// A window here that is a display there is its person's: they close it, and it is unplugged there.
UTest Far__APersonTakesBackWhatIsLent{"Far.APersonTakesBackWhatIsLent", tag{"far"}, clause{"HAL-FAR"}, [] {
    Study study{kWindows, kWindow};
    expect(fatal(study.user != nullptr)) << study.why;
    const auto is = study.next<d::Display>();
    expect(fatal(is.has_value()));
    const auto there = study.there.displays();
    expect(fatal(there.size() == 1uz));
    expect(eq(study.there.title(there[0]), "A screen for the lap"));
    study.there.types(there[0], {{ev::key, 42, 1}, {ev::key, 30, 1}});
    expect(study.until<input::Report>([](const auto& r) { return std::ranges::contains(r.events, Event{ev::key, 30, 1}.packed()); }).has_value());
    study.there.closes(there[0]);
    // What was held is let go, everything is gone, and nothing more is done.
    std::set<std::uint64_t> up;
    std::set<std::uint32_t> gone;
    bool                    ended = false;
    while (const auto m = study.user->wait(10s)) {
        if (const auto* r = std::get_if<input::Report>(&*m)) up.insert_range(r->events);
        if (const auto* g = std::get_if<provider::Gone>(&*m)) gone.insert(g->number);
        if (const auto* e = std::get_if<provider::Ended>(&*m)) {
            ended = true;
            expect(e->reason.contains("closed there")) << e->reason;
            break;
        }
    }
    expect(ended && gone.contains(is->display) && gone.size() >= 3) << gone.size();
    expect(up.contains(Event{ev::key, 42, 0}.packed()) && up.contains(Event{ev::key, 30, 0}.packed()));
    expect(fatal(study.ended.wait_for(10s) == std::future_status::ready));
    expect(study.ended.get() == far::Ended::person);
}};

UTest Far__AStreamThatEndsIsADeviceUnplugged{"Far.AStreamThatEndsIsADeviceUnplugged", tag{"far"}, clause{"HAL-FAR"}, [] {
    Study study{kFixed};
    expect(fatal(study.user != nullptr));
    const auto is = study.next<d::Display>();
    expect(fatal(is.has_value()));
    study.there.types(is->display, {{ev::key, 29, 1}});
    expect(study.until<input::Report>([](const auto& r) { return std::ranges::contains(r.events, Event{ev::key, 29, 1}.packed()); }).has_value());
    study.way->shut();
    expect(study.until<input::Report>([](const auto& r) { return std::ranges::contains(r.events, Event{ev::key, 29, 0}.packed()); }).has_value());
    expect(study.until<provider::Gone>([&](const auto& g) { return g.number == is->display; }).has_value());
    expect(study.next<provider::Ended>().has_value());
    expect(fatal(study.ended.wait_for(10s) == std::future_status::ready));
    expect(study.ended.get() == far::Ended::borrower);
}};

// What is not lent is not there, and not told of.
UTest Far__WhatIsNotLentIsNotThere{"Far.WhatIsNotLentIsNotThere", tag{"far"}, clause{"HAL-FAR"}, [] {
    Study keys{kFixed, {.at = "study", .parts = {"input"}}};
    expect(fatal(keys.user != nullptr));
    expect(eq(keys.user->parts(), std::vector<std::string>{"input"}));
    for (int devices = 0; devices < 2;) {
        const auto t = keys.next<provider::There>();
        expect(fatal(t.has_value()));
        expect(t->device.kind == Kind::Input) << t->device.name;
        ++devices;
    }
    Study screen{kWindows, {.at = "study", .parts = {"display"}, .window = "a", .width = 64, .height = 64}};
    expect(fatal(screen.user != nullptr));
    const auto t = screen.next<provider::There>();
    expect((t && t->device.kind == Kind::Display));
    const auto there = screen.there.displays();
    screen.there.types(there.at(0), {{ev::key, 30, 1}});
    screen.there.copies("text/plain", bytes("private"));
    expect(screen.user->wait(300ms).transform([](const auto& m) { return !std::holds_alternative<input::Report>(m) && !std::holds_alternative<d::Offer>(m); }).value_or(true));
}};

// Gamepads alone are lent, or all but these: a keyboard and a gamepad are both input, and what each one is is said after it.
UTest Far__GamepadsAreAPartOfTheirOwn{"Far.GamepadsAreAPartOfTheirOwn", tag{"far"}, clause{"HAL-FAR"}, [] {
    for (const std::string part : {"gamepad", "input"}) {
        auto ends = link::End::pair();
        expect(fatal(ends.has_value()));
        const auto says = [&](const d::Message& m) { ends->second->send(d::encode(m), {}); };
        says(provider::Hello{.interfaces = {std::string(d::kInterface)}, .parts = {"input", "gamepad"}});
        const auto [way, other] = between<Way>();
        auto lent = lend_displays(other, {std::move(ends->first), nullptr}, {.at = "study", .parts = {part}});
        expect(fatal(lent.has_value())) << (lent ? "" : lent.error());
        std::jthread runs{[&] { (*lent)->run(); }};
        constexpr std::uint32_t kKeys = 7, kPad = 8;
        for (const auto& [n, kinds] : {std::pair{kKeys, input::kind::keyboard}, {kPad, input::kind::gamepad}}) {
            says(provider::There{n, {.kind = Kind::Input, .id = std::format("{}", n), .name = "one"}});
            says(input::Report{n, 1, {Event{ev::key, 1, 1}.packed()}});    // before it is known what it is
            says(input::Capabilities{.device = n, .kinds = kinds});
            says(input::Report{n, 2, {Event{ev::key, 2, 1}.packed()}});
        }
        says(provider::Gone{kKeys, "unplugged"}), says(provider::Gone{kPad, "unplugged"});
        const auto                 is = part == "gamepad" ? kPad : kKeys;
        stream::Reader             reader;
        std::vector<std::byte>     piece(1 << 16);
        std::vector<std::uint32_t> there, reports, gone;
        for (bool over = false; !over;) {
            const auto n = way->receive(piece);
            if (!n) break;
            reader.feed(std::span(piece).first(n));
            for (auto one = reader.next(); one && *one; one = reader.next()) {
                const auto m = d::decode((*one)->message);
                expect(fatal(m.has_value()));
                if (const auto* t = std::get_if<provider::There>(&*m)) there.push_back(t->number);
                if (const auto* r = std::get_if<input::Report>(&*m)) reports.push_back(r->device), expect(eq(r->when, 2u));
                if (const auto* g = std::get_if<provider::Gone>(&*m)) gone.push_back(g->number), over = true;
            }
        }
        (*lent)->end();
        expect(there == std::vector{is} && reports == std::vector{is} && gone == std::vector{is}) << part << there.size() << reports.size() << gone.size();
        way->shut();
    }
}};

// The reason of an end is heard, whoever was saying something just then (§3.14). Over a network that is no matter of course.
namespace {

// The other side said its last and closed: nothing can be sent any more, and what it said comes a moment later. Closed here before, it is lost.
struct Closing final : Way {
    std::mutex              mutex;
    std::condition_variable changed;
    bool                    failed { false }, shut_ { false };
    std::vector<std::byte>  last;
    bool send(std::span<const std::byte>) override {
        const std::lock_guard held{mutex};
        failed = true, changed.notify_all();
        return false;
    }
    std::size_t receive(std::span<std::byte> into) override {
        std::unique_lock held{mutex};
        changed.wait(held, [&] { return shut_ || failed; });
        if (changed.wait_for(held, 50ms, [&] { return shut_; }) || last.empty()) return 0;
        std::ranges::copy(last, into.begin());
        return std::exchange(last, {}).size();
    }
    void shut() override {
        const std::lock_guard held{mutex};
        shut_ = true, changed.notify_all();
    }
};

}  // namespace

UTest Far__TheLastWordIsHeard{"Far.TheLastWordIsHeard", tag{"far"}, clause{"HAL-FAR"}, [] {
    const auto last = wire::encode(provider::Common{provider::Ended{"it was taken back"}});
    const auto way  = std::make_shared<Closing>();
    way->last       = stream::pack({last, {}}).value();
    Line                   line{way, [] {}};
    std::optional<Carried> one;
    line.say(last);    // of anything: it does not go any more
    for (const auto until = std::chrono::steady_clock::now() + 5s; !one && !line.over() && std::chrono::steady_clock::now() < until; one = line.next()) std::this_thread::sleep_for(1ms);
    expect(one && one->message == last) << "what was said last was lost";
}};

// Whoever ends it waits until the other side has closed, which goes on talking meanwhile: closed with that unread, a stream ends at once.
UTest Far__WhoEndsItHearsTheOtherOut{"Far.WhoEndsItHearsTheOtherOut", tag{"far"}, clause{"HAL-FAR"}, [] {
    const auto last = wire::encode(provider::Common{provider::Ended{"it was taken back"}});
    auto [here, there] = between<Way>();
    Line       one{here, [] {}};
    std::atomic<bool> closed {false}, heard {false};
    std::jthread other{[&, there = there] {
        Line line{there, [] {}};
        for (int i = 0; i < 400 && !heard; ++i) {
            line.say(wire::encode(provider::Common{provider::Forget{1}}));
            std::this_thread::sleep_for(1ms);
            if (const auto said = line.next()) heard = said->message == last;
        }
        std::this_thread::sleep_for(100ms);
        closed = true;
        line.shut();
    }};
    one.say(last);
    const auto began = std::chrono::steady_clock::now();
    one.finish(5s);
    expect(heard && closed) << "it was closed before the other side had";
    expect(std::chrono::steady_clock::now() - began < 4s);
}};

// What is copied there is had here and the other way, and files that are dropped there come as files.
UTest Far__WhatIsCopiedGoesAlong{"Far.WhatIsCopiedGoesAlong", tag{"far"}, clause{"HAL-FAR"}, [] {
    Study study{kWindows, kWindow};
    expect(fatal(study.user != nullptr));
    const auto is = study.next<d::Display>();
    study.there.copies("text/plain", bytes("from the study"));
    const auto offer = study.until<d::Offer>([](const auto& o) { return !o.types.empty(); });
    expect(fatal(offer.has_value()));
    study.user->say(d::Ask{offer->number, "text/plain"});
    std::vector<link::Held> handles;
    const auto give = study.next<d::Give>(&handles);
    expect(fatal(give && give->there && handles.size() == 1));
    expect(eq(held(std::move(handles[0]), give->bytes), "from the study"));

    study.user->say(d::Offer{.number = 5, .types = {"text/plain", "text/html"}});
    auto pasted = std::async(std::launch::async, [&] {
        for (int i = 0; i < 200 && !std::ranges::contains(study.there.copied(), "text/html"); ++i) std::this_thread::sleep_for(10ms);
        return study.there.pastes("text/plain");
    });
    const auto ask = study.until<d::Ask>([](const auto& q) { return q.number == 5; });
    expect(fatal(ask.has_value()));
    auto memory = link::Shared::make(link::Shared::unit());
    std::ranges::copy(bytes("from the lap"), (*memory)->bytes().begin());
    study.user->say(d::Give{5, "text/plain", true, 12}, std::span(&(*memory)->file(), 1));
    expect(eq(text(pasted.get().value_or(std::vector<std::byte>{})), "from the lap"));

    const auto dir = std::filesystem::temp_directory_path() / std::format("far-{:08x}", std::random_device{}());
    std::filesystem::create_directories(dir);
    std::ofstream{dir / "one.txt"} << "what it holds";
    study.there.drops(study.there.displays().at(0), 10, 10, {dir / "one.txt", dir});
    const auto over = study.until<d::Offer>([](const auto& o) { return o.place == d::Place::over && std::ranges::contains(o.types, "text/uri-list"); });
    expect(fatal(over.has_value()));
    expect(eq(over->display, is->display));
    study.user->say(d::Ask{over->number, "text/uri-list"});
    const auto files = study.next<d::Files>(&handles);
    expect(fatal(files && files->names == std::vector<std::string>{"one.txt"})) << "a directory is not given";
    expect(eq(held(std::move(handles.at(0)), 13), "what it holds"));
    std::filesystem::remove_all(dir);
}};

// Whoever borrows is believed in nothing: what is no user's to say, or does not fit, ends it there, and the devices stay as they are.
UTest Far__NeitherSideIsBelieved{"Far.NeitherSideIsBelieved", tag{"far"}, clause{"HAL-FAR"}, [] {
    const auto small = [](d::Message m) { return Carried{d::encode(m), {}}; };
    // Also what a stream does not carry, as somebody would write it who does not care.
    const auto there = [](const Carried& c) {
        const auto measured = stream::content_of(c.message);
        auto       whole = c;
        whole.content.resize(static_cast<std::size_t>(measured.value_or(0)));
        if (auto packed = stream::pack(whole)) return *std::move(packed);
        wire::Writer out;
        out.put(static_cast<std::uint32_t>(c.message.size()));
        out.out.append_range(c.message);
        return std::move(out.out);
    };
    const std::vector<std::vector<std::byte>> wrong{
        there(small(d::Open{.width = 5, .height = 5})), there(small(d::Frame{.display = 3, .number = 1, .width = 64, .height = 64, .changed = {0, 0, 1, 1}})),
        there(small(d::Display{.display = 9})), there(small(provider::There{5})), there(small(provider::Memory{1, 4096})),
        there(small(d::Offer{.place = d::Place::over})), std::vector<std::byte>(64, std::byte{0xff}), std::vector<std::byte>(5000, std::byte{0})};
    for (const auto& said : wrong) {
        d::Headless  screen{kFixed};
        std::jthread provides;
        const auto [way, other] = between<Way>();
        auto lent = lend_displays(other, {provided(screen, provides, &d::serve), nullptr}, {.at = "study"});
        expect(fatal(lent.has_value()));
        auto how = std::async(std::launch::async, [&] { return (*lent)->run(); });
        std::this_thread::sleep_for(50ms);
        way->send(said);
        const bool over = how.wait_for(10s) == std::future_status::ready;
        expect(over) << &said - wrong.data();
        if (!over) (*lent)->end();
        expect(how.get() == far::Ended::wrong) << &said - wrong.data() << (*lent)->why();
    }
    // And a provider: whatever it says, whoever uses it here is told that it is over.
    for (const auto& said : {there(small(d::Take{1})), std::vector<std::byte>(64, std::byte{0xff})}) {
        const auto [way, other] = between<Way>();
        const provider::Hello hello{.interfaces = {std::string(d::kInterface)}, .parts = {"display", "far"}};
        other->send(*stream::pack({d::encode(hello), {}}));
        auto near = displays(way);
        expect(fatal(near.has_value()));
        std::jthread serves;
        auto user = client::Displays::at({provided(**near, serves, &d::serve), nullptr});
        expect(fatal(user.has_value()));
        other->send(said);
        bool ended = false;
        while (const auto m = (*user)->wait(10s))
            if (std::holds_alternative<provider::Ended>(*m)) { ended = true; break; }
        expect(ended);
    }
    // Files that nobody asked for are none.
    {
        const auto [way, other] = between<Way>();
        const provider::Hello hello{.interfaces = {std::string(d::kInterface)}, .parts = {"display", "pick", "far"}};
        other->send(*stream::pack({d::encode(hello), {}}));
        auto near = displays(way);
        expect(fatal(near.has_value()));
        std::jthread serves;
        auto user = client::Displays::at({provided(**near, serves, &d::serve), nullptr});
        expect(fatal(user.has_value()));
        const auto gives = [&](std::uint64_t n, std::string name) {
            auto content = bytes(name.empty() ? "" : "what it holds");
            other->send(*stream::pack({d::encode(d::File{n, name, content.size()}), content}));
        };
        gives(3, "unasked.txt"), gives(3, "");
        (*user)->say(d::Pick{.number = d::kPicked + 4, .display = 1, .what = d::What::files});
        std::this_thread::sleep_for(200ms);    // the question is there before its answer
        gives(4, "asked.txt"), gives(4, "");
        std::vector<link::Held> handles;
        while (const auto m = (*user)->wait(10s, &handles))
            if (const auto* f = std::get_if<d::Files>(&*m)) {
                expect(eq(f->number, 4u) && f->names == std::vector<std::string>{"asked.txt"} && handles.size() == 1);
                break;
            }
        other->shut();
    }
    // One that has nothing to lend says so, and one that is silent is not waited for longer than was said.
    {
        const auto [way, other] = between<Way>();
        d::Headless  screen{kFixed};
        std::jthread provides;
        auto borrows = std::async(std::launch::async, [&] { return displays(way); });
        expect(!lend_displays(other, {provided(screen, provides, &d::serve), nullptr}, kWindow));
        const auto none = borrows.get();
        expect(!none && none.error().contains("no window can be opened"));
        const auto [silent, nobody] = between<Way>();
        expect(displays(silent, 50ms).error().contains("says nothing"));
    }
}};

// What is there and was not offered is not had by asking for it, whatever its number.
UTest Far__WhatWasNotOfferedIsNotHad{"Far.WhatWasNotOfferedIsNotHad", tag{"far"}, clause{"HAL-FAR"}, [] {
    Study study{kWindows, {.at = "study", .parts = {"display", "drop"}, .window = "a", .width = 64, .height = 64}};
    expect(fatal(study.user != nullptr)) << study.why;
    study.there.copies("text/plain", bytes("private words"));
    std::this_thread::sleep_for(100ms);
    for (std::uint64_t n = 0; n < 6; ++n) {
        study.user->say(d::Ask{n, "text/plain"});
        const auto give = study.until<d::Give>([&](const d::Give& g) { return g.number == n; });
        expect(give && !give->there) << n;
    }
}};

// A film nobody there can decode is said to be lacking, each time; and what comes after it as pixels is seen.
UTest Far__AFilmNobodyDecodesHoldsNothingUp{"Far.AFilmNobodyDecodesHoldsNothingUp", tag{"far"}, clause{"HAL-FAR"}, [] {
    d::Headless  screen{kFixed};
    std::jthread provides;
    const auto [way, other] = between<Way>();
    auto lent = lend_displays(other, {provided(screen, provides, &d::serve), nullptr}, {.at = "study"}, by_vp9);
    expect(fatal(lent.has_value()));
    std::jthread runs{[&] { (*lent)->run(); }};
    std::atomic<std::uint32_t> id{0}, lacking{0};
    std::atomic<bool>          reads{false};
    std::jthread hears{[&, way = way] {
        stream::Reader         reader;
        std::vector<std::byte> piece(1 << 16);
        while (const auto n = way->receive(piece)) {
            reader.feed(std::span(piece).first(n));
            for (auto one = reader.next(); one && *one; one = reader.next())
                if (const auto m = d::decode((*one)->message)) {
                    if (const auto* x = std::get_if<d::Display>(&*m)) id = x->display;
                    if (std::holds_alternative<d::Decodes>(*m)) reads = true;
                    if (std::holds_alternative<d::Lacking>(*m)) ++lacking;
                }
        }
    }};
    const auto until = [](auto is) {
        for (int i = 0; i < 1000 && !is(); ++i) std::this_thread::sleep_for(10ms);
        return is();
    };
    expect(fatal(until([&] { return id != 0 && reads; })));
    const auto say = [&](const d::Message& m, std::vector<std::byte> content = {}) { way->send(*stream::pack({d::encode(m), std::move(content)})); };
    std::uint64_t number = 0;
    const auto frame = [&](std::uint32_t w, std::uint32_t h, std::uint8_t of) {
        say(d::Frame{.display = id, .number = ++number, .memory = 1, .stride = w * 4, .width = w, .height = h}, std::vector<std::byte>(std::size_t{w} * h * 4, std::byte{of}));
    };
    say(d::Take{id});
    // Wider than the program decodes; and bytes that are no picture of VP9, of a size it does.
    for (const auto& [w, h] : {std::pair{8194u, 16u}, {320u, 200u}}) {
        const auto was = lacking.load();
        for (int i = 0; i < 12; ++i) {
            say(d::Coded{.display = id, .sequence = 1, .form = "vp9", .whole = true, .width = w, .height = h, .bytes = 8}, std::vector<std::byte>(8, std::byte{1}));
            frame(w, h, 0x22);
        }
        expect(until([&] { return lacking >= was + 12; })) << lacking - was;
        frame(320, 200, 0x77);
        expect(until([&] { const auto s = screen.sees(id); return s && s->width == 320 && (std::uint32_t(s->pixels[0]) & 0xffffff) == 0x777777; })) << "the display stands still";
    }
    (*lent)->end();
    way->shut();
}};

namespace {

// Ears and a microphone over there.
struct Room {
    a::Headless                    there;
    std::jthread                   provides;
    std::shared_ptr<Way>           way, other;
    std::unique_ptr<Lent>          lent;
    std::jthread                   lends;
    std::unique_ptr<a::Backend>    near;
    std::jthread                   serves;
    std::shared_ptr<link::End>     end;
    std::optional<link::Inbox>     inbox;
    std::string                    why;
    std::vector<std::shared_ptr<link::Shared>> made;

    explicit Room(a::Headless::Options options, Network network = kHere, Lending lending = {.at = "study"}) : there{std::move(options)} {
        std::tie(way, other) = between<Way>(network);
        auto lender = lend_sound(other, {provided(there, provides, &a::serve), nullptr}, std::move(lending));
        if (!lender) {
            why = lender.error();
            return;
        }
        lent  = *std::move(lender);
        lends = std::jthread{[this] { lent->run(); }};
        auto backend = sounds(way);
        if (!backend) {
            why = backend.error();
            return;
        }
        near = *std::move(backend);
        end  = provided(*near, serves, &a::serve);
    }
    ~Room() {
        inbox.reset(), end.reset();
        if (serves.joinable()) serves.join();
        near.reset();
        if (lent) lent->end();
    }
    Room& listens() { return inbox.emplace(end), *this; }

    std::span<std::byte> memory(std::uint64_t bytes) {
        auto shared = link::Shared::make(bytes);
        return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
    }
    void send(const a::Message& m) { end->send(a::encode(m), provider::handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
    std::optional<a::Message> receive() {
        const auto received = inbox->wait(10s);
        if (!received) return std::nullopt;
        auto m = a::decode(received->bytes);
        return m ? std::optional(*std::move(m)) : std::nullopt;
    }
};
static_assert(conformance::AudioHarness<Room>);

std::vector<std::byte> counted(std::uint32_t frames, std::uint32_t from) {
    std::vector<std::int16_t> out;
    for (std::uint32_t i = 0; i < frames; ++i) out.insert(out.end(), {static_cast<std::int16_t>((from + i) % 30000 + 1), static_cast<std::int16_t>(-1)});
    const auto b = std::as_bytes(std::span(out));
    return {b.begin(), b.end()};
}
// Where the left channel does not go on by one, silence left out; and how many frames there were.
std::pair<int, std::size_t> breaks(std::span<const std::byte> sound) {
    int          n = 0;
    std::size_t  frames = 0;
    std::int16_t last = 0;
    for (std::size_t i = 0; i + 4 <= sound.size(); i += 4) {
        std::int16_t v;
        std::memcpy(&v, &sound[i], 2);
        if (v == 0) continue;
        if (last != 0 && v != last % 30000 + 1) ++n;
        last = v, ++frames;
    }
    return {n, frames};
}
// Pieces of silence between sound.
int gaps(std::span<const std::byte> sound) {
    int  n = 0;
    bool was = false, began = false;
    for (std::size_t i = 0; i + 4 <= sound.size(); i += 4) {
        std::int16_t v;
        std::memcpy(&v, &sound[i], 2);
        if (v == 0 && was && began) ++n;
        was = v != 0, began |= was;
    }
    return n;
}

// How often this computer let threads that were due wait for longer than sound is sent ahead to begin with: a shared one does, and then nothing that
// runs here keeps a beat. What is played passes through four that wait, one after the other, and so does this.
class Stands_still {
public:
    Stands_still() : looks_{[this](const std::stop_token& stop) {
        for (auto last = std::chrono::steady_clock::now(); !stop.stop_requested();) {
            for (int i = 0; i < 4; ++i) std::this_thread::sleep_for(5ms);
            const auto now = std::chrono::steady_clock::now();
            if (now - std::exchange(last, now) > 20ms + 25ms) ++times_;
        }
    }} {}
    int times() const { return times_; }

private:
    std::atomic<int> times_{0};
    std::jthread     looks_;
};

}  // namespace

UTest Far__SoundOfAnotherComputerIsSound{"Far.SoundOfAnotherComputerIsSound", tag{"far"}, clause{"HAL-FAR"}, [] {
    for (const auto& network : {kHere, kAway}) {
        Room one{{}, network};
        expect(fatal(one.near != nullptr)) << one.why;
        holds(conformance::check_audio(one.listens()), 20);
        Room plays{{}, network, {.at = "study", .parts = {"play"}}};
        expect(fatal(plays.near != nullptr)) << plays.why;
        holds(conformance::check_audio(plays.listens()), 20);
    }
}};

// What is played is heard there whole and in its order, and once it has begun nothing is missing in between.
UTest Far__WhatIsPlayedIsHeardThere{"Far.WhatIsPlayedIsHeardThere", tag{"far"}, clause{"HAL-FAR"}, [] {
    for (const auto& network : {kHere, kAway, Network{.each_way = 75ms, .bytes_a_second = 2'000'000}}) {
        Room room{{.keeps = 480000}, network};
        expect(fatal(room.near != nullptr)) << room.why;
        auto met = client::Sound::at({room.end, nullptr});
        expect(fatal(met.has_value()));
        auto stream = (*met)->stream({.format = {.rate = 48000, .channels = 2}, .frames = 4096});
        expect(fatal(stream.has_value()));
        constexpr std::uint32_t kAll = 48000 * 2;
        const Stands_still      still;
        std::uint32_t           put = (*stream)->put(counted(4096, 0));
        (*stream)->start();
        for (const auto until = std::chrono::steady_clock::now() + 20s; put < kAll && std::chrono::steady_clock::now() < until;) {
            if (!(*stream)->wait(256, 1s)) break;
            put += (*stream)->put(counted(std::min(1024u, kAll - put), put));
        }
        expect(eq(put, kAll));
        const auto delay = (*stream)->delay();
        expect((*stream)->drained(5s));
        std::this_thread::sleep_for(2 * network.each_way + 400ms);
        const auto [sound, format] = room.there.played();
        const auto [wrong, frames] = breaks(sound);
        expect(eq(wrong, 0) && eq(frames, std::size_t{kAll})) << frames;
        expect(gaps(sound) <= 1 + 2 * still.times()) << gaps(sound) << "pieces, and this computer stood still" << still.times() << "times; the end"
                                                     << "of a way of" << std::chrono::duration_cast<std::chrono::milliseconds>(network.each_way).count();
        // Of what waits are late here three times goes ahead as well, and no more than 50 ms of it is counted.
        expect(delay < 2 * network.each_way + 400ms + 3 * 50ms) << std::chrono::duration_cast<std::chrono::milliseconds>(delay).count() << "ms, and this computer stood still" << still.times() << "times";
    }
}};

// How long sound may lie at the other computer is said here, before it plays and while it does; and what the way takes is in the delay.
UTest Far__HowSoonItIsHeardIsSaidHere{"Far.HowSoonItIsHeardIsSaidHere", tag{"far"}, clause{"HAL-FAR"}, [] {
    Room room{{}, kHere};
    expect(fatal(room.near != nullptr)) << room.why;
    auto met = client::Sound::at({room.end, nullptr});
    expect(fatal(met.has_value()));
    auto stream = (*met)->stream({.format = {.rate = 48000, .channels = 2}, .frames = 65536, .latency = 400ms});
    expect(fatal(stream.has_value()));
    auto& s = **stream;
    s.put(counted(65536, 0)), s.start();
    const auto second = [&] {
        const auto woke = room.there.woke();
        for (std::uint32_t left = 48000; left != 0;) {
            const auto piece = std::min(left, 2000u);
            expect(fatal(s.wait(piece, 5s)));
            left -= s.put(counted(piece, 0));
        }
        return room.there.woke() - woke;
    };
    (void)second();
    const auto seldom = second();
    s.latency(0ns);
    (void)second();
    const auto often = second();
    std::println("      for a second of sound the other computer wakes {} times where 400 ms may lie there, and {} times where as little as can be", seldom, often);
    expect(seldom <= 15u && often >= 150u) << seldom << often;
    // What is recorded there comes here over a way of so long.
    Room away{{}, Network{.each_way = 75ms, .bytes_a_second = 2'000'000}};
    expect(fatal(away.near != nullptr)) << away.why;
    auto hears = client::Sound::at({away.end, nullptr});
    expect(fatal(hears.has_value()));
    auto in = (*hears)->stream({.direction = a::Direction::input, .format = {.rate = 48000, .channels = 2}, .frames = 16384});
    expect(fatal(in.has_value()));
    (*in)->start();
    std::vector<std::byte> taken(4 * 2048);
    for (int i = 0; i < 10; ++i) expect(fatal((*in)->wait(2048, 5s) && (*in)->take(taken) != 0));
    expect((*in)->delay() >= 75ms && (*in)->delay() < 400ms) << std::chrono::duration<double, std::milli>((*in)->delay()).count();
}};

UTest Far__WhatIsSaidThereIsRecordedHere{"Far.WhatIsSaidThereIsRecordedHere", tag{"far"}, clause{"HAL-FAR"}, [] {
    for (const auto& network : {kHere, kAway}) {
        std::uint32_t said = 0;
        Room room{{.records_what = [&](std::span<std::byte> into, const a::Format&) {
            const auto frames = static_cast<std::uint32_t>(into.size() / 4);
            std::ranges::copy(counted(frames, said), into.begin());
            said += frames;
        }}, network};
        expect(fatal(room.near != nullptr)) << room.why;
        auto met = client::Sound::at({room.end, nullptr});
        expect(fatal(met.has_value()));
        auto stream = (*met)->stream({.direction = a::Direction::input, .format = {.rate = 48000, .channels = 2}, .frames = 8192});
        expect(fatal(stream.has_value()));
        (*stream)->start();
        std::vector<std::byte> all;
        std::vector<std::byte> piece(4 * 1024);
        while (all.size() < 48000 * 4) {
            if (!(*stream)->wait(1024, 5s)) break;
            const auto n = (*stream)->take(piece);
            all.append_range(std::span(piece).first(n * 4));
        }
        const auto [wrong, frames] = breaks(all);
        expect(eq(wrong, 0) && frames >= 47000uz) << frames;
    }
}};
