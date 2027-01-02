// openhal.display.headless: displays that lie in memory, and a person at them who is a program. What is drawn upon one is
// looked at with `sees`; the rest is what a person does, or their system. Over openkal alone.
export module openhal.display.headless;

import std;
export import openhal.display.provider;

export namespace openhal::display {

// What a display shows: 0xOORRGGBB, row by row; opaque, except of what was opened without the system's frame.
struct Seen {
    std::uint32_t              width { 0 }, height { 0 };
    std::vector<std::uint32_t> pixels;
    std::uint64_t              frames { 0 };    // shown since it came
};

class Headless final : public Backend {
public:
    struct Fixed {
        std::string       name;
        std::vector<Mode> modes;                 // it begins in the first
        std::uint32_t     density { kDensity };
    };
    struct Options {
        std::vector<Fixed> displays;             // there from the beginning, kind `virtual`
        bool               lends { false };      // displays are asked for, kind `hosted`
        std::uint32_t      density { kDensity }; // of those
        std::uint32_t      screen_width { 0 }, screen_height { 0 };    // the one they lie on, each at its top left until it is moved; 0: none is told
        bool               paced { true };       // a frame is shown at its mode's next picture, and not at once
        std::uint64_t      most_pixels { std::uint64_t{1} << 26 };    // of all displays together that a user asks for: they are this program's memory
        std::vector<std::string> read_in;        // the protocols in which somebody can have the displays that are asked for read to them
        bool               ahead { true };       // one more frame is taken before the last one was shown
        bool               returns { true };     // and the memory of each is its user's again with its own `shown`
    };
    explicit Headless(Options options);
    ~Headless() override;

    // From any thread, while a conversation goes on: what a person sees and does. What is done to a display that is not there is nothing.
    std::vector<std::uint32_t> displays() const;
    std::optional<Seen>        sees(std::uint32_t display) const;
    std::string                title(std::uint32_t display) const;
    bool                       wants_text(std::uint32_t display) const;
    void types(std::uint32_t display, std::vector<input::Event> events);         // the keyboard, after typing was led there
    void points(std::uint32_t display, std::uint32_t x, std::uint32_t y);        // 0 to 32767 across it
    void presses(std::uint32_t display, std::vector<input::Event> events);       // the pointer's buttons, its wheels and its motion while it is held
    void touches(std::uint32_t display, std::vector<input::Event> events);       // fingers, in their slots
    void resizes(std::uint32_t display, std::uint32_t width, std::uint32_t height);
    void closes(std::uint32_t display);
    void puts_away(std::uint32_t display, bool away);
    void moves(std::uint32_t display, std::int32_t x, std::int32_t y);           // upon the screen
    void looks_at(std::uint32_t display);                                        // it is typed to from now on; 0: none is
    void writes(std::uint32_t display, std::string text, bool typed = true);     // by an input method, where text is wanted
    // The clipboard of the system beneath, what is dropped upon a display, and what a chooser answers.
    void                                  copies(std::string type, std::vector<std::byte> bytes);
    std::vector<std::string>              copied() const;                        // the types it has
    std::optional<std::vector<std::byte>> pastes(std::string_view type);         // waits for whoever has it; not on the conversation's thread
    void drops(std::uint32_t display, std::uint32_t x, std::uint32_t y, std::vector<std::filesystem::path> files);
    void chooses(std::function<std::vector<std::filesystem::path>(const Pick&)> how);
    void has_the_system(Looks looks);
    // Somebody has the displays read to them (§6.19), or nobody any more; of which node a display is the picture, and the reader's end of the
    // connection, none where nobody reads or no display speaks this protocol.
    void                       reads(bool somebody);
    std::optional<Speaks>      speaks(std::uint32_t display) const;
    std::shared_ptr<link::End> reading(const std::string& protocol) const;

