// openhal.display.provider: a provider of displays and input (openhal §6), but for what shows the pictures and has a
// person's hands: that is a `Backend`, one for each way to have displays. What a user writes is checked here, for all of them.
export module openhal.display.provider;

import std;
export import openhal.display;
export import openhal.link;

export namespace openhal::display {

// It lies within its memory, which stays for as long as this does. Its pixels are what the user writes there, at any time.
struct Picture {
    std::shared_ptr<link::Shared> memory;
    std::uint64_t                 offset { 0 };
    std::uint32_t                 stride { 0 }, width { 0 }, height { 0 };
    std::uint64_t place(std::int32_t x, std::int32_t y) const { return offset + std::uint64_t{stride} * static_cast<std::uint32_t>(y) + std::uint64_t{4} * static_cast<std::uint32_t>(x); }
    // So many of a row's pixels, as they are now. False where the memory is not as long any more.
    bool row(std::int32_t x, std::int32_t y, std::span<std::uint32_t> into) const { return memory->read(place(x, y), std::as_writable_bytes(into)); }
    // Where they lie, for a backend that has them mapped (`Backend::copies`).
    const std::byte* at(std::int32_t x, std::int32_t y) const {
        return memory->bytes().data() + place(x, y);
    }
};

// What a backend says, and what it asks. On the thread the conversation is on.
class Talk {
public:
    virtual ~Talk() = default;
    // A message of a part that is not stated is said to nobody. The handles stay the caller's.
    virtual void say(const Message& message, std::span<const link::Held> handles = {}) = 0;
    // A display or an input device there is: what it is known by, and then what its class says of it.
    virtual void there(std::uint32_t number, openhal::Device device, const Message& how) = 0;
    // What a device of its gave at one time. Which keys and buttons are held is kept: `let_go` says each of them up.
    virtual void report(std::uint32_t device, std::uint64_t when, std::span<const input::Event> events) = 0;
    virtual void let_go(std::uint32_t device, std::uint64_t when) = 0;
    // What it points at is another display from now on, or none (0). A pointer says that it leaves one and comes to the other.
    virtual void over(std::uint32_t device, std::uint32_t display, std::uint64_t when) = 0;
    // What has come is carried out now: for a backend whose system keeps the thread, as while a person sizes a window.
    virtual void serve() = 0;
    // What the user's offer holds as this type, waited for so long; what else comes meanwhile is carried out afterwards.
    virtual std::optional<std::vector<std::byte>> ask(std::uint64_t number, std::string_view type, std::chrono::nanoseconds most) = 0;
};

// All of it is called on the thread the conversation is on, but for `wake`.
class Backend {
public:
    virtual ~Backend() = default;
    virtual std::vector<std::string> parts() const = 0;
    // Whether it copies pictures by `Picture::row`, and has none mapped: where one program has the displays of several users, none of
    // them may end it.
    virtual bool copies() const { return false; }
    // Says the displays and the devices there are. `talk` stays until this one is gone.
    virtual void begin(Talk& talk) = 0;
    // To be answered by `shown`, once, and before that no other comes for the display; but one where the part `ahead` is stated, which takes the
    // place of the one that waits and is the answer to both. What changed is since the one before it, whether that was shown or not; it is within
    // the picture, and is all of it where the picture has another size.
    virtual void frame(std::uint32_t display, std::uint64_t number, Picture picture, std::vector<Rect> changed) = 0;
    virtual void pointer(const Pointer& pointer, std::optional<Picture> picture) = 0;
    virtual void set(const Set& set, std::optional<Picture> icon) = 0;
    // The rest a user says, of a display that is there and with numbers that are within reason. What of a person's hands is heard is kept here, and
    // nothing of another kind is said; a backend opens no gamepad before `Listens` has named them, which is said also for a user that cannot.
    virtual void told(const Message& message) = 0;
    // Waits until something has happened, which it says, or `wake` was called, now or before.
    virtual void wait() = 0;
    virtual void wake() = 0;    // from any thread
};

// What the displays mean to a person who has the system read them (§6.19 to §6.21), for a backend whose system can: which display speaks what, and a
// connection for each protocol while somebody reads. What passes there is the backend's. On the thread the conversation is on.
class Subjects {
public:
    // The protocols the backend has words for, and the most that who reads may have done.
    explicit Subjects(std::vector<std::string> protocols = {}, May most = May::read) : protocols_{std::move(protocols)}, most_{most} {}
    void begin(Talk& talk) { talk_ = &talk, speak_.clear(), settle(); }
    void speaks(const Speaks& what);
    void gone(std::uint32_t display);
    // Whether somebody reads, as the system says it.
    void read(bool somebody);
    std::optional<Speaks> of(std::uint32_t display) const;
    // The backend's end of a protocol's connection; none while nobody reads or no display speaks it. Whoever keeps one lets it go as it ends.
    std::shared_ptr<link::End> end(const std::string& protocol) const;

private:
    void settle();
    Talk*                                             talk_ { nullptr };
    std::vector<std::string>                          protocols_;
    May                                               most_;
    bool                                              read_ { false };
    std::map<std::uint32_t, Speaks>                   speak_;
    std::map<std::string, std::shared_ptr<link::End>> ends_;
};

// The conversation with one user, until either side ends it. `parts`: those of the backend's that were given; none: all.
void serve(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> parts = {});
// In the place of a hello.
void refuse(link::End& end, std::vector<std::string> reasons);

// Files as a message carries them: opened to be read (`writes`: to be written, and made where there is none; one that is there keeps what it holds
// until its user writes), in messages of a few; one that cannot be is left out.
void say_files(Talk& talk, std::uint64_t number, std::span<const std::filesystem::path> files, bool writes = false);
// Bytes as a message carries them: a file with no name; nothing where there are none.
void say_bytes(Talk& talk, std::uint64_t number, std::string_view type, std::optional<std::span<const std::byte>> bytes);

}  // namespace openhal::display

