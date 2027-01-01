// openhal.far.lends: this computer's displays, input devices and sound, lent to another over a stream (openhal §3.13 to §3.17). It stands where
// the devices are: a user of their provider as any, and a provider to whoever has the other end of the stream. That one is believed in nothing.
export module openhal.far.lends;

import std;
export import openhal.far.line;
export import openhal.link;

export namespace openhal::far {

struct Lending {
    std::string              at;                 // what this computer is called there
    std::vector<std::string> parts;              // what is lent, by its parts; none: all the provider has
    std::string              window;             // where a display is a window of this system: its title. It is opened here, and the one that is lent
    std::uint32_t            width { 1280 }, height { 800 };    // of that
    bool                     whole_screen { false };
};

// Why it is over.
enum class Ended {
    asked,        // `end`, here
    person,       // whoever is at the devices closed the window
    borrower,     // the other computer has no more use for them, or is not reached
    provider,     // who has the devices is gone
    wrong,        // the other computer said what is no user's to say
};

class Lent {
public:
    virtual ~Lent() = default;
    // Until it is over, on the thread that calls it.
    virtual Ended run() = 0;
    // From any thread: the devices are taken back.
    virtual void end() = 0;
    virtual const std::string& why() const = 0;
};

// The error says why there is nothing to be lent. It is told to the other side as well.
std::expected<std::unique_ptr<Lent>, std::string> lend_displays(std::shared_ptr<Way> way, link::Provider displays, Lending lending);
std::expected<std::unique_ptr<Lent>, std::string> lend_sound(std::shared_ptr<Way> way, link::Provider sound, Lending lending);

}  // namespace openhal::far

module :private;

import openhal.client.displays;
import openhal.client.sound;
import openhal.far.bell;
import openhal.far.picture;
import openhal.link.talk;
import openkal.fs;

namespace openhal::far {
namespace {

using link::Misfit, link::now;
using provider::Gone, provider::Hello, provider::There;
using Content = std::span<const std::byte>;
namespace d = openhal::display;
namespace a = openhal::audio;

// Whoever has nothing to lend says so where a hello would be.
std::unexpected<std::string> refused(Line& line, std::string why) {
    line.say(wire::encode(provider::Common{provider::Refused{{why}}}));
    line.finish(std::chrono::seconds{1});
    return std::unexpected(std::move(why));
}

// What both have: the stream, and how it ends.
class Lends : public Lent {
public:
    Lends(std::shared_ptr<Way> way, Lending lending) : lending_{std::move(lending)}, line_{std::make_unique<Line>(std::move(way), [this] { bell_.ring(); })} {}
    void end() override { asked_ = true, bell_.ring(); }
    const std::string& why() const override { return why_; }

protected:
    void over(Ended how, std::string why) {
        if (!over_) over_ = how, why_ = std::move(why);
    }
    bool lent(std::string_view part) const { return lending_.parts.empty() || std::ranges::contains(lending_.parts, part); }
    openhal::Device named(openhal::Device device) const {
        device.traits[std::string(provider::kAt)] = lending_.at;
        return device;
    }
    // What has come from there, until nothing is left; `take` is given each.
    void hears(const std::function<void(Carried&)>& take) {
        try {
            while (!over_)
                if (auto carried = line_->next()) take(*carried);
                else break;
        } catch (const Misfit& misfit) { over(Ended::wrong, misfit.reason); }
        if (!over_ && line_->over()) line_->why().empty() ? over(Ended::borrower, "the other computer is not reached any more") : over(Ended::wrong, line_->why());
    }
    Ended leaves() {
        if (*over_ != Ended::borrower) {
            line_->say(wire::encode(provider::Common{provider::Ended{why_}}));
            line_->finish(std::chrono::seconds{1});
        }
        return *over_;
    }