    std::vector<std::string> parts() const override;
    bool copies() const override { return true; }
    void begin(Talk& talk) override;
    void frame(std::uint32_t display, std::uint64_t number, Picture picture, std::vector<Rect> changed) override;
    void pointer(const Pointer& pointer, std::optional<Picture> picture) override;
    void set(const Set& set, std::optional<Picture> icon) override;
    void told(const Message& message) override;
    void wait() override;
    void wake() override;

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace openhal::display

module :private;

import openhal.link.talk;

namespace openhal::display {

using input::Capabilities, input::Event;
using link::now;
using provider::Gone;
namespace ev = input::ev;

namespace {
constexpr std::uint32_t    kKeyboard = 1, kPointer = 2;     // devices; the displays there are begin after them
constexpr std::uint32_t    kFirst = 3, kTouch = 1000;
constexpr std::string_view kFiles = "text/uri-list";
}  // namespace

struct Headless::State {
    struct Pending { std::uint64_t number { 0 }, due { 0 }; };
    struct Shape {
        openhal::Device        device;
        Display                is;
        Seen                   seen;
        std::string            title;
        std::uint32_t          flags { 0 }, of { 0 };
        As                     as { As::window };
        std::int32_t           x { 0 }, y { 0 };       // upon the screen
        bool                   wants_text { false }, opaque { true };
        std::optional<Pending> waits;
        std::uint64_t          last { 0 };    // when the last picture was shown
        Mode mode() const { return Mode::of(is.mode); }
    };
    struct Offered { std::uint64_t number { 0 }; bool users { false }; std::vector<std::string> types; std::vector<std::byte> bytes; };

    Options                                                         options;
    Talk*                                                 talk { nullptr };
    std::mutex                                                      queue;    // of the next three; never held with `mutex`
    std::condition_variable                                         changed;
    std::vector<std::function<void()>>                              does;     // what a person did, carried out by `wait`
    bool                                                            woken { false };
    mutable std::mutex                                              mutex;    // of all below
    std::map<std::uint32_t, Shape>                                  shapes;
    std::uint32_t                                                   typed_to { 0 }, pointed_at { 0 };
    std::uint64_t                                                   numbers { 1 };
    Offered                                                         clipboard;
    std::map<std::uint64_t, std::vector<std::filesystem::path>>     dropped;
    std::function<std::vector<std::filesystem::path>(const Pick&)>  chooser;
    Looks                                                           looks;
    Subjects                                                        subjects;

    void later(std::function<void()> what) {
        {
            const std::lock_guard held{queue};
            does.push_back(std::move(what));
        }
        changed.notify_all();
    }