module :private;

import openhal.link.talk;
import openkal.fs;

namespace openhal::display {

using provider::Ended, provider::Forget, provider::Gone, provider::Hello, provider::Memory, provider::Refused, provider::There;
using input::Capabilities, input::Effect, input::Event, input::Layout, input::Listens, input::Report;
using link::Misfit;

namespace {

constexpr std::uint64_t kMostGiven = 256ull << 20;
constexpr std::uint32_t kMostSide = 16384, kMostPointer = 256, kMostIcon = 1024;

template <class... F> struct Of : F... { using F::operator()...; };

class Conversation final : public Talk {
public:
    Conversation(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> parts)
        : end_{end}, backend_{backend}, parts_{backend.parts(), parts}, inbox_{std::move(end), [&backend] { backend.wake(); }} {}

    void run() {
        say(link::hello({kInterface, input::kInterface}, parts_), {});
        if (!parts_.states(input::part::listens)) heard_ = ~0u;
        backend_.begin(*this);
        if (!parts_.states(input::part::listens) && parts_.states(input::part::gamepad)) backend_.told(Listens{heard_});
        while (!over_) {
            serve();
            if (!over_) backend_.wait();
        }
    }

    void say(const Message& message, std::span<const link::Held> handles) override {
        if (over_ || !stated(message)) return;
        if (const auto* d = std::get_if<Display>(&message)) {
            auto& of = displays_[d->display];
            of.is    = *d;
            of.held |= d->origin == Origin::hosted;
        } else if (const auto* c = std::get_if<Capabilities>(&message)) {
            devices_[c->device].can = *c;
        } else if (const auto* g = std::get_if<Gone>(&message)) {
            displays_.erase(g->number), devices_.erase(g->number);
        } else if (const auto* s = std::get_if<Shown>(&message)) {
            if (const auto at = displays_.find(s->display); at != displays_.end()) at->second.waits = s->number == at->second.newest ? 0 : 1;    // one ahead is the answer to both
        }
        if (!end_->send(encode(message), handles)) over_ = true;
    }

    void there(std::uint32_t number, openhal::Device device, const Message& how) override {
        if (!stated(how)) return;
        say(There{number, std::move(device)}, {});
        // What nobody hears is said to be there, and what it is once somebody does.
        if (const auto* can = std::get_if<Capabilities>(&how); can && !hears(*can)) return void(devices_[can->device].can = *can);
        say(how, {});
    }