    Lending              lending_;
    Bell                 bell_;
    std::atomic<bool>    asked_ { false };
    std::optional<Ended> over_;
    std::string          why_;
    std::unique_ptr<Line> line_;
};

// ── displays and input ─────────────────────────────────────────────────────

constexpr std::uint32_t kWindow = d::kAskedFor + 1, kLent = 0x4000'0000;    // the window here, and the number it has there
constexpr std::size_t   kMostRects = 200;

// What a file holds, if it is one and no larger than a stream carries.
std::optional<std::vector<std::byte>> read(const link::Held& held, std::optional<std::uint64_t> bytes = {}) {
    kal_node_info info{};
    info.self_size = sizeof info;
    if (!held.file() || kal_fs_file_info(kal_file{held.file()}, kal::fs::field::size, &info) != kal_ok) return std::nullopt;
    const auto size = bytes.value_or(info.size);
    if (size > info.size || size > stream::kMostContent) return std::nullopt;
    std::vector<std::byte> out(static_cast<std::size_t>(size));
    for (std::size_t at = 0; at < out.size();) {
        const auto n = kal_fs_read_at(kal_file{held.file()}, out.data() + at, out.size() - at, at);
        if (n <= 0) return std::nullopt;
        at += static_cast<std::size_t>(n);
    }
    return out;
}

class Displays final : public Lends {
public:
    using Lends::Lends;

    std::expected<void, std::string> meets(link::Provider provider) {
        auto met = client::Displays::at(std::move(provider), [this] { bell_.ring(); });
        if (!met) return refused(*line_, met.error());
        user_ = *std::move(met);
        window_ = !lending_.window.empty();
        if (window_ && !user_->does(d::part::hosted)) return refused(*line_, "no window can be opened on this computer");
        auto hello = user_->hello();
        // Its windows are not lent: whoever borrows a display has that one, and no other.
        std::erase_if(hello.parts, [&](const std::string& p) { return p == d::part::hosted || p == provider::kFar || !lent(p); });
        if (window_ && lent(d::part::display)) hello.parts.emplace_back(d::part::display);
        hello.parts.emplace_back(provider::kFar);
        parts_ = hello.parts;
        line_->say(d::encode(hello));
        if (window_) {
            user_->say(d::Open{.display = kWindow, .title = lending_.window, .width = lending_.width, .height = lending_.height});
            if (lending_.whole_screen) user_->say(d::Set{.display = kWindow, .title = lending_.window, .flags = d::is::whole_screen});
        }
        return {};
    }

    Ended run() override {
        while (!over_) {
            bell_.wait();
            if (asked_) over(Ended::asked, "it was taken back");
            std::vector<link::Held> handles;
            while (!over_) {
                const auto message = user_->next(&handles);
                if (!message) break;
                std::visit([&](const auto& m) { on(m, handles); }, *message);
                handles.clear();
            }
            if (!over_ && user_->over()) over(Ended::provider, "whoever has the devices there is gone");
            hears([&](Carried& c) {
                const auto message = d::decode(c.message);
                if (!message) throw Misfit{message.error()};
                std::visit([&](const auto& m) { take(m, c.content); }, *message);
            });
        }
        all_.clear();
        return leaves();
    }

private:
    bool states(std::string_view part) const { return std::ranges::contains(parts_, part); }
    void say(const d::Message& message) { line_->say(d::encode(message)); }
    // The window is a display as any to whoever borrows it.
    std::uint32_t there(std::uint32_t display) const { return window_ && display == kWindow ? kLent : display; }
    std::uint32_t here(std::uint32_t display) const { return window_ && display == kLent ? kWindow : display; }

    struct One {
        std::optional<client::Pictures>  pictures;
        Picture                          picture;             // as it was last said there
        std::vector<d::Shifted>          shifts;              // said, and of the frame that comes
        std::vector<Rect>                changed;             // since what was shown last
        std::uint64_t                    newest { 0 }, shows { 0 };    // their numbers: the last frame, and the one that is shown now
        bool                             fresh { false };     // there is something to be shown
        std::shared_ptr<client::Memory>  cursor;
    };
    One* at(std::uint32_t display) {
        const auto found = all_.find(display);
        return found == all_.end() ? nullptr : &found->second;
    }