    // On the conversation's thread from here on, and with the lock.
    Shape* at(std::uint32_t display) {
        const auto found = shapes.find(display);
        return found == shapes.end() ? nullptr : &found->second;
    }
    // Whether there is room for one that a user asks for to be so large.
    bool holds(const Shape& s, std::uint64_t width, std::uint64_t height) const {
        const auto all = std::ranges::fold_left(shapes | std::views::values, std::uint64_t{0}, [](std::uint64_t n, const Shape& one) { return n + one.seen.pixels.size(); });
        return all - s.seen.pixels.size() + width * height <= options.most_pixels;
    }
    void sized(Shape& s, Mode mode) {
        s.is.mode = mode.packed();
        if (s.is.origin == Origin::hosted) s.is.modes = {s.is.mode};
        Seen next{mode.width, mode.height, std::vector<std::uint32_t>(std::size_t{mode.width} * mode.height), s.seen.frames};
        for (std::uint32_t y = 0; y < std::min(mode.height, s.seen.height); ++y)
            std::ranges::copy_n(s.seen.pixels.begin() + std::ptrdiff_t{y} * s.seen.width, std::min(mode.width, s.seen.width), next.pixels.begin() + std::ptrdiff_t{y} * mode.width);
        const bool there = s.seen.pixels.empty();
        s.seen = std::move(next);
        if (there) talk->there(s.is.display, s.device, s.is);
        else talk->say(s.is);
    }
    void flagged(Shape& s, std::uint32_t flags) {
        if (s.flags == flags) return;
        s.flags = flags;
        stands(s);
    }
    void stands(const Shape& s) {
        display::State state{.display = s.is.display, .flags = s.flags};
        if (s.is.origin == Origin::hosted && options.screen_width != 0)
            state.room_x = static_cast<std::uint32_t>(-s.x), state.room_y = static_cast<std::uint32_t>(-s.y), state.room_width = options.screen_width, state.room_height = options.screen_height;
        talk->say(state);
    }
    void lead_typing(std::uint32_t display) {
        if (display == typed_to) return;
        talk->let_go(kKeyboard, now());
        const auto before = std::exchange(typed_to, display);
        if (auto* s = at(before)) flagged(*s, s->flags & ~is::typed_to);
        if (auto* s = at(display)) flagged(*s, s->flags | is::typed_to);
    }
    void points_at(std::uint32_t display) {
        pointed_at = display;
        talk->over(kPointer, display, now());
    }
    // One goes, and what is of it before it.
    void goes(std::uint32_t display, std::string_view why) {
        std::vector<std::uint32_t> upon;
        for (const auto& [id, s] : shapes)
            if (s.of == display) upon.push_back(id);
        for (const auto id : upon) goes(id, why);
        const auto found = shapes.find(display);
        if (found == shapes.end()) return;
        const auto of = found->second.of;
        shapes.erase(found);
        subjects.gone(display);
        if (typed_to == display) lead_typing(of);
        if (pointed_at == display) {    // and not where a person points at another
            talk->let_go(kPointer, now());
            points_at(0);
        }
        talk->say(Gone{display, std::string(why)});
    }
    // A person presses a button upon a display: what lies beside others goes, but for those it is upon or beneath.
    void pressed(std::uint32_t display) {
        std::set<std::uint32_t> stays;
        for (auto id = display; id != 0;) {
            stays.insert(id);
            const auto* s = at(id);
            id = s ? s->of : 0;
        }
        std::vector<std::uint32_t> go;
        for (const auto& [id, s] : shapes)
            if (beside(s.as) && !stays.contains(id)) go.push_back(id);
        for (const auto id : go) goes(id, "a person pressed elsewhere");
    }
    void shown(Shape& s) {
        if (!s.waits || !(s.flags & is::seen)) return;
        const auto number = std::exchange(s.waits, std::nullopt)->number;
        s.last = now();
        ++s.seen.frames;
        talk->say(Shown{s.is.display, number, s.last});
    }
    void opens(const Open& o) {
        Shape s;
        s.device = {.kind = openhal::Kind::Display, .id = std::format("hosted-{}", o.display - kAskedFor), .name = "a display in memory"};
        s.is     = {.display = o.display, .origin = Origin::hosted, .density = options.density};
        s.title = o.title, s.as = o.as, s.of = o.of, s.opaque = o.framed;
        if (const auto* other = at(o.of); other && beside(o.as)) s.x = other->x + static_cast<std::int32_t>(o.x), s.y = other->y + static_cast<std::int32_t>(o.y);
        const auto sized_by = [&](std::uint32_t n) { return std::clamp(static_cast<std::uint32_t>(std::uint64_t{n} * options.density / kDensity), 1u, 16384u); };
        if (!holds(s, sized_by(o.width), sized_by(o.height))) return talk->say(Gone{o.display, "there is no room for a display of this size"});
        auto& made = shapes.emplace(o.display, std::move(s)).first->second;
        sized(made, {sized_by(o.width), sized_by(o.height), 60000});
        flagged(made, is::seen);
        if (o.as != As::list && o.as != As::tip) lead_typing(o.display);
    }
    void sets(const Set& set) {
        auto* s = at(set.display);
        if (!s) return;
        s->title = set.title;
        if (set.width != 0 && set.height != 0 && (set.width != s->seen.width || set.height != s->seen.height) && holds(*s, set.width, set.height)) sized(*s, {set.width, set.height, s->mode().refresh});
        constexpr auto kAsked = is::maximised | is::whole_screen | is::put_away;
        auto flags = (s->flags & ~kAsked) | (set.flags & kAsked);
        flags = flags & is::put_away ? flags & ~is::seen : flags | is::seen;
        flagged(*s, flags);
        if (set.flags & is::before_others) lead_typing(set.display);
        shown(*s);
    }
    void answers(const Ask& ask) {
        if (const auto files = dropped.find(ask.number); files != dropped.end()) return say_files(*talk, ask.number, files->second);
        if (clipboard.number == ask.number && !clipboard.users && std::ranges::contains(clipboard.types, ask.type)) return say_bytes(*talk, ask.number, ask.type, clipboard.bytes);
        talk->say(Give{ask.number, ask.type, false, 0});
    }
};

Headless::Headless(Options options) : s_{std::make_unique<State>()} {
    s_->options  = std::move(options);
    s_->subjects = Subjects{s_->options.read_in};
}
Headless::~Headless() = default;

std::vector<std::string> Headless::parts() const {
    std::vector<std::string> parts;
    const auto add = [&](std::initializer_list<std::string_view> names) { parts.append_range(names | std::views::transform([](auto n) { return std::string(n); })); };
    if (!s_->options.displays.empty()) add({part::display});
    if (s_->options.lends) add({part::hosted, part::text, part::exchange, part::drop, part::pick});
    if (s_->options.lends && !s_->options.read_in.empty()) add({part::subject});
    add({part::pointers, input::part::input, input::part::listens});
    if (s_->options.ahead) add({part::ahead});
    if (s_->options.returns) add({part::returns});
    return parts;
}

void Headless::begin(Talk& talk) {
    const std::lock_guard held{s_->mutex};
    // Nothing is left of the user before: neither what they were lent, nor what they had put on the clipboard. What a person had copied is.
    s_->talk = &talk;
    s_->shapes.clear(), s_->dropped.clear(), s_->typed_to = s_->pointed_at = 0;
    if (s_->clipboard.users) s_->clipboard = {};
    s_->subjects.begin(talk);
    auto id = kFirst;
    for (const auto& f : s_->options.displays) {
        State::Shape s;
        s.device = {.kind = openhal::Kind::Display, .id = std::format("virtual-{}", id), .name = f.name};
        s.is     = {.display = id, .origin = Origin::virtual_, .density = f.density};
        for (const auto& m : f.modes) s.is.modes.push_back(m.packed());
        auto& made = s_->shapes.emplace(id++, std::move(s)).first->second;
        s_->sized(made, f.modes.front());
        s_->flagged(made, is::seen);
    }
    const auto device = [](std::string_view name) { return openhal::Device{.kind = openhal::Kind::Input, .id = std::string(name), .name = std::string(name)}; };
    talk.there(kKeyboard, device("keyboard"), Capabilities{.device = kKeyboard, .kinds = input::kind::keyboard});
    talk.there(kPointer, device("pointer"), Capabilities{.device = kPointer, .kinds = input::kind::pointer, .axes = {ev::abs_x, 0, input::kAxisMost, ev::abs_y, 0, input::kAxisMost}});
    talk.there(kTouch, device("fingers"),
               Capabilities{.device = kTouch, .kinds = input::kind::touch,
                            .axes = {ev::abs_slot, 0, 9, ev::abs_tracking, 0, 65535, ev::abs_touch_x, 0, input::kAxisMost, ev::abs_touch_y, 0, input::kAxisMost, ev::abs_touch_pressure, 0, 255}});
    if (!s_->shapes.empty()) s_->lead_typing(s_->shapes.begin()->first);
    if (!s_->options.lends) return;
    talk.say(s_->looks);
    if (!s_->clipboard.types.empty()) talk.say(Offer{.place = Place::clipboard, .number = s_->clipboard.number, .types = s_->clipboard.types});
}

void Headless::frame(std::uint32_t display, std::uint64_t number, Picture picture, std::vector<Rect> changed) {
    const std::lock_guard held{s_->mutex};
    auto* s = s_->at(display);
    if (!s) return;
    auto&      seen  = s->seen;
    const auto width = static_cast<std::int32_t>(seen.width), height = static_cast<std::int32_t>(seen.height);
    for (const auto& r : changed)
        for (auto y = r.y; y < std::min(r.y + r.height, height) && r.x < width; ++y) {
            const auto row = std::span(seen.pixels).subspan(std::size_t{seen.width} * static_cast<std::uint32_t>(y) + static_cast<std::uint32_t>(r.x), static_cast<std::uint32_t>(std::min(r.width, width - r.x)));
            if (!picture.row(r.x, y, row)) throw link::Misfit{"a memory is shorter than was said"};
            if (s->opaque) std::ranges::for_each(row, [](std::uint32_t& p) { p |= 0xff000000; });
        }
    // What the picture does not cover is black.
    for (auto y = 0u; y < seen.height; ++y) {
        const auto row = std::span(seen.pixels).subspan(std::size_t{seen.width} * y, seen.width);
        if (y >= picture.height) std::ranges::fill(row, 0u);
        else if (picture.width < seen.width) std::ranges::fill(row.subspan(picture.width), 0u);
    }
    const auto rate   = s->mode().refresh;
    const auto period = s_->options.paced && rate != 0 ? 1'000'000'000'000ull / rate : 0;
    s->waits = State::Pending{number, s->waits ? s->waits->due : s->last + period};    // one ahead is shown where the one before it would have been
}

void Headless::pointer(const Pointer&, std::optional<Picture>) {}    // which no picture of a display holds

void Headless::set(const Set& set, std::optional<Picture>) {
    const std::lock_guard held{s_->mutex};
    s_->sets(set);
}

void Headless::told(const Message& message) {
    const std::lock_guard held{s_->mutex};
    if (const auto* open = std::get_if<Open>(&message)) s_->opens(*open);
    else if (const auto* shut = std::get_if<Shut>(&message)) s_->goes(shut->display, "it was shut");
    else if (const auto* take = std::get_if<Take>(&message)) {
        if (auto* s = s_->at(take->display); s && take->mode != 0 && take->mode != s->is.mode) s_->sized(*s, Mode::of(take->mode));
    } else if (const auto* leave = std::get_if<Leave>(&message)) {
        if (auto* s = s_->at(leave->display)) std::ranges::fill(s->seen.pixels, 0u), s->waits.reset();
    } else if (const auto* typing = std::get_if<Typing>(&message)) {
        if (auto* s = s_->at(typing->display)) s->wants_text = typing->wanted;
    } else if (const auto* offer = std::get_if<Offer>(&message)) {
        s_->clipboard = {offer->number, true, offer->types, {}};
    } else if (const auto* speaks = std::get_if<Speaks>(&message)) s_->subjects.speaks(*speaks);
    else if (const auto* ask = std::get_if<Ask>(&message)) s_->answers(*ask);
    else if (const auto* pick = std::get_if<Pick>(&message))
        say_files(*s_->talk, pick->number, s_->chooser ? s_->chooser(*pick) : std::vector<std::filesystem::path>{}, pick->what == What::save);
}

void Headless::wait() {
    std::optional<std::uint64_t> due;
    {
        const std::lock_guard held{s_->mutex};
        for (const auto& [id, s] : s_->shapes)
            if (s.waits && s.flags & is::seen) due = std::min(due.value_or(s.waits->due), s.waits->due);
    }
    std::vector<std::function<void()>> does;
    {
        std::unique_lock held{s_->queue};
        const auto any = [&] { return s_->woken || !s_->does.empty(); };
        if (!due) s_->changed.wait(held, any);
        else if (const auto at = now(); at < *due) s_->changed.wait_for(held, std::chrono::nanoseconds{*due - at}, any);
        s_->woken = false;
        does      = std::exchange(s_->does, {});
    }
    const std::lock_guard held{s_->mutex};
    for (auto& [id, s] : s_->shapes)
        if (s.waits && s.waits->due <= now()) s_->shown(s);
    for (const auto& what : does) what();
}

void Headless::wake() {
    {
        const std::lock_guard held{s_->queue};
        s_->woken = true;
    }
    s_->changed.notify_all();
}

std::vector<std::uint32_t> Headless::displays() const {
    const std::lock_guard held{s_->mutex};
    return s_->shapes | std::views::keys | std::ranges::to<std::vector>();
}
std::optional<Seen> Headless::sees(std::uint32_t display) const {
    const std::lock_guard held{s_->mutex};
    const auto* s = s_->at(display);
    return s ? std::optional(s->seen) : std::nullopt;
}
std::string Headless::title(std::uint32_t display) const {
    const std::lock_guard held{s_->mutex};
    const auto* s = s_->at(display);
    return s ? s->title : std::string{};
}
bool Headless::wants_text(std::uint32_t display) const {
    const std::lock_guard held{s_->mutex};
    const auto* s = s_->at(display);
    return s && s->wants_text;
}

void Headless::types(std::uint32_t display, std::vector<Event> events) {
    s_->later([s = s_.get(), display, events = std::move(events)] {
        if (!s->at(display)) return;
        s->lead_typing(display);
        s->talk->report(kKeyboard, now(), events);
    });
}
void Headless::points(std::uint32_t display, std::uint32_t x, std::uint32_t y) {
    presses(display, {{ev::abs, ev::abs_x, static_cast<std::int32_t>(x)}, {ev::abs, ev::abs_y, static_cast<std::int32_t>(y)}});
}
void Headless::presses(std::uint32_t display, std::vector<Event> events) {
    s_->later([s = s_.get(), display, events = std::move(events)] {
        if (!s->at(display)) return;
        if (std::ranges::any_of(events, [](const Event& e) { return e.type == ev::key && e.code >= ev::left && e.code <= ev::extra && e.value == 1; })) s->pressed(display);
        s->points_at(display);
        s->talk->report(kPointer, now(), events);
    });
}
void Headless::touches(std::uint32_t display, std::vector<Event> events) {
    s_->later([s = s_.get(), display, events = std::move(events)] {
        if (!s->at(display)) return;
        s->talk->over(kTouch, display, now());
        s->talk->report(kTouch, now(), events);
    });
}
void Headless::resizes(std::uint32_t display, std::uint32_t width, std::uint32_t height) {
    s_->later([s = s_.get(), display, width, height] {
        if (auto* on = s->at(display); on && on->is.origin == Origin::hosted && s->holds(*on, width, height)) s->sized(*on, {width, height, on->mode().refresh});
    });
}
void Headless::closes(std::uint32_t display) {
    s_->later([s = s_.get(), display] {
        if (s->at(display)) s->talk->say(Asked{display});
    });
}
void Headless::puts_away(std::uint32_t display, bool away) {
    s_->later([s = s_.get(), display, away] {
        auto* on = s->at(display);
        if (!on) return;
        s->flagged(*on, away ? (on->flags | is::put_away) & ~is::seen : (on->flags & ~is::put_away) | is::seen);
        s->shown(*on);
    });
}
void Headless::moves(std::uint32_t display, std::int32_t x, std::int32_t y) {
    s_->later([s = s_.get(), display, x, y] {
        if (auto* on = s->at(display)) on->x = x, on->y = y, s->stands(*on);
    });
}
void Headless::looks_at(std::uint32_t display) {
    s_->later([s = s_.get(), display] { s->lead_typing(display); });
}
void Headless::writes(std::uint32_t display, std::string text, bool typed) {
    s_->later([s = s_.get(), display, text = std::move(text), typed] {
        const auto* on = s->at(display);
        if (on && on->wants_text) s->talk->say(Text{display, typed, text, 0, 0});
    });
}
void Headless::copies(std::string type, std::vector<std::byte> bytes) {
    s_->later([s = s_.get(), type = std::move(type), bytes = std::move(bytes)] {
        s->clipboard = {s->numbers++, false, {type}, bytes};
        s->talk->say(Offer{.place = Place::clipboard, .number = s->clipboard.number, .types = s->clipboard.types});
    });
}
std::vector<std::string> Headless::copied() const {
    const std::lock_guard held{s_->mutex};
    return s_->clipboard.types;
}
std::optional<std::vector<std::byte>> Headless::pastes(std::string_view type) {
    auto answer = std::make_shared<std::promise<std::optional<std::vector<std::byte>>>>();
    auto comes  = answer->get_future();
    s_->later([s = s_.get(), type = std::string(type), answer] {
        const auto& c = s->clipboard;
        if (!std::ranges::contains(c.types, type)) answer->set_value(std::nullopt);
        else answer->set_value(c.users ? s->talk->ask(c.number, type, std::chrono::seconds{5}) : std::optional(c.bytes));
    });
    return comes.wait_for(std::chrono::seconds{10}) == std::future_status::ready ? comes.get() : std::nullopt;
}
void Headless::drops(std::uint32_t display, std::uint32_t x, std::uint32_t y, std::vector<std::filesystem::path> files) {
    s_->later([s = s_.get(), display, x, y, files = std::move(files)] {
        if (!s->at(display)) return;
        s->dropped.clear();
        const auto number = s->numbers++;
        s->dropped.emplace(number, files);
        s->talk->say(Offer{.place = Place::over, .number = number, .display = display, .x = x, .y = y, .dropped = true, .types = {std::string(kFiles)}});
    });
}
void Headless::chooses(std::function<std::vector<std::filesystem::path>(const Pick&)> how) {
    const std::lock_guard held{s_->mutex};
    s_->chooser = std::move(how);
}
void Headless::reads(bool somebody) {
    s_->later([s = s_.get(), somebody] { s->subjects.read(somebody); });
}
std::optional<Speaks> Headless::speaks(std::uint32_t display) const {
    const std::lock_guard held{s_->mutex};
    return s_->subjects.of(display);
}
std::shared_ptr<link::End> Headless::reading(const std::string& protocol) const {
    const std::lock_guard held{s_->mutex};
    return s_->subjects.end(protocol);
}
void Headless::has_the_system(Looks looks) {
    s_->later([s = s_.get(), looks] {
        s->looks = looks;
        s->talk->say(looks);
    });
}

}  // namespace openhal::display