    void report(std::uint32_t device, std::uint64_t when, std::span<const Event> events) override {
        const auto at = devices_.find(device);
        if (at == devices_.end() || events.empty() || !hears(at->second.can)) return;
        std::vector<std::uint64_t> packed;
        for (const auto& e : events) {
            if (e.type == input::ev::key) e.value ? void(at->second.held.insert(e.code)) : void(at->second.held.erase(e.code));
            packed.push_back(e.packed());
        }
        for (std::span<const std::uint64_t> left{packed}; !left.empty();) {
            const auto part = left.first(std::min<std::size_t>(left.size(), 400));    // what one message holds
            say(Report{device, when, {part.begin(), part.end()}}, {});
            left = left.subspan(part.size());
        }
    }

    void over(std::uint32_t device, std::uint32_t display, std::uint64_t when) override {
        const auto at = devices_.find(device);
        if (at == devices_.end() || at->second.can.display == display) return;
        const auto here = [&](std::int32_t is) {
            if (at->second.can.kinds & input::kind::pointer) report(device, when, std::array{Event{input::ev::key, input::ev::here, is}});
        };
        if (!hears(at->second.can)) return void(at->second.can.display = display);
        if (at->second.can.display != 0) here(0);
        auto can    = at->second.can;
        can.display = display;
        say(can, {});
        if (display != 0) here(1);
    }

    void let_go(std::uint32_t device, std::uint64_t when) override {
        const auto at = devices_.find(device);
        if (at == devices_.end()) return;
        std::vector<Event> up;
        for (const auto code : at->second.held)
            if (code != input::ev::here) up.push_back({input::ev::key, code, 0});
        report(device, when, up);
    }

    void serve() override {
        if (busy_) return;    // a backend that is told something asks for this again: what comes waits its turn
        busy_ = true;
        while (!over_) {
            auto received = later_.empty() ? inbox_.next() : std::optional(std::move(later_.front()));
            if (!later_.empty()) later_.pop_front();
            if (!received) {
                over_ = inbox_.over();
                break;
            }
            hear(*received);
        }
        busy_ = false;
    }

    std::optional<std::vector<std::byte>> ask(std::uint64_t number, std::string_view type, std::chrono::nanoseconds most) override {
        say(Ask{number, std::string(type)}, {});
        const auto until = std::chrono::steady_clock::now() + most;
        while (!over_ && !inbox_.over() && std::chrono::steady_clock::now() < until) {
            auto received = inbox_.wait(until - std::chrono::steady_clock::now());
            if (!received) continue;
            const auto message = decode(received->bytes);
            const auto* give = message ? std::get_if<Give>(&*message) : nullptr;
            if (!give || give->number != number || give->type != type) {
                later_.push_back(std::move(*received));
                continue;
            }
            if (!give->there || received->handles.size() != 1) return std::nullopt;
            if (give->bytes == 0) return std::vector<std::byte>{};
            const auto memory = give->bytes <= kMostGiven ? link::Shared::keep(std::move(received->handles[0]), give->bytes) : std::unexpected(std::string{});
            std::vector<std::byte> all(memory ? static_cast<std::size_t>(give->bytes) : 0);
            return memory && (*memory)->read(0, all) ? std::optional(std::move(all)) : std::nullopt;
        }
        return std::nullopt;
    }

private:
    struct Drawn {
        Display              is;
        bool                 held { false };                     // its user's
        std::uint32_t        waits { 0 };                        // so many frames have not been answered: two where one went ahead
        std::uint64_t        newest { 0 };                       // the number of the last frame,
        std::uint32_t        width { 0 }, height { 0 };          // and its size
    };
    struct Hands {
        Capabilities            can;
        std::set<std::uint16_t> held;
    };

    bool hears(const Capabilities& can) const { return (can.kinds & heard_) != 0; }
    void listens(std::uint32_t kinds) {
        for (const auto& [id, d] : devices_)
            if (hears(d.can) && (d.can.kinds & kinds) == 0) let_go(id, link::now());
        const auto before = std::exchange(heard_, kinds);
        for (const auto& [id, d] : devices_)
            if (hears(d.can) && (d.can.kinds & before) == 0) say(auto{d.can}, {});
    }