    // ── what is said here ───────────────────────────────────────────

    using Handles = std::vector<link::Held>;
    void on(const provider::Ended& e, Handles&) { over(Ended::provider, e.reason); }
    void on(const There& t, Handles&) {
        const bool display = t.device.kind == openhal::Kind::Display;
        if (!states(display ? d::part::display : input::part::input) && !(t.device.kind == openhal::Kind::Input && states(input::part::gamepad))) return void(hidden_.insert(t.number));
        auto device = named(t.device);
        if (window_ && display) device.name = lending_.window;
        say(There{there(t.number), std::move(device)});
    }
    void on(const Gone& g, Handles&) {
        if (window_ && g.number == kWindow) return over(Ended::person, "the window was closed there");
        all_.erase(g.number);
        if (hidden_.erase(g.number) == 0) say(g);
    }
    void on(const d::Display& is, Handles&) {
        if (hidden_.contains(is.display)) return;
        auto& one = all_[is.display];
        if (!one.pictures) one.pictures.emplace(user_, is.display);
        auto m = is;
        m.display = there(is.display), m.origin = d::Origin::remote;
        // A window has the size a person gave it, and no mode to choose.
        if (window_) m.modes = {m.mode};
        say(m);
        shows(one);
    }
    void on(const input::Capabilities& can, Handles&) {
        if (hidden_.contains(can.device)) return;
        auto m = can;
        m.display = there(can.display);
        say(m);
    }
    void on(const input::Report& r, Handles&) { if (!hidden_.contains(r.device)) say(r); }
    void on(const input::Layout& l, Handles&) { if (states(input::part::layout)) say(l); }
    void on(const d::Shown& s, Handles&) {
        auto* const one = at(s.display);
        if (!one || !one->pictures->shown(s)) return;
        if (const auto number = std::exchange(one->shows, 0)) say(d::Shown{there(s.display), number, s.when});
        shows(*one);
    }
    void on(const d::State& s, Handles&) {
        auto m = s;
        m.display = there(s.display);
        say(m);
    }
    void on(const d::Asked& q, Handles&) {
        if (window_ && q.display == kWindow) over(Ended::person, "the window was closed there");
    }
    void on(const d::Text& t, Handles&) {
        auto m = t;
        m.display = there(t.display);
        if (states(d::part::text)) say(m);
    }
    void on(const d::Offer& o, Handles&) {
        auto m = o;
        m.display = there(o.display);
        if (states(o.place == d::Place::clipboard ? d::part::exchange : d::part::drop)) say(m);
    }
    void on(const d::Ask& q, Handles&) { if (states(d::part::exchange)) say(q); }
    void on(const d::Looks& l, Handles&) { say(l); }
    void on(const d::Give& g, Handles& handles) {
        auto what = g.there && handles.size() == 1 ? read(handles[0], g.bytes) : std::nullopt;
        const bool there = what.has_value();
        const d::Give m{g.number, g.type, there, there ? what->size() : 0};
        line_->say(Carried{d::encode(m), there ? *std::move(what) : std::vector<std::byte>{}});
    }
    void on(const d::Files& f, Handles& handles) {
        for (const auto& [name, held] : std::views::zip(f.names, handles))
            if (auto what = read(held); what && !name.empty()) {
                const d::File file{f.number, name, what->size()};
                line_->say(Carried{d::encode(file), *std::move(what)});
            }
        if (!f.more) say(d::File{f.number, {}, 0});
    }
    template <class M> void on(const M&, Handles&) {}    // what is no provider's to say

    // ── what whoever borrows it says ───────────────────────────────

