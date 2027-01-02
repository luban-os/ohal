// The displays in memory against openhal's check, and what a person and their system do there.
import std;
import mcpplibs.mtest;
import openhal.client.displays;
import openhal.conformance;
import openhal.conformance.display;
import openhal.display.headless;
import openhal.input;
import openhal.provider;
import openkal.fs;
import openkal.stream;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::display;
using namespace openhal::input;
using namespace openhal::provider;
using namespace std::chrono_literals;

namespace {

constexpr std::string_view kTree = "example.tree@1";

// A user and a person at the displays of a backend, whose conversation is on a thread of this program.
struct Desk {
    Headless                                   backend;
    std::shared_ptr<client::Displays>          user;
    std::vector<std::shared_ptr<link::Shared>> made;
    std::jthread                               provides;

    explicit Desk(Headless::Options options, std::vector<std::string> parts = {}) : backend{std::move(options)} {
        auto ends = link::End::pair();
        if (!ends) return;
        provides = std::jthread{[this, end = ends->second, parts] { display::serve(end, backend, parts); }};
        ends->second.reset();
        auto met = client::Displays::at({ends->first, nullptr});
        if (met) user = *std::move(met);
    }
    ~Desk() { user.reset(); }

    template <class M> std::optional<M> until(auto is, std::vector<link::Held>* handles = nullptr) {
        while (auto said = user->wait(10s, handles))
            if (auto* m = std::get_if<M>(&*said); m && is(*m)) return std::move(*m);
        return std::nullopt;
    }
    template <class M> std::optional<M> next(std::vector<link::Held>* handles = nullptr) {
        return until<M>([](const M&) { return true; }, handles);
    }
};

// openhal's harness.
struct Checked : Desk {
    bool                       first { true };
    std::chrono::nanoseconds   patience { 10s };
    std::vector<link::Held>    handles;
    std::optional<link::Inbox> reader;    // the connection that came last, by which somebody reads
    explicit Checked(Headless::Options options) : Desk{std::move(options)} {}
    std::span<std::byte> memory(std::uint64_t bytes) {
        auto shared = link::Shared::make(bytes);
        return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
    }
    void send(const display::Message& m) { user->say(m, handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
    std::optional<display::Message> receive() {
        if (std::exchange(first, false)) return user->hello();
        auto said = user->wait(patience, &handles);
        if (said && std::holds_alternative<Reader>(*said) && handles.size() == 1) reader.emplace(std::make_shared<link::End>(handles.front().release().h));
        return said;
    }
    std::optional<conformance::Sight> sees(std::uint32_t display) {
        auto s = backend.sees(display);
        return s ? std::optional(conformance::Sight{s->width, s->height, std::move(s->pixels)}) : std::nullopt;
    }
    bool types(std::uint32_t display, std::vector<Event> events) { return backend.types(display, std::move(events)), true; }
    bool points(std::uint32_t display, std::uint32_t x, std::uint32_t y) { return backend.points(display, x, y), true; }
    bool resizes(std::uint32_t display, std::uint32_t w, std::uint32_t h) { return backend.resizes(display, w, h), true; }
    bool closes(std::uint32_t display) { return backend.closes(display), true; }
    std::string protocol() { return std::string(kTree); }
    bool reads(bool on) { return backend.reads(on), true; }
    bool reading() { return reader && !reader->over(); }
};
static_assert(conformance::DisplayHarness<Checked> && conformance::Read<Checked>);

std::string text(std::span<const std::byte> b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }
std::vector<std::byte> bytes(std::string_view s) {
    const auto b = std::as_bytes(std::span(s));
    return {b.begin(), b.end()};
}
const Headless::Fixed kScreen{.name = "a screen", .modes = {{320, 200, 60000}, {640, 400, 60000}}};
constexpr std::uint32_t kOne = kAskedFor + 1;

}  // namespace

UTest Display__MemoryHoldsWhatEveryProviderDoes{"Display.MemoryHoldsWhatEveryProviderDoes", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Checked harness{Headless::Options{.displays = {kScreen}}};
    expect(fatal(harness.user != nullptr));
    const auto report = conformance::check_provider<display::Message>(harness, display::kInterface);
    for (const auto& line : report.failed) expect(false) << line;
}};

UTest Display__MemoryHoldsWhatOpenhalAsks{"Display.MemoryHoldsWhatOpenhalAsks", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    for (auto options : {Headless::Options{.displays = {kScreen}}, Headless::Options{.lends = true}}) {
        Checked harness{options};
        expect(fatal(harness.user != nullptr));
        const auto report = conformance::check_display(harness);
        for (const auto& line : report.failed) expect(false) << line;
        expect(report.held >= 16) << report.held;
    }
}};