    // Whether this message is of a part that is stated; one that is of none is.
    bool stated(const Message& message) const {
        const auto of_kind = [&](std::uint32_t kinds) { return parts_.states(kinds == input::kind::gamepad ? input::part::gamepad : input::part::input); };
        const auto device  = [&](std::uint32_t id) { return devices_.contains(id) && of_kind(devices_.at(id).can.kinds); };
        return std::visit(Of{[&](const Take&) { return parts_.states(part::display); },
                             [&](const Leave&) { return parts_.states(part::display); },
                             [&](const Capabilities& c) { return of_kind(c.kinds); },
                             [&](const Report& r) { return device(r.device); },
                             [&](const Effect& e) { return device(e.device); },
                             [&](const Layout&) { return parts_.states(input::part::layout); },
                             [&](const Listens&) { return parts_.states(input::part::listens); },
                             [&](const Program&) { return parts_.states(part::program); },
                             [&](const Typing&) { return parts_.states(part::text); },
                             [&](const Text&) { return parts_.states(part::text); },
                             [&](const Offer& o) { return parts_.states(o.place == Place::over ? part::drop : part::exchange); },
                             [&](const Ask&) { return parts_.states(part::exchange) || parts_.states(part::drop); },
                             [&](const Pick&) { return parts_.states(part::pick); },
                             [&](const Speaks&) { return parts_.states(part::subject); },
                             [&](const Reader&) { return parts_.states(part::subject); },
                             [&](const Display& d) { return parts_.states(d.origin == Origin::hosted ? part::hosted : part::display); },
                             [&]<class M>(const M&) {
                                 if constexpr (std::is_same_v<M, Open> || std::is_same_v<M, Shut> || std::is_same_v<M, Set> || std::is_same_v<M, Areas>
                                               || std::is_same_v<M, Menu> || std::is_same_v<M, Hold>)
                                     return parts_.states(part::hosted);
                                 else return true;
                             }},
                          message);
    }

    void hear(link::Received& received) {
        try {
            auto message = decode(received.bytes);
            if (!message) throw Misfit{message.error()};
            if (handles_of(*message) != received.handles.size()) throw Misfit{"a message came with another number of handles than it says"};
            if (stated(*message)) take(*message, received.handles);
        } catch (const Misfit& misfit) {
            say(Ended{misfit.reason}, {});
            over_ = true;
        }
    }

    Drawn* drawn(std::uint32_t id) {
        const auto at = displays_.find(id);
        return at == displays_.end() ? nullptr : &at->second;    // one that went meanwhile is no fault of its user
    }
    Picture picture(std::uint32_t id, std::uint64_t offset, std::uint32_t stride, std::uint32_t width, std::uint32_t height) const {
        auto of = memories_.at(id);
        if (!lies_within(of->size(), offset, stride, width, height)) throw Misfit{std::format("a picture does not lie within memory {}", id)};
        return {std::move(of), offset, stride, width, height};
    }