    void take(const provider::Ended& e, Content) { over(Ended::borrower, e.reason); }
    void take(const d::Take& t, Content) {
        if (!states(d::part::display)) return;
        auto* const one = at(here(t.display));
        if (!one) return;
        one->picture = {}, one->changed.clear(), one->shifts.clear();
        if (!window_) user_->say(t);
    }
    void take(const d::Leave& l, Content) {
        auto* const one = at(here(l.display));
        if (!one) return;
        one->picture = {}, one->fresh = false, one->shows = 0;
        if (!window_) one->pictures.emplace(user_, l.display), user_->say(l);
    }
    void take(const d::Shifted& s, Content) {
        auto* const one = at(here(s.display));
        if (!one) return;
        if (one->shifts.size() >= 16) throw Misfit{"more moved than a frame tells of"};
        one->shifts.push_back(s);
    }
    void take(const d::Frame& f, Content content) {
        if (!states(d::part::display)) return;
        auto* const one = at(here(f.display));
        if (!one) return;    // one that went meanwhile
        const auto shifts = std::exchange(one->shifts, {});
        if (f.width == 0 || f.height == 0 || f.width > 16384 || f.height > 16384) throw Misfit{"no picture is as large"};
        auto& p = one->picture;
        const Rect all_of{0, 0, static_cast<std::int32_t>(f.width), static_cast<std::int32_t>(f.height)};
        const bool whole = f.changed.empty();
        if (p.width != f.width || p.height != f.height) {
            if (!whole) throw Misfit{"the first frame of a size is not whole"};
            p.sized(f.width, f.height), one->changed.clear();
        }
        if (!whole)
            for (const auto& s : shifts) {
                const auto within = [&](std::uint32_t x, std::uint32_t y) { return std::uint64_t{x} + s.width <= f.width && std::uint64_t{y} + s.height <= f.height; };
                if (!within(s.from_x, s.from_y) || !within(s.x, s.y)) throw Misfit{"what moved does not lie within the picture"};
                const auto i = [](std::uint32_t v) { return static_cast<std::int32_t>(v); };
                shift(p, {{i(s.from_x), i(s.from_y), i(s.width), i(s.height)}, i(s.x), i(s.y)});
                one->changed.push_back({i(s.x), i(s.y), i(s.width), i(s.height)});
            }
        // That they lie within it is known: as many bytes would not have followed (`stream::content_of`).
        const auto changed = whole ? std::vector{all_of} : d::rects_of(f.changed);
        take_pixels(p, changed, content);
        one->changed.append_range(changed);
        if (whole || one->changed.size() > kMostRects) one->changed = {all_of};
        one->newest = f.number, one->fresh = true;
        shows(*one);
    }
    // The newest there is, where the last one was seen.
    void shows(One& one) {
        if (!one.fresh || !one.pictures || one.pictures->waits()) return;
        const auto canvas = one.pictures->next(one.picture.width, one.picture.height);
        if (!canvas) return;
        one.fresh = false, one.shows = one.newest;
        const auto copy = [&](const Rect& r) {
            for (auto y = r.y; y < r.y + r.height; ++y) std::ranges::copy(one.picture.row(r.x, y, r.width), canvas->row(static_cast<std::uint32_t>(y)) + r.x);
        };
        std::ranges::for_each(canvas->stale, copy);
        std::ranges::for_each(one.changed, copy);
        one.pictures->show(std::exchange(one.changed, {}));
    }