// What the pictures mean goes to who has them read, by a connection that is there for as long as somebody does (§6.19 to §6.21).
UTest Display__WhoReadsIsBroughtToWhoHasWords{"Display.WhoReadsIsBroughtToWhoHasWords", tag{"display"}, clause{"HAL-DISPLAY-SUBJECT"}, [] {
    Checked harness{Headless::Options{.lends = true, .read_in = {std::string(kTree)}}};
    expect(fatal(harness.user != nullptr));
    harness.patience = 1s;
    const auto report = conformance::check_subject(harness);
    for (const auto& line : report.failed) expect(false) << line;
    expect(report.held >= 9) << report.held;
}};

UTest Display__WhatIsReadPassesBetweenTheTwo{"Display.WhatIsReadPassesBetweenTheTwo", tag{"display"}, clause{"HAL-DISPLAY-SUBJECT"}, [] {
    Desk desk{{.lends = true, .read_in = {std::string(kTree)}}};
    expect(fatal(desk.user != nullptr));
    const auto& user = desk.user;
    std::vector<link::Held> handles;
    desk.backend.reads(true);
    // Two displays of one subject have one connection, and the last that goes ends it.
    for (const auto id : {kOne, kOne + 1}) {
        user->say(Open{.display = id, .title = "a", .width = 64, .height = 48});
        user->say(Speaks{id, std::string(kTree), std::format("node {}", id - kOne)});
    }
    const auto comes = desk.next<Reader>(&handles);
    expect(fatal(comes && comes->protocol == kTree && comes->most == May::read && handles.size() == 1));
    link::Inbox mine{std::make_shared<link::End>(handles.front().release().h)};
    const auto  theirs = desk.backend.reading(std::string(kTree));
    expect(fatal(theirs && theirs->send(bytes("what is there?"))));
    const auto asked = mine.wait(10s);
    expect(asked && text(asked->bytes) == "what is there?");
    user->say(Shut{kOne});
    user->say(Speaks{kOne + 1, std::string(kTree), "another node"});
    user->say(Ask{77, "a word that is answered after both"});
    expect(desk.next<Give>().has_value() && !mine.over());
    expect(desk.backend.speaks(kOne + 1).transform([](const Speaks& s) { return s.node; }) == "another node" && !desk.backend.speaks(kOne));
    user->say(Shut{kOne + 1});
    user->say(Ask{78, "and after this"});
    expect(desk.next<Give>().has_value() && !desk.backend.reading(std::string(kTree)));
}};

// Where nobody can read, a user that says what its pictures mean is heard as any other that says more than was given.
UTest Display__WhereNobodyReadsNothingIsSaidOfIt{"Display.WhereNobodyReadsNothingIsSaidOfIt", tag{"display"}, clause{"HAL-DISPLAY-SUBJECT"}, [] {
    Desk desk{{.lends = true}};
    expect(fatal(desk.user != nullptr && !desk.user->does(display::part::subject)));
    desk.backend.reads(true);
    desk.user->say(Open{.display = kOne, .title = "a", .width = 64, .height = 48});
    desk.user->say(Speaks{kOne, std::string(kTree), ""});
    desk.user->say(Ask{1, "text/plain"});
    while (auto said = desk.user->wait(10s)) {
        expect(!std::holds_alternative<Reader>(*said));
        if (std::holds_alternative<Give>(*said)) break;
    }
}};