    void take(const Message& message, std::vector<link::Held>& handles) {
        std::visit(Of{
            [&](const Memory& m) { backend_.copies() ? memories_.keep(m, handles) : memories_.take(m, handles, link::Memories::Use::looks); },
            [&](const Forget& f) { memories_.forget(f); },
            [&](const Frame& f) {
                auto shown = picture(f.memory, f.offset, f.stride, f.width, f.height);
                if (f.changed.size() % 4 != 0) throw Misfit{"what changed is not told in rectangles"};
                auto* const on = drawn(f.display);
                if (!on) return;
                if (!on->held) throw Misfit{std::format("display {} was not taken", f.display)};
                if (on->waits >= (parts_.states(part::ahead) ? 2u : 1u)) throw Misfit{std::format("a frame of display {} came before the last one was shown", f.display)};
                const Rect        all{0, 0, static_cast<std::int32_t>(f.width), static_cast<std::int32_t>(f.height)};
                std::vector<Rect> changed;
                if (f.changed.empty() || on->width != f.width || on->height != f.height) changed.push_back(all);
                else
                    for (const auto& r : rects_of(f.changed)) {
                        const auto end = [](std::int32_t at, std::int32_t size, std::int32_t most) {
                            return static_cast<std::int32_t>(std::clamp<std::int64_t>(std::int64_t{at} + std::max(size, 0), 0, most));
                        };
                        const auto x = std::clamp(r.x, 0, all.width), y = std::clamp(r.y, 0, all.height);
                        const Rect in{x, y, end(r.x, r.width, all.width) - x, end(r.y, r.height, all.height) - y};
                        if (in.width > 0 && in.height > 0) changed.push_back(in);
                    }
                on->width = f.width, on->height = f.height, ++on->waits, on->newest = f.number;
                backend_.frame(f.display, f.number, std::move(shown), std::move(changed));
            },
            [&](const Pointer& p) {
                std::optional<Picture> shown;
                if (p.memory != 0) {
                    if (p.width > kMostPointer || p.height > kMostPointer || p.hot_x >= p.width || p.hot_y >= p.height) throw Misfit{"a pointer is no larger than 256, and points within itself"};
                    shown = picture(p.memory, p.offset, p.width * 4, p.width, p.height);
                }
                if (drawn(p.display)) backend_.pointer(p, std::move(shown));
            },
            [&](const Take& t) {
                auto* const on = drawn(t.display);
                if (!on) return;
                if (on->is.origin == Origin::hosted || (t.mode != 0 && !std::ranges::contains(on->is.modes, t.mode))) throw Misfit{std::format("display {} has no such mode", t.display)};
                on->held = true;
                backend_.told(message);
            },
            [&](const Leave& l) {
                auto* const on = drawn(l.display);
                if (!on || !on->held || on->is.origin == Origin::hosted) return;
                on->held = false, on->waits = 0;
                on->width = on->height = 0;
                backend_.told(message);
            },
            [&](const Open& o) {
                if (o.display < kAskedFor || displays_.contains(o.display)) throw Misfit{std::format("a display cannot be asked for by the number {}", o.display)};
                if (o.width == 0 || o.height == 0 || o.width > kMostSide || o.height > kMostSide) throw Misfit{"a display cannot have this size"};
                if (o.as != As::window && !drawn(o.of)) return say(Gone{o.display, "the one it is of is not there"}, {});
                backend_.told(message);
            },
            [&](const Set& s) {
                for (const auto side : {s.least_width, s.least_height, s.most_width, s.most_height, s.width, s.height})
                    if (side > kMostSide) throw Misfit{"a display cannot have this size"};
                std::optional<Picture> icon;
                if (s.icon != 0) {
                    if (s.icon_side == 0 || s.icon_side > kMostIcon) throw Misfit{"an icon is no larger than 1024"};
                    icon = picture(s.icon, s.icon_offset, s.icon_side * 4, s.icon_side, s.icon_side);
                }
                if (drawn(s.display)) backend_.set(s, std::move(icon));
            },
            [&](const Areas& a) {
                if (a.areas.size() % 5 != 0) throw Misfit{"the areas are not told in fives"};
                if (drawn(a.display)) backend_.told(message);
            },
            [&](const Offer& o) {
                if (o.place != Place::clipboard) throw Misfit{"a user offers for the clipboard alone"};
                backend_.told(message);
            },
            [&](const Give&) {},    // one that is no longer waited for
            [&](const Listens& l) { listens(l.kinds), backend_.told(message); },
            [&](const Program& p) {
                if (!p.name.empty() && !names_program(p.name)) throw Misfit{"a program's name is letters, digits, `-` and `_`, in parts with a dot between them"};
                backend_.told(message);
            },
            [&](const Speaks& s) {
                if (const auto* const on = drawn(s.display); on && on->is.origin == Origin::hosted) backend_.told(message);
            },
            [&](const Pick& p) {
                // It is a name and no place: where it would be saved is the person's to say.
                auto pick = p;
                pick.name.erase(0, pick.name.find_last_of("/\\") + 1);
                if (pick.name == "." || pick.name == "..") pick.name.clear();
                backend_.told(pick);
            },
            [&]<class M>(const M& m) {
                constexpr bool from_user = std::is_same_v<M, Point> || std::is_same_v<M, Shut> || std::is_same_v<M, Menu> || std::is_same_v<M, Hold>
                                        || std::is_same_v<M, Typing> || std::is_same_v<M, Ask> || std::is_same_v<M, Effect>;
                if constexpr (!from_user) throw Misfit{"a user says no such message"};
                else if constexpr (requires { m.display; }) {
                    if (drawn(m.display)) backend_.told(message);
                } else backend_.told(message);
            }},
            message);
    }