    std::shared_ptr<client::Memory> laid(Content content) {
        auto memory = content.empty() ? std::unexpected(std::string{}) : client::Memory::share(user_, content.size());
        if (!memory) return nullptr;
        std::ranges::copy(content, (*memory)->bytes().begin());
        return *std::move(memory);
    }
    void take(const d::Pointer& p, Content content) {
        auto* const one = at(here(p.display));
        if (!one || (!p.name.empty() && !states(d::part::pointers))) return;
        auto before = std::exchange(one->cursor, laid(content));
        auto m = p;
        m.display = here(p.display), m.memory = one->cursor ? one->cursor->id() : 0, m.offset = 0;
        if (p.memory && (p.width > 256 || p.height > 256 || p.hot_x >= p.width || p.hot_y >= p.height)) throw Misfit{"a pointer is no larger than 256, and points within itself"};
        user_->say(m);
    }
    void take(const d::Typing& t, Content) {
        if (states(d::part::text)) tells(t);
    }
    void take(const d::Hold& h, Content) { tells(h); }
    void take(const d::Point& p, Content) { tells(p); }
    template <class M> void tells(const M& m) {
        auto of = m;
        of.display = here(m.display);
        if (at(of.display)) user_->say(of);
    }
    void take(const input::Effect& e, Content) {
        if (!hidden_.contains(e.device)) user_->say(e);
    }
    void take(const d::Offer& o, Content) {
        if (o.place != d::Place::clipboard) throw Misfit{"a user offers for the clipboard alone"};
        if (states(d::part::exchange)) user_->say(o);
    }
    void take(const d::Ask& q, Content) {
        if (states(d::part::exchange) || states(d::part::drop)) user_->say(q);
    }
    // Somebody here has what was offered there. It lies in memory that goes with the message.
    void take(const d::Give& g, Content content) {
        if (!states(d::part::exchange)) return;
        const auto unit = link::Shared::unit();
        auto       memory = link::Shared::make((std::max<std::uint64_t>(content.size(), 1) + unit - 1) / unit * unit);
        const d::Give m{g.number, g.type, g.there && memory, memory ? content.size() : 0};
        if (memory) std::ranges::copy(content, (*memory)->bytes().begin());
        user_->say(m, m.there ? std::span(&(*memory)->file(), 1) : std::span<const link::Held>{});
    }
    void take(const d::Pick& p, Content) {
        if (!states(d::part::pick)) return;
        auto m = p;
        m.display = here(p.display);
        // What is saved here would be written there, which a stream does not carry.
        m.what == d::What::save || m.what == d::What::directory ? say(d::File{p.number, {}, 0}) : void(user_->say(m));
    }
    void take(const d::Set&, Content) {}
    void take(const d::Areas&, Content) {}
    void take(const d::Menu&, Content) {}
    template <class M> void take(const M&, Content) { throw Misfit{std::format("whoever borrows a display says no message {}", M::kNumber)}; }

    std::shared_ptr<client::Displays> user_;
    std::vector<std::string>          parts_;
    bool                              window_ { false };
    std::set<std::uint32_t>           hidden_;    // devices that are not lent
    std::map<std::uint32_t, One>      all_;
};

// ── sound ──────────────────────────────────────────────────────────────

constexpr std::uint64_t kTick = 5'000'000, kTells = 20'000'000, kLooks = 300'000'000;
constexpr std::size_t   kMostStreams = 16;

class Sound final : public Lends {
public:
    using Lends::Lends;

    std::expected<void, std::string> meets(link::Provider provider) {
        auto met = client::Sound::at(std::move(provider));
        if (!met) return refused(*line_, met.error());
        user_ = *std::move(met);
        auto hello = user_->hello();
        std::erase_if(hello.parts, [&](const std::string& p) { return p == provider::kFar || !lent(p); });
        hello.parts.emplace_back(provider::kFar);
        parts_ = hello.parts;
        say(hello);
        return {};
    }