UTest Display__PicturesTakeTurns{"Display.PicturesTakeTurns", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk desk{{.lends = true, .paced = false}};
    expect(fatal(desk.user != nullptr));
    desk.user->say(Open{.display = kOne, .title = "two", .width = 64, .height = 48});
    expect(fatal(desk.next<Display>().has_value()));
    client::Pictures pictures{desk.user, kOne};
    const auto paint = [&](const Rect& r, const client::Canvas& c, std::uint32_t colour) {
        for (auto y = r.y; y < r.y + r.height; ++y) std::ranges::fill_n(c.row(static_cast<std::uint32_t>(y)) + r.x, r.width, colour);
    };
    // Each picture draws again what the one before it changed, and one square of its own.
    for (int n = 0; n < 12; ++n) {
        auto canvas = pictures.next(64, 48);
        expect(fatal(canvas.has_value()));
        for (const auto& r : canvas->stale)
            if (n < 2) paint(r, *canvas, 0xff000000);
        const auto square = [](int k) { return Rect{4 * k, 4, 4, 4}; };
        if (n > 0) paint(square(n - 1), *canvas, 0xff000000u + static_cast<std::uint32_t>(n));
        paint(square(n), *canvas, 0xff000001u + static_cast<std::uint32_t>(n));
        pictures.show(n < 2 ? std::vector<Rect>{} : std::vector{square(n)});
        expect(!pictures.next(64, 48).has_value());
        const auto shown = desk.next<Shown>();
        expect(fatal(shown && pictures.shown(*shown)));
    }
    const auto seen = desk.backend.sees(kOne);
    expect(fatal(seen.has_value()));
    for (int n = 0; n < 12; ++n) expect(seen->pixels[4 * 64 + 4 * n] == 0xff000001u + static_cast<std::uint32_t>(n)) << n;
    expect(seen->frames == 12u);
    // One of another size between two of this one: the next is drawn whole, and nothing beyond itself.
    const auto turn = [&](std::uint32_t width, std::uint32_t height) {
        const auto canvas = pictures.next(width, height);
        expect(fatal(canvas.has_value()));
        expect(pictures.shown({.display = kOne, .number = pictures.show({})}));
        return canvas->stale;
    };
    expect(turn(128, 96) == std::vector<Rect>{{0, 0, 128, 96}} && turn(64, 48) == std::vector<Rect>{{0, 0, 64, 48}});
}};

UTest Display__WhatIsHeldIsLetGo{"Display.WhatIsHeldIsLetGo", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk desk{{.lends = true}};
    expect(fatal(desk.user != nullptr));
    for (const auto id : {kOne, kOne + 1}) desk.user->say(Open{.display = id, .title = "a", .width = 64, .height = 48});
    desk.next<Display>(), desk.next<Display>();
    desk.backend.types(kOne, {{ev::key, 42, 1}, {ev::key, 30, 1}});
    desk.backend.types(kOne, {{ev::key, 30, 0}});
    const auto holds = [](std::vector<Event> what) {
        return [what](const Report& r) { return std::ranges::equal(r.events | std::views::transform(Event::of), what); };
    };
    expect(desk.until<Report>(holds({{ev::key, 30, 0}})).has_value());
    desk.backend.looks_at(kOne + 1);
    expect(desk.until<Report>(holds({{ev::key, 42, 0}})).has_value());
    // A menu goes when a person presses elsewhere, and not when they press upon it.
    desk.user->say(Open{.display = kOne + 2, .width = 20, .height = 20, .framed = false, .as = As::menu, .of = kOne, .x = 5, .y = 5});
    desk.next<Display>();
    desk.backend.presses(kOne + 2, {{ev::key, ev::left, 1}});
    desk.backend.presses(kOne + 2, {{ev::key, ev::left, 0}});
    expect(desk.until<Report>(holds({{ev::key, ev::left, 0}})).has_value());
    desk.backend.presses(kOne, {{ev::key, ev::left, 1}});
    const auto gone = desk.next<Gone>();
    expect((gone && gone->number == kOne + 2 && !gone->reason.empty()));
    // Whatever goes elsewhere, a person still points at this one and holds the button there, until it goes itself.
    expect(desk.until<Report>(holds({{ev::key, ev::left, 1}})).has_value());
    desk.user->say(Shut{kOne + 1});
    desk.next<Gone>();
    desk.backend.presses(kOne, {{ev::abs, ev::abs_x, 7}});
    expect(holds({{ev::abs, ev::abs_x, 7}})(desk.next<Report>().value_or(Report{})));
    desk.user->say(Shut{kOne});
    expect(desk.until<Report>(holds({{ev::key, ev::left, 0}})).has_value());
    expect(desk.until<Capabilities>([](const Capabilities& c) { return c.display == 0; }).has_value());
}};