    std::shared_ptr<link::End>     end_;
    Backend&                       backend_;
    link::Parts                    parts_;
    link::Memories                 memories_;
    std::map<std::uint32_t, Drawn> displays_;
    std::map<std::uint32_t, Hands> devices_;
    std::uint32_t                  heard_ { input::kind::heard };
    std::deque<link::Received>     later_;
    bool                           over_ { false }, busy_ { false };
    link::Inbox                    inbox_;    // last: its thread is gone before the rest
};

}  // namespace

void serve(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> parts) { Conversation{std::move(end), backend, parts}.run(); }

void Subjects::speaks(const Speaks& what) {
    what.protocol.empty() ? void(speak_.erase(what.display)) : void(speak_.insert_or_assign(what.display, what));
    settle();
}
void Subjects::gone(std::uint32_t display) { speak_.erase(display), settle(); }
void Subjects::read(bool somebody) { read_ = somebody, settle(); }

std::optional<Speaks> Subjects::of(std::uint32_t display) const {
    const auto at = speak_.find(display);
    return at == speak_.end() ? std::nullopt : std::optional(at->second);
}
std::shared_ptr<link::End> Subjects::end(const std::string& protocol) const {
    const auto at = ends_.find(protocol);
    return at == ends_.end() ? nullptr : at->second;
}

// One that is no longer wanted ends, and who wants it after that has another: nothing of what was said there stays.
void Subjects::settle() {
    for (const auto& protocol : protocols_) {
        const bool wanted = read_ && talk_ && std::ranges::contains(speak_ | std::views::values, protocol, &Speaks::protocol);
        if (const auto at = ends_.find(protocol); at != ends_.end() && !wanted) {
            at->second->shut();
            ends_.erase(at);
        } else if (at == ends_.end() && wanted)
            if (auto made = link::End::opened()) {
                ends_.emplace(protocol, std::move(made->first));
                talk_->say(Reader{protocol, most_}, std::span(&made->second, 1));
            }
    }
}

void refuse(link::End& end, std::vector<std::string> reasons) { end.send(encode(Refused{std::move(reasons)})); }

void say_files(Talk& talk, std::uint64_t number, std::span<const std::filesystem::path> files, bool writes) {
    std::vector<std::string> names;
    std::vector<link::Held>  handles;
    std::error_code          ignored;
    for (const auto& path : files) {
        const auto whole = path.string();
        const auto at    = kal::fs::locate(whole.data(), whole.size());
        kal_dir    dir{};
        kal_file   file{};
        if (at.base.h == 0) continue;
        const auto* rest = whole.data() + at.rest;
        const auto  size = whole.size() - at.rest;
        if (std::filesystem::is_directory(path, ignored)) {
            if (kal_fs_open_dir(at.base, rest, size, &dir) != kal_ok) continue;
            const link::Held     whole_dir{kal_handle{kal::kind::dir, dir.h}};
            const kal_dir_rights only_read{sizeof(kal_dir_rights), 0, kal::fs::dir_read_only.bits, {}};
            if (kal_fs_dir_attenuate(dir, &only_read, &dir) != kal_ok) continue;
            handles.emplace_back(kal_handle{kal::kind::dir, dir.h});
        } else {
            const auto how = writes ? kal::fs::open::write | kal::fs::open::create : kal::fs::open::read;
            if (kal_fs_open(at.base, rest, size, how.bits, &file) != kal_ok) continue;
            handles.emplace_back(kal_handle{kal::kind::file, file.h});
        }
        names.push_back(path.filename().string());
    }
    std::size_t at = 0;
    do {
        // A name is at most some hundred bytes on every system, and a message has room for eight.
        const auto count = std::min(names.size() - at, wire::kMostHandles);
        const auto part  = std::span(names).subspan(at, count);
        talk.say(Files{number, {part.begin(), part.end()}, at + count < names.size()}, std::span(handles).subspan(at, count));
        at += count;
    } while (at < names.size());
}

void say_bytes(Talk& talk, std::uint64_t number, std::string_view type, std::optional<std::span<const std::byte>> bytes) {
    if (!bytes) return talk.say(Give{number, std::string(type), false, 0}, {});
    const auto length = std::max<std::uint64_t>(bytes->size(), 1);
    auto       memory = link::Shared::make((length + link::Shared::unit() - 1) / link::Shared::unit() * link::Shared::unit());
    if (!memory) return talk.say(Give{number, std::string(type), false, 0}, {});
    std::ranges::copy(*bytes, (*memory)->bytes().begin());
    talk.say(Give{number, std::string(type), true, bytes->size()}, std::span(&(*memory)->file(), 1));
}

}  // namespace openhal::display