    Ended run() override {
        while (!over_) {
            bell_.wait(now() + (std::ranges::any_of(streams_ | std::views::values, &One::runs) ? kTick : kLooks));
            if (asked_) over(Ended::asked, "it was taken back");
            if (!over_ && user_->over()) over(Ended::provider, "whoever has the sound there is gone");
            hears([&](Carried& c) {
                const auto message = a::decode(c.message);
                if (!message) throw Misfit{message.error()};
                std::visit([&](const auto& m) { take(m, c.content); }, *message);
            });
            if (over_) break;
            if (const auto at = now(); at >= looks_) looks_ = at + kLooks, looks();
            std::vector<std::uint32_t> ended;
            for (auto& [n, s] : streams_) {
                moves(n, s);
                if (const auto why = s.is->closed()) say(a::Closed{n, *why}), ended.push_back(n);
            }
            for (const auto n : ended) streams_.erase(n);
        }
        streams_.clear();
        return leaves();
    }

private:
    bool states(std::string_view part) const { return std::ranges::contains(parts_, part); }
    void say(const a::Message& message) { line_->say(a::encode(message)); }

    struct One {
        std::shared_ptr<client::Stream> is;
        std::uint32_t                   at { 0 };          // of an output: what has come; of an input: what was said
        std::uint32_t                   read { 0 };        // of an input: to where it was read there
        std::uint32_t                   lacked { 0 };      // of an input: what found no room
        std::uint64_t                   told { 0 };
        bool                            runs { false };
    };

    // The endpoints there are, against what was told.
    void looks() {
        auto ends = user_->endpoints();
        std::erase_if(ends, [&](const auto& e) { return !states(e.device.kind == openhal::Kind::AudioInput ? a::part::record : a::part::play); });
        std::erase_if(there_, [&](const auto& t) {
            const bool gone = std::ranges::none_of(ends, [&](const auto& e) { return e.is.device == t.first; });
            if (gone) say(Gone{t.first, "it was taken away"});
            return gone;
        });
        for (const auto& e : ends) {
            const auto was = there_.find(e.is.device);
            const std::tuple is{e.is.is_default, e.is.rate, e.is.channels};
            if (was != there_.end() && was->second == is) continue;
            if (was == there_.end()) say(There{e.is.device, named(e.device)});
            there_.insert_or_assign(e.is.device, is);
            say(e.is);
        }
    }

    void moves(std::uint32_t number, One& s) {
        const auto& wish = s.is->is();
        const auto  at = now();
        const bool  output = wish.direction == a::Direction::output;
        if (!output && s.runs) {
            std::vector<std::byte> frames(std::size_t{wish.frames} * wish.format.frame_bytes());
            const auto             n = s.is->take(frames);
            // More than there is room for there is left out, and counted.
            const auto room = wish.frames - std::min(s.at - s.read, wish.frames), goes = std::min(n, room);
            if (goes) {
                frames.resize(goes * wish.format.frame_bytes());
                const auto bytes = static_cast<std::uint32_t>(frames.size());
                line_->say(Carried{a::encode(a::Sound{number, s.at, bytes}), std::move(frames)});
            }
            s.at += n, s.lacked += n - goes;
        }
        if (at - s.told < kTells && (s.told != 0 || !s.runs)) return;
        if (s.told == 0 || s.runs) tells(number, s, at);
    }
    void tells(std::uint32_t number, One& s, std::uint64_t at) {
        const auto& wish = s.is->is();
        const auto  rate = std::uint64_t{wish.format.rate};
        const auto  delay = static_cast<std::uint64_t>(std::max<std::int64_t>(s.is->delay().count(), 0)) * rate / 1'000'000'000;
        s.told = at;
        // What lies in the ring here is not read yet, and what follows it is heard after it.
        if (wish.direction == a::Direction::output) {
            const auto waits = s.is->under_way();
            say(a::Heard{number, s.at - waits, s.is->lacked(), static_cast<std::uint32_t>(delay - std::min<std::uint64_t>(delay, waits))});
        } else say(a::Heard{number, s.at, s.is->lacked() + s.lacked, static_cast<std::uint32_t>(delay)});
    }