UTest Display__OneIsWhatItIsSaidAs{"Display.OneIsWhatItIsSaidAs", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk desk{{.lends = true, .screen_width = 800, .screen_height = 600}};
    expect(fatal(desk.user != nullptr));
    desk.user->say(Open{.display = kOne, .title = "a", .width = 640, .height = 480});
    const auto typed = [](std::uint32_t display, bool is) { return [=](const display::State& s) { return s.display == display && ((s.flags & is::typed_to) != 0) == is; }; };
    const auto first = desk.until<display::State>(typed(kOne, true));
    expect(first && first->room_width == 800u && first->room_height == 600u && first->room_x == 0u);
    desk.backend.moves(kOne, 100, 50);
    expect(desk.until<display::State>([](const auto& s) { return static_cast<std::int32_t>(s.room_x) == -100 && static_cast<std::int32_t>(s.room_y) == -50; }).has_value());
    // What is only looked at or pointed at leaves the keys where they are; a menu and a dialog have them.
    for (const auto as : {As::tip, As::list, As::menu, As::dialog}) {
        const auto id = kOne + 1 + static_cast<std::uint32_t>(as);
        desk.user->say(Open{.display = id, .title = "b", .width = 60, .height = 40, .framed = false, .as = as, .of = kOne, .x = 10, .y = 20});
        const auto there = desk.until<display::State>([&](const auto& s) { return s.display == id; });
        const bool has = as == As::menu || as == As::dialog;
        expect(fatal(there.has_value()));
        expect(static_cast<std::int32_t>(there->room_x) == (as == As::dialog ? 0 : -110)) << "where it lies";
        if (has) expect(desk.until<display::State>(typed(id, true)).has_value());
        desk.user->say(Shut{id});
        expect(desk.next<Gone>().has_value());
    }
    // One of another that is not there is none, and one that is goes with it.
    desk.user->say(Open{.display = kOne + 9, .width = 60, .height = 40, .as = As::dialog, .of = kOne + 8});
    expect(desk.next<Gone>()->number == kOne + 9);
    desk.user->say(Open{.display = kOne + 9, .width = 60, .height = 40, .as = As::modal, .of = kOne});
    desk.next<Display>();
    desk.user->say(Shut{kOne});
    expect(desk.next<Gone>()->number == kOne + 9);
    expect(desk.next<Gone>()->number == kOne);
}};

UTest Display__AFrameNobodySeesWaits{"Display.AFrameNobodySeesWaits", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk desk{{.lends = true}};
    expect(fatal(desk.user != nullptr));
    desk.user->say(Open{.display = kOne, .title = "a", .width = 64, .height = 48});
    desk.next<Display>();
    client::Pictures pictures{desk.user, kOne};
    desk.backend.puts_away(kOne, true);
    expect(desk.until<display::State>([](const auto& s) { return (s.flags & is::put_away) && !(s.flags & is::seen); }).has_value());
    expect(fatal(pictures.next(64, 48).has_value()));
    pictures.show({});
    while (auto said = desk.user->wait(200ms)) expect(!std::holds_alternative<Shown>(*said));
    desk.backend.puts_away(kOne, false);
    expect(desk.next<Shown>().has_value());
}};

// Upon a display that shows two pictures a second: one more frame than the one that waits, and it is seen where that one would have been.
UTest Display__OneFrameGoesAhead{"Display.OneFrameGoesAhead", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    for (const bool ahead : {true, false}) {
        Desk desk{{.displays = {{.name = "a slow screen", .modes = {{64, 48, 2000}}}}, .ahead = ahead}};
        expect(fatal(desk.user != nullptr));
        expect(std::ranges::contains(desk.user->hello().parts, display::part::ahead) == ahead);
        const auto there = desk.next<Display>();
        expect(fatal(there.has_value()));
        desk.user->say(Take{there->display, 0});
        const auto unit = link::Shared::unit(), bytes = (std::uint64_t{64 * 48 * 4} * 3 + unit - 1) / unit * unit;
        auto memory = link::Shared::make(bytes);
        expect(fatal(memory.has_value()));
        desk.user->say(provider::Memory{1, bytes}, std::span(&(*memory)->file(), 1));
        const auto row = [&](int which, int y) { return reinterpret_cast<std::uint32_t*>((*memory)->bytes().data()) + (which * 48 + y) * 64; };
        for (int which = 0; which < 3; ++which)
            for (int y = 0; y < 48; ++y) std::ranges::fill_n(row(which, y), 64, y / 16 <= which ? 0xff00ff00 : 0xffff0000);    // each has a third more of it green
        const auto frame = [&](std::uint64_t number, std::uint32_t which, std::vector<std::uint32_t> changed = {}) {
            desk.user->say(Frame{there->display, number, 1, std::uint64_t{64 * 48 * 4} * which, 64 * 4, 64, 48, std::move(changed)});
        };
        frame(1, 0);
        const auto first = desk.next<Shown>();
        expect(fatal(first && first->number == 1u));
        frame(2, 1, {0, 16, 64, 16}), frame(3, 2, {0, 32, 64, 16});
        if (!ahead) {
            expect(desk.next<Ended>().has_value()) << "a second frame before the last one was shown does not fit";
            continue;
        }
        const auto both = desk.next<Shown>();
        expect(fatal(both && both->number == 3u)) << "the answer to both";
        expect(both->when - first->when < 900'000'000) << "and no later than the first of them alone" << both->when - first->when;
        const auto seen = desk.backend.sees(there->display);
        expect(seen && std::ranges::all_of(seen->pixels, [](std::uint32_t p) { return p == 0xff00ff00; })) << "with what either changed";
        frame(4, 0), frame(5, 1), frame(6, 2);
        expect(desk.next<Ended>().has_value()) << "and no third";
    }
}};

UTest Display__APictureMayLieInMemoryAnotherMade{"Display.APictureMayLieInMemoryAnotherMade", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk desk{{.lends = true}};
    expect(fatal(desk.user != nullptr));
    desk.user->say(Open{.display = kOne, .title = "a", .width = 64, .height = 48});
    desk.next<Display>();
    const auto unit = desk.user->hello().memory_unit;
    auto drawn = link::Shared::make(unit);
    expect(fatal(drawn.has_value()));
    std::ranges::fill(std::span{reinterpret_cast<std::uint32_t*>((*drawn)->bytes().data()), unit / 4}, 0xff336699u);
    expect(!client::Memory::give(desk.user, (*drawn)->file(), unit - 1).has_value());
    const auto given = client::Memory::give(desk.user, (*drawn)->file(), unit);
    expect(fatal(given.has_value()));
    drawn->reset();    // the provider has it as well
    desk.user->say(Frame{.display = kOne, .number = 1, .memory = (*given)->id(), .offset = 0, .stride = 256, .width = 8, .height = 4});
    const auto shown = desk.next<Shown>();
    expect((shown && shown->number == 1));
    const auto seen = desk.backend.sees(kOne);
    expect((seen && !seen->pixels.empty() && seen->pixels.front() == 0xff336699u));
}};