    void take(const provider::Ended& e, Content) { over(Ended::borrower, e.reason); }
    void take(const a::Open& o, Content) {
        if (streams_.contains(o.stream)) throw Misfit{std::format("a stream has the number {} already", o.stream)};
        const auto no = [&](std::string why) { say(a::Closed{o.stream, std::move(why)}); };
        const bool output = o.direction == a::Direction::output;
        if (!states(output ? a::part::play : a::part::record)) return no(output ? "playing was not given" : "recording was not given");
        if (!o.format.taken()) return no("no stream is of this rate, or of so many channels");
        if (!a::holds(o.frames) || o.frames < 64) return no("the room of a ring is a power of two, from 64 to 1048576");
        if (o.device != 0 && !there_.contains(o.device)) return no("the endpoint is not there");
        if (streams_.size() >= kMostStreams) return no("there are too many streams");
        auto stream = user_->stream({.direction = o.direction, .format = o.format, .frames = o.frames, .device = o.device});
        if (!stream) return no(stream.error());
        auto& s = streams_[o.stream] = One{.is = *std::move(stream)};
        tells(o.stream, s, now());    // whoever waits for it knows how long an answer takes
    }
    void take(const a::Sound& m, Content content) {
        auto* const s = at(m.stream);
        if (!s) return;
        const auto frame = s->is->is().format.frame_bytes();
        if (s->is->is().direction != a::Direction::output || content.size() % frame != 0 || m.position != s->at) throw Misfit{"this is no sound of that stream"};
        const auto n = static_cast<std::uint32_t>(content.size() / frame);
        if (s->is->put(content) != n) throw Misfit{"more sound came than there was room for"};
        s->at += n;
    }
    void take(const a::Heard& h, Content) {
        auto* const s = at(h.stream);
        if (s && s->is->is().direction == a::Direction::input && s->at - h.position <= s->at - s->read) s->read = h.position;
    }
    void take(const a::Start& m, Content) {
        if (auto* const s = at(m.stream); s && !std::exchange(s->runs, true)) s->is->start(), s->told = 0;
    }
    void take(const a::Stop& m, Content) {
        if (auto* const s = at(m.stream); s && std::exchange(s->runs, false)) s->is->stop(), tells(m.stream, *s, now());
    }
    void take(const a::Volume& m, Content) {
        if (auto* const s = at(m.stream)) s->is->volume(static_cast<float>(std::min(m.level, 65536u)) / 65536.f, m.muted);
    }
    void take(const a::Close& m, Content) { streams_.erase(m.stream); }
    template <class M> void take(const M&, Content) { throw Misfit{std::format("whoever borrows sound says no message {}", M::kNumber)}; }
    One* at(std::uint32_t stream) {
        const auto found = streams_.find(stream);
        return found == streams_.end() ? nullptr : &found->second;
    }

    std::shared_ptr<client::Sound>    user_;
    std::vector<std::string>          parts_;
    std::map<std::uint32_t, std::tuple<bool, std::uint32_t, std::uint32_t>> there_;    // the endpoints, as they were told
    std::map<std::uint32_t, One>      streams_;
    std::uint64_t                     looks_ { 0 };
};

template <class L> std::expected<std::unique_ptr<Lent>, std::string> lend(std::shared_ptr<Way> way, link::Provider provider, Lending lending) {
    auto made = std::make_unique<L>(std::move(way), std::move(lending));
    return made->meets(std::move(provider)).transform([&]() -> std::unique_ptr<Lent> { return std::move(made); });
}

}  // namespace

std::expected<std::unique_ptr<Lent>, std::string> lend_displays(std::shared_ptr<Way> way, link::Provider displays, Lending lending) { return lend<Displays>(std::move(way), std::move(displays), std::move(lending)); }
std::expected<std::unique_ptr<Lent>, std::string> lend_sound(std::shared_ptr<Way> way, link::Provider sound, Lending lending) { return lend<Sound>(std::move(way), std::move(sound), std::move(lending)); }

}  // namespace openhal::far