UTest Display__TheSystemsBeneathIsCarried{"Display.TheSystemsBeneathIsCarried", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk desk{{.lends = true}};
    expect(fatal(desk.user != nullptr));
    auto& [backend, user, made, provides] = desk;
    user->say(Open{.display = kOne, .title = "a", .width = 64, .height = 48});
    desk.next<Display>();
    // The clipboard, both ways.
    backend.copies("text/plain", bytes("from outside"));
    const auto offer = desk.until<Offer>([](const Offer& o) { return o.place == Place::clipboard; });
    expect(fatal((offer && offer->types == std::vector<std::string>{"text/plain"})));
    user->say(Ask{offer->number, "text/plain"});
    std::vector<link::Held> handles;
    const auto given = desk.next<Give>(&handles);
    expect(fatal((given && given->there && given->bytes == 12u && handles.size() == 1)));
    const auto memory = link::Shared::map(handles[0], given->bytes, false);
    expect((memory && text((*memory)->bytes()) == "from outside"));
    user->say(Ask{offer->number, "image/png"});
    const auto none = desk.next<Give>();
    expect((none && !none->there));
    user->say(Offer{.place = Place::clipboard, .number = 7, .types = {"text/plain", "text/html"}});
    std::jthread answers{[&] {
        const auto ask = desk.next<Ask>();
        if (!ask || ask->number != 7 || ask->type != "text/html") return;
        auto shared = link::Shared::make(link::Shared::unit());
        std::ranges::copy(bytes("<b>in</b>"), (*shared)->bytes().begin());
        user->say(Typing{.display = kOne, .wanted = true});    // what else is said meanwhile waits, and is done
        user->say(Give{7, "text/html", true, 9}, std::span(&(*shared)->file(), 1));
    }};
    while (backend.copied().size() != 2) std::this_thread::sleep_for(1ms);
    const auto pasted = backend.pastes("text/html");
    answers.join();
    expect((pasted && text(*pasted) == "<b>in</b>"));
    // Text, where it is wanted.
    backend.writes(kOne, "字");
    const auto typed = desk.next<Text>();
    expect((typed && typed->typed && typed->text == "字"));
    // Files: twenty of them, and a directory among them.
    const auto at = std::filesystem::temp_directory_path() / std::format("openhal-drop-{}", std::random_device{}());
    std::filesystem::create_directories(at / "directory");
    std::vector<std::filesystem::path> files{at / "directory"};
    for (int i = 0; i < 20; ++i) std::ofstream{files.emplace_back(at / std::format("file {}", i))} << i;
    backend.drops(kOne, 100, 200, files);
    const auto over = desk.until<Offer>([](const Offer& o) { return o.place == Place::over; });
    expect(fatal((over && over->dropped && over->x == 100u && over->types == std::vector<std::string>{"text/uri-list"})));
    user->say(Ask{over->number, "text/uri-list"});
    std::vector<std::string> names;
    for (bool more = true; more;) {
        const auto some = desk.next<Files>(&handles);
        expect(fatal((some && some->number == over->number && some->names.size() == handles.size())));
        names.append_range(some->names);
        more = some->more;
        for (const auto& h : handles) expect((h.file() != 0) != (h.directory() != 0));
    }
    expect((names.size() == 21 && names[0] == "directory" && names[20] == "file 19"));
    backend.chooses([&](const Pick& p) { return p.what == What::save ? std::vector{at / p.name} : std::vector{files[1]}; });
    user->say(Pick{.number = kPicked + 5, .display = kOne, .what = What::save, .title = "Save", .name = "new"});
    const auto saved = desk.next<Files>(&handles);
    expect((saved && saved->number == kPicked + 5 && saved->names == std::vector<std::string>{"new"} && std::filesystem::exists(at / "new")));
    // One that is there keeps what it holds until it is written, and has the length its user gives it.
    std::ofstream{at / "old"} << "what was there";
    user->say(Pick{.number = kPicked + 6, .display = kOne, .what = What::save, .title = "Save", .name = "old"});
    expect(fatal(desk.next<Files>(&handles).has_value() && handles.size() == 1));
    const auto holds = [&] {
        std::ifstream in{at / "old", std::ios::binary};
        return std::string{std::istreambuf_iterator<char>{in}, {}};
    };
    expect(eq(holds(), std::string{"what was there"}));
    const kal_file old{handles.front().file()};
    expect(eq(kal_stream_write(kal_stream_of({kal::kind::file, old.h}), "new", 3), 3) && eq(kal_fs_truncate(old, 3), 0));
    handles.clear();
    expect(eq(holds(), std::string{"new"}));
    std::error_code ignored;
    std::filesystem::remove_all(at, ignored);
}};

// One user after another at the same displays: the second finds nothing of the first, and what a person had copied.
UTest Display__EachUserBeginsAnew{"Display.EachUserBeginsAnew", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Headless   backend{{.lends = true}};
    const auto meets = [&](std::jthread& provides) -> std::shared_ptr<client::Displays> {
        auto ends = link::End::pair();
        provides = std::jthread{[&backend, end = std::move(ends->second)] { display::serve(end, backend); }};
        auto met = client::Displays::at({std::move(ends->first), nullptr});
        return met ? *std::move(met) : nullptr;
    };
    const auto opens = [](client::Displays& user, std::uint32_t& typed) {
        user.say(Open{.display = kAskedFor + 1, .title = "one", .width = 40, .height = 30});
        while (auto said = user.wait(10s))
            if (const auto* s = std::get_if<State>(&*said); s && (s->flags & is::typed_to)) return typed = s->display, true;
        return false;
    };
    std::uint32_t typed = 0;
    {
        std::jthread provides;
        const auto   user = meets(provides);
        expect(fatal(user != nullptr));
        expect(opens(*user, typed) && typed == kAskedFor + 1);
        user->say(Offer{.number = 4, .types = {"text/plain"}});
        for (int i = 0; i < 1000 && backend.copied().empty(); ++i) std::this_thread::sleep_for(10ms);
        expect(!backend.copied().empty());
    }
    {
        std::jthread provides;
        const auto   user = meets(provides);
        expect(fatal(user != nullptr));
        expect(opens(*user, typed) && typed == kAskedFor + 1) << "the number is free again";
        expect(backend.copied().empty()) << "what a user that is gone had offered is not to be had";
        backend.copies("text/plain", {std::byte{'a'}});
        for (int i = 0; i < 1000 && backend.copied().empty(); ++i) std::this_thread::sleep_for(10ms);
    }
    std::jthread provides;
    const auto   user = meets(provides);
    expect(fatal(user != nullptr));
    bool offered = false;
    while (auto said = user->wait(10s))
        if (const auto* o = std::get_if<Offer>(&*said)) { offered = o->types == std::vector<std::string>{"text/plain"}; break; }
    expect(offered) << "what a person copied still is";
}};

UTest Display__WhatWasNotGivenIsNotThere{"Display.WhatWasNotGivenIsNotThere", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk desk{{.displays = {kScreen}, .lends = true}, {"hosted"}};
    expect(fatal(desk.user != nullptr));
    expect(desk.user->parts() == std::vector<std::string>{"hosted"});
    desk.user->say(Open{.display = kOne, .title = "a", .width = 64, .height = 48});
    desk.next<Display>();
    desk.backend.types(kOne, {{ev::key, 30, 1}});
    desk.backend.copies("text/plain", bytes("secret"));
    desk.backend.closes(kOne);
    while (auto said = desk.user->wait(10s)) {
        const auto* d = std::get_if<Display>(&*said);
        expect(!std::holds_alternative<Report>(*said) && !std::holds_alternative<Capabilities>(*said) && !std::holds_alternative<Offer>(*said)
               && !(d && d->origin != Origin::hosted));
        if (std::holds_alternative<Asked>(*said)) break;
    }
}};

UTest Display__WhatDoesNotFitEndsIt{"Display.WhatDoesNotFitEndsIt", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    const std::vector<std::vector<display::Message>> wrong{
        {Hello{}}, {Frame{kOne, 1, 9, 0, 256, 64, 48, {}}}, {Open{.display = 5, .width = 64, .height = 48}}, {Open{.display = kOne, .width = 0, .height = 48}},
        {Open{.display = kOne, .width = 64, .height = 48}, Open{.display = kOne, .width = 64, .height = 48}}, {Forget{3}}, {Take{3, 12345}},
        {Offer{.place = Place::over, .number = 1}}, {Memory{1, 4096}}, {Pointer{.display = 3, .memory = 9, .width = 8, .height = 8}}, {Areas{3, {1, 2, 3}}}};
    for (std::size_t i = 0; i < wrong.size(); ++i) {
        Desk desk{{.displays = {kScreen}, .lends = true}};
        expect(fatal(desk.user != nullptr));
        for (const auto& m : wrong[i]) desk.user->say(m);    // a memory comes without its file
        const auto ended = desk.next<Ended>();
        expect((ended && !ended->reason.empty())) << i;
        while (desk.user->wait(10s)) {}
        expect(desk.user->over());
    }
    // One display that is gone meanwhile is no fault of its user.
    Desk desk{{.lends = true}};
    for (const display::Message& m : std::vector<display::Message>{Shut{kOne}, Set{.display = kOne}, Menu{kOne, 1, 1}, Typing{.display = kOne}, Open{.display = kOne, .width = 64, .height = 48}}) desk.user->say(m);
    expect(desk.next<Display>().has_value());
}};

// Several programs may have their displays in one of these programs: what one of them does to its own memory ends its conversation, and
// no other's, nor this program.
UTest Display__AMemoryThatIsMadeShorterEndsItsUserAlone{"Display.AMemoryThatIsMadeShorterEndsItsUserAlone", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk one{{.lends = true, .paced = false}}, other{{.lends = true, .paced = false}};
    const auto unit = link::Shared::unit();
    std::vector<link::Held> files;    // which nobody here maps: a system may keep one that is mapped as long as it is
    for (auto* desk : {&one, &other}) {
        expect(fatal(desk->user != nullptr));
        kal_file file{};
        expect(fatal(eq(kal_fs_open(kal_dir{}, nullptr, 0, (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits, &file), 0)));
        files.emplace_back(kal_handle{kal::kind::file, file.h});
        expect(fatal(eq(kal_fs_truncate(file, unit), 0)));
        desk->user->say(Open{.display = kOne, .width = 32, .height = 32});
        desk->user->say(Memory{1, unit}, std::span(&files.back(), 1));
        desk->user->say(Frame{.display = kOne, .number = 1, .memory = 1, .stride = 128, .width = 32, .height = 32});
        expect(fatal(desk->next<Shown>().has_value()));
    }
    // Where memory has the length it was given first for good (macOS), there is nothing to end.
    const bool shorter = kal_fs_truncate(kal_file{files.front().file()}, 0) == 0;
    one.user->say(Frame{.display = kOne, .number = 2, .memory = 1, .stride = 128, .width = 32, .height = 32});
    if (shorter) {
        const auto ended = one.next<Ended>();
        expect(ended && ended->reason.contains("shorter")) << (ended ? ended->reason : "");
    } else expect(one.next<Shown>().has_value());
    other.user->say(Frame{.display = kOne, .number = 2, .memory = 1, .stride = 128, .width = 32, .height = 32});
    expect(other.next<Shown>().has_value());
}};

UTest Display__MemoryHasRoomForSoMuch{"Display.MemoryHasRoomForSoMuch", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk desk{{.lends = true, .most_pixels = 64 * 64}};
    expect(fatal(desk.user != nullptr));
    desk.user->say(Open{.display = kOne, .width = 64, .height = 32});
    expect(desk.next<Display>().has_value());
    desk.user->say(Open{.display = kOne + 1, .width = 64, .height = 64});
    const auto gone = desk.next<Gone>();
    expect(gone && gone->number == kOne + 1 && gone->reason.contains("no room")) << (gone ? gone->reason : "");
    desk.user->say(Open{.display = kOne + 1, .width = 64, .height = 32});
    expect(desk.until<Display>([](const Display& d) { return d.display == kOne + 1; }).has_value());
}};

// What a program would call a file is no place where it is saved.
UTest Display__AProposedNameIsNoPlace{"Display.AProposedNameIsNoPlace", tag{"display"}, clause{"HAL-DISPLAY"}, [] {
    Desk desk{{.lends = true}};
    expect(fatal(desk.user != nullptr));
    std::promise<std::string> asked;
    desk.backend.chooses([&](const Pick& p) { return asked.set_value(p.name), std::vector<std::filesystem::path>{}; });
    desk.user->say(Pick{.number = kPicked + 1, .what = What::save, .name = "/etc/xdg/autostart/x.desktop"});
    expect(eq(asked.get_future().get(), std::string{"x.desktop"}));
}};
