// openhal.far.displays: the displays and the input devices of another computer, for whoever serves a program of this one with them
// (`openhal.display.provider`): to the program they are displays as any. What it draws goes over a stream, what a person does there comes back
// by it, and when the stream ends all of them are unplugged (openhal §3.13 to §3.17).
export module openhal.far.displays;

import std;
export import openhal.display.provider;
export import openhal.far.film;
export import openhal.far.line;

export namespace openhal::far {

// Waits for the first word from there, at most so long; the error says why there is nothing. `codecs`: who encodes what changes as a whole
// again and again, where the other side reads it; without one it goes as pixels.
std::expected<std::unique_ptr<display::Backend>, std::string> displays(std::shared_ptr<Way> way, std::chrono::nanoseconds most = std::chrono::seconds{10}, Codecs codecs = {});

}  // namespace openhal::far

module :private;

import openhal.far.bell;
import openhal.far.meets;
import openhal.far.pace;
import openhal.far.picture;
import openhal.link.talk;
import openhal.stream;
import openkal.fs;

namespace openhal::far {
namespace {

using link::now;
using provider::Ended, provider::Gone, provider::There;
using input::Capabilities, input::Report;
namespace d = openhal::display;

constexpr std::uint64_t kSecond = 1'000'000'000;
constexpr auto          kAnswered = std::chrono::seconds{10};    // what a program offers is given within that
constexpr std::uint64_t kRests = 150'000'000, kAgain = 3 * kSecond;    // a film that did not change for so long is none any more; until then it is one again at once
constexpr std::size_t   kFiles = 1024;                           // that answer one question, and how much is in them
constexpr std::uint64_t kBytes = std::uint64_t{4} << 30;
constexpr std::uint32_t kLooked = 60;                            // pictures of a film, after which it is looked at whether it is one,
constexpr double        kFew = 1. / 16;                          // and how much is other where it is none
constexpr std::size_t   kCoding = 2;                             // pictures that are encoded at a time: the next comes to the encoder while the one before is
constexpr std::uint32_t kLeftOut = 100;                          // pictures one after another that were not encoded, after which none is any more
constexpr std::int32_t  kBand = 1 << 19, kLeastBand = 1 << 16;   // pixels that are made exact at a time: as many as are on the way for
constexpr double        kBandLasts = 0.04;                       // ... so many seconds, where that is known
// What would be on its way for so long goes part by part. Before anything was measured, over a network of 100 Mbit/s.
constexpr std::uint64_t kTooLong = 150'000'000;
constexpr double        kAsIfKnown = 12.5e6;
constexpr std::int64_t  kLarge = 1 << 20;                        // pixels, below which none is looked at for that

struct Drawn {
    d::Display                    is;
    Picture                       kept;                 // what is shown there
    bool                          whole { true };       // nothing is, of the size it has
    std::optional<d::Picture>     waits;                // one that could not go yet
    std::vector<Rect>             changed;              // and what of it
    std::uint64_t                 frame { 0 };          // its number, for whoever drew it
    std::uint64_t                 goes { 0 };           // ... and the one it has on the way
    std::optional<std::uint64_t>  answers;              // when the next may be drawn; none: no frame is without its answer
    std::uint64_t                 turn { 0 };           // of the display's pictures, which the last one is
    std::optional<d::Picture>     last;                 // as it was drawn: nobody draws on it before a later one is shown
    std::map<std::uint64_t, std::vector<Rect>> sent;    // as pixels, of each frame whose cost is not known yet
    Weighs                        weighs;
    std::unique_ptr<Goes>         film;                 // a part that goes as video, or did a moment ago
    bool                          plays { false };      // it does now
    std::uint64_t                 touched { 0 };        // when it changed last
    std::uint32_t                 played { 0 };         // its pictures since it began
    std::uint32_t                 left_out { 0 };       // those that were not encoded, one after another
    std::optional<std::uint32_t>  may_lack;             // how many were under way as the last whole one went, of which each may be lacking
    Looks                         looks;
    std::deque<Other>             coding;               // what else belongs to each picture that is encoded now
    std::uint64_t                 behind { 0 };         // the frame before the film: nothing of it goes while that is on its way, for it would wait behind it
    std::optional<Rect>           owed;                 // what is not exact there yet
    std::uint64_t                 slow { 0 };           // ... and how long that is on its way, until somebody was asked to make a film of it
};

class Near final : public d::Backend {
public:
    Near(std::shared_ptr<Way> way, Codecs codecs) : films_{std::move(codecs), [this] { bell_.ring(); }}, line_{std::move(way), [this] { bell_.ring(); }} {}
    std::expected<void, std::string> meets(std::chrono::nanoseconds most) {
        return meet(line_, bell_, d::kInterface, most).transform([&](provider::Hello hello) { hello_ = std::move(hello); });
    }

    std::vector<std::string> parts() const override {
        auto all = hello_.parts;
        std::erase_if(all, [](const std::string& p) { return p == provider::kFar || p == d::part::subject; });    // a stream passes no connection
        return all;
    }
    bool copies() const override { return true; }
    void begin(d::Talk& talk) override {
        talk_ = &talk;
        bell_.ring();    // what was said after the hello
    }

    // ── what is asked of the displays ───────────────────────────────

    void frame(std::uint32_t display, std::uint64_t number, d::Picture picture, std::vector<Rect> changed) override {
        auto& s = all_[display];
        s.frame = number, s.changed = std::move(changed), s.waits = std::move(picture);
        goes(display, s);
    }
    void pointer(const d::Pointer& p, std::optional<d::Picture> picture) override {
        auto m = p;
        m.memory = picture ? 1 : 0, m.offset = 0;
        line_.say(Carried{d::encode(m), pixels(picture)});
    }
    void set(const d::Set& s, std::optional<d::Picture> icon) override {
        auto m = s;
        m.icon = icon ? 1 : 0, m.icon_offset = 0;
        line_.say(Carried{d::encode(m), pixels(icon)});
    }
    void told(const d::Message& message) override {
        // One of another version hears everything itself.
        if (std::holds_alternative<input::Listens>(message) && !std::ranges::contains(hello_.parts, input::part::listens)) return;
        if (const auto* p = std::get_if<d::Pick>(&message)) asked_.insert(p->number);
        if (const auto* a = std::get_if<d::Ask>(&message)) asked_.insert(a->number);
        if (const auto* t = std::get_if<d::Take>(&message)) all_[t->display].whole = true;
        else if (const auto* l = std::get_if<d::Leave>(&message)) forgets(l->display), all_[l->display].whole = true;
        else if (const auto* s = std::get_if<d::Shut>(&message)) forgets(s->display);
        line_.say(d::encode(message));
    }

    // ── what comes from there ───────────────────────────────────────

    void wait() override {
        bell_.wait(due());
        while (const auto taken = line_.taken()) pace_.is_long(taken->counted, taken->bytes), weighed(taken->counted, taken->bytes);
        while (!ended_)
            if (auto carried = line_.next()) hears(*carried);
            else break;
        if (!ended_ && line_.over()) ends(line_.why().empty() ? "the other computer is not reached any more" : line_.why());
        if (ended_) return;
        for (auto& [n, s] : all_) coded(n, s), goes(n, s), rests(n, s);
        const auto at = now();
        for (auto& [n, s] : all_)
            // The newest is answered while it is encoded: its memory stays as it is until a later one is answered. Those before it are not looked at any more.
            if (s.answers && *s.answers <= at && !s.waits && free(s) && pace_.may()) s.answers.reset(), talk_->say(d::Shown{n, s.frame, at + pace_.answers_in()});
    }
    void wake() override { bell_.ring(); }

private:
    // The same unless it says what a provider does not: then the conversation with it is over.
    void hears(Carried& carried) {
        const auto message = d::decode(carried.message);
        if (!message) return ends(message.error());
        std::visit([&](const auto& m) { hear(m, carried.content); }, *message);
    }
    using Content = std::span<const std::byte>;

    void hear(const Ended& e, Content) { ends(e.reason); }
    void hear(const There& t, Content) { comes_[t.number] = t.device; }
    void hear(const Gone& g, Content) {
        comes_.erase(g.number), input_.erase(g.number);
        if (all_.contains(g.number)) forgets(g.number), all_.erase(g.number);
        talk_->say(g);
    }
    void hear(const d::Display& how, Content) {
        auto is = how;
        is.origin = is.display >= d::kAskedFor ? how.origin : d::Origin::remote;
        auto& s = all_[is.display];
        if (s.is.mode != is.mode) s.whole = true, drops(s);
        s.is = is;
        tells(is.display, is);
    }
    void hear(const Capabilities& can, Content) {
        input_.insert(can.device);
        tells(can.device, can);
    }
    // A device is told of together with what its class says of it.
    void tells(std::uint32_t number, const d::Message& how) {
        const auto at = comes_.find(number);
        if (at == comes_.end()) return talk_->say(how);
        talk_->there(number, std::move(at->second), how);
        comes_.erase(at);
    }
    void hear(const Report& r, Content) {
        const auto events = r.events | std::views::transform([](std::uint64_t e) { return input::Event::of(e); }) | std::ranges::to<std::vector>();
        talk_->report(r.device, now(), events);
    }
    void hear(const d::Decodes& reads, Content) {
        reads_ = reads.forms;
        if (!reads_.empty()) films_.starts();
    }
    void hear(const d::Lacking& lacks, Content) {
        const auto at = all_.find(lacks.display);
        if (at == all_.end() || !at->second.film) return;
        auto& s = at->second;
        s.film->whole();
        // Each that was under way before the last whole one may be lacking, and then that one itself: nobody there can do it, and it goes as pixels.
        if (s.may_lack && (*s.may_lack)-- == 0) {
            std::erase(reads_, s.film->form);
            drops(s), s.may_lack.reset(), s.whole = true;
            if (!s.waits) s.waits = s.last;
        }
    }
    void hear(const d::Shown& shown, Content) {
        pace_.arrives(shown.number, now());
        // The answer for all before it. One that is without its own has it now, where it is the last.
        for (auto it = whose_.begin(); it != whose_.end() && it->first <= shown.number;) it = it->second == shown.display ? whose_.erase(it) : std::next(it);
        if (const auto at = all_.find(shown.display); at != all_.end() && at->second.goes == shown.number && at->second.answers) at->second.answers = 0;
    }
    void hear(const d::State& state, Content) {
        // Nothing is answered for what nobody sees, and nothing is waited for.
        if (!(state.flags & d::is::seen)) forgets(state.display);
        talk_->say(state);
    }
    void hear(const d::Ask& a, Content) {
        auto what = talk_->ask(a.number, a.type, kAnswered);
        const bool there = what && what->size() <= stream::kMostContent;
        const d::Give give{a.number, a.type, there, there ? what->size() : 0};
        line_.say(Carried{d::encode(give), there ? *std::move(what) : std::vector<std::byte>{}});
    }
    void hear(const d::Give& g, Content content) { d::say_bytes(*talk_, g.number, g.type, g.there ? std::optional(content) : std::nullopt); }
    void hear(const d::File& f, Content content) {
        if (!asked_.contains(f.number)) return;    // nobody waits for it
        if (!f.name.empty()) {
            if (names_.size() >= kFiles || (came_ += content.size()) > kBytes) return ends("the other computer gave more files than are taken");
            if (auto file = file_of(content)) names_.push_back(f.name.substr(f.name.find_last_of("/\\") + 1)), files_.push_back(*std::move(file));
            return;
        }
        std::size_t at = 0;
        do {
            const auto count = std::min(names_.size() - at, wire::kMostHandles);
            const auto part  = std::span(names_).subspan(at, count);
            talk_->say(d::Files{f.number, {part.begin(), part.end()}, at + count < names_.size()}, std::span(files_).subspan(at, count));
            at += count;
        } while (at < names_.size());
        names_.clear(), files_.clear(), came_ = 0;
        asked_.erase(f.number);
    }
    // The rest is what a provider says of what is there, and is said as it came.
    template <class M> void hear(const M& m, Content) {
        constexpr bool says = std::same_as<M, d::Asked> || std::same_as<M, d::Text> || std::same_as<M, d::Offer> || std::same_as<M, d::Looks> || std::same_as<M, input::Layout>;
        if constexpr (says) talk_->say(m);
        else ends(std::format("the other computer said a message {} that is not a provider's", M::kNumber));
    }

    // A file a program reads as any. Where a system's files without a name are memory and no more (macOS), one whose name is taken away at once.
    static std::expected<link::Held, std::string> file_of(Content content) {
        namespace open = kal::fs::open;
        const auto wrote = [&](const link::Held& held) {
            for (std::uint64_t at = 0; at < content.size();) {
                const auto n = kal_fs_write_at(kal_file{held.file()}, content.data() + at, content.size() - static_cast<std::size_t>(at), at);
                if (n <= 0) return false;
                at += static_cast<std::uint64_t>(n);
            }
            return true;
        };
        kal_file file{};
        if (kal_fs_open(kal_dir{}, nullptr, 0, (open::anonymous | open::read | open::write).bits, &file) == kal_ok)
            if (link::Held held{kal_handle{kal::kind::file, file.h}}; wrote(held)) return held;
        std::error_code none;
        const auto name = (std::filesystem::temp_directory_path(none) / std::format("openhal-{:016x}", std::uint64_t{std::random_device{}()} << 32 | std::random_device{}())).string();
        const auto at   = kal::fs::locate(name.data(), name.size());
        if (at.base.h == 0 || kal_fs_open(at.base, name.data() + at.rest, name.size() - at.rest, (open::create | open::exclusive | open::read | open::write).bits, &file) != kal_ok) return std::unexpected("no file can be made");
        link::Held held{kal_handle{kal::kind::file, file.h}};
        kal_fs_remove(at.base, name.data() + at.rest, name.size() - at.rest);
        if (!wrote(held)) return std::unexpected("there is no room for a file");
        return held;
    }

    // Everything there is, is unplugged (§3.15): what is held is let go, and nobody is led to think that it may come back.
    void ends(const std::string& why) {
        if (std::exchange(ended_, true)) return;
        line_.shut();
        for (const auto n : input_) talk_->let_go(n, now()), talk_->say(Gone{n, why});
        for (const auto& [n, s] : all_) talk_->say(Gone{n, why});
        input_.clear(), all_.clear();
        talk_->say(Ended{why});
    }

    void forgets(std::uint32_t display) {
        for (auto it = whose_.begin(); it != whose_.end();) it = it->second == display ? (pace_.forgets(it->first), whose_.erase(it)) : std::next(it);
    }
    static std::uint64_t lasts(const Drawn& s) {
        const auto refresh = d::Mode::of(s.is.mode).refresh;
        return refresh ? kSecond * 1000 / refresh : kSecond / 60;
    }
    std::optional<std::uint64_t> due() const {
        std::optional<std::uint64_t> at;
        const auto by = [&](std::uint64_t when) { at = std::min(at.value_or(when), when); };
        for (const auto& s : all_ | std::views::values) {
            if (s.answers && pace_.may() && !s.waits && free(s)) by(*s.answers);
            if (s.plays && s.coding.empty() && !s.waits) by(s.touched + kRests);
            if (s.owed && !s.plays && pace_.may() && !s.waits && s.coding.empty()) by(0);
        }
        return at;
    }

    static std::vector<std::byte> pixels(const std::optional<d::Picture>& picture) {
        std::vector<std::byte> out(picture ? std::size_t{picture->width} * picture->height * 4 : 0);
        for (std::uint32_t y = 0; picture && y < picture->height; ++y) {
            std::vector<std::uint32_t> row(picture->width);
            if (!picture->row(0, static_cast<std::int32_t>(y), row)) throw link::Misfit{"a memory is shorter than was said"};
            std::ranges::copy(std::as_bytes(std::span(row)), out.begin() + static_cast<std::ptrdiff_t>(y * row.size() * 4));
        }
        return out;
    }

    // A frame that waits goes, where there is room for it: what of it is other than in the picture that is there.
    void goes(std::uint32_t display, Drawn& s) {
        if (!s.waits || !pace_.may()) return;
        // They go in their order: one that has nothing of the film waits until those before it are encoded.
        const bool touches = s.plays && !s.whole && s.waits->width == s.kept.width && s.waits->height == s.kept.height && (s.changed.empty() || std::ranges::any_of(s.changed, [&](const Rect& r) { return common(r, s.film->at).has_value(); }));
        if (s.coding.size() >= (touches ? kCoding : 1)) return;
        if (touches && s.behind != 0) {
            if (pace_.waits_for(s.behind)) return;
            s.behind = 0, pace_.anew();
        }
        s.last = std::exchange(s.waits, std::nullopt);
        const auto& picture = *s.last;
        const auto  at = now();
        if (s.kept.width != picture.width || s.kept.height != picture.height) s.kept.sized(picture.width, picture.height), s.whole = true, drops(s);
        const Rect all{0, 0, static_cast<std::int32_t>(picture.width), static_cast<std::int32_t>(picture.height)};
        auto said = s.whole || s.changed.empty() ? std::vector{all} : std::exchange(s.changed, {});
        // One for each picture of the display: the next is drawn while this one's lasts. One that is late by less than that does not make those after it late.
        s.answers = s.turn = at > s.turn + 2 * lasts(s) ? at : s.turn + lasts(s);
        if (std::exchange(s.whole, false)) {
            s.owed.reset(), s.plays = false;
            if (!compares_.other(s.kept, said, rows(picture))) throw link::Misfit{"a memory is shorter than was said"};
            if (const auto takes = lasts_on_the_way(s, std::array{all}); takes > kTooLong) return says_its_size(display, s), by_and_by(display, s, takes);
            return says(display, s, {.changed = {all}}, nullptr);
        }
        // What is a film is not looked at: that is what takes the time.
        if (touches) said = said | std::views::transform([&](const Rect& r) { return without(r, s.film->at); }) | std::views::join | std::ranges::to<std::vector>();
        auto other = compares_.other(s.kept, said, rows(picture));
        if (!other) throw link::Misfit{"a memory is shorter than was said"};
        if (touches) return plays(display, s, *std::move(other), at);
        // One that stood still for a moment goes on.
        if (s.film && !s.plays && at - s.touched < kAgain && other->shifts.empty()) {
            const auto of = std::ranges::fold_left(other->changed, std::int64_t{0}, [&](std::int64_t sum, const Rect& r) { const auto c = common(r, s.film->at); return sum + (c ? area(*c) : 0); });
            if (of > area(s.film->at) / 4) {
                other->changed = other->changed | std::views::transform([&](const Rect& r) { return without(r, s.film->at); }) | std::views::join | std::ranges::to<std::vector>();
                return begins(s), plays(display, s, *std::move(other), at);
            }
        }
        if (other->shifts.empty() && other->changed.empty()) return;
        if (other->shifts.empty())
            if (const auto takes = lasts_on_the_way(s, other->changed); takes > kTooLong) return by_and_by(display, s, takes);
        says(display, s, *std::move(other), nullptr);
    }

    // How long these would be on their way, of large ones: by a sixteenth of them, made short as a stream does.
    std::uint64_t lasts_on_the_way(Drawn& s, std::span<const Rect> in) {
        const auto pixels = std::ranges::fold_left(in | std::views::transform(area), std::int64_t{0}, std::plus{});
        if (pixels < kLarge) return 0;
        std::vector<Rect> some;
        std::int64_t      looked = 0;
        for (const auto& r : in)
            for (auto y = r.y; y < r.y + r.height; y += 128) some.push_back({r.x, y, r.width, std::min(8, r.y + r.height - y)}), looked += area(some.back());
        const auto each = static_cast<double>(stream::compress(pixels_of(s.kept, some)).size()) / static_cast<double>(looked);
        return static_cast<std::uint64_t>(each * static_cast<double>(pixels) / (pace_.carries() > 0 ? pace_.carries() : kAsIfKnown) * 1e9);
    }
    // The size of a picture that would take long is there at once, in one colour of its own, which is next to nothing on a stream.
    void says_its_size(std::uint32_t display, Drawn& s) {
        Picture plain;
        plain.sized(s.kept.width, s.kept.height);
        std::ranges::fill(plain.pixels, s.kept.pixels[s.kept.pixels.size() / 2 + s.kept.width / 2]);
        std::swap(s.kept, plain);
        says(display, s, {.changed = {{0, 0, static_cast<std::int32_t>(s.kept.width), static_cast<std::int32_t>(s.kept.height)}}}, nullptr, false);
        std::swap(s.kept, plain);
    }
    // What would take so long is made exact a part after another, and whatever changes meanwhile goes before the next. Where somebody can encode it, it
    // is there as a film first.
    void by_and_by(std::uint32_t display, Drawn& s, std::uint64_t takes) {
        drops(s), s.owed = Rect{0, 0, static_cast<std::int32_t>(s.kept.width), static_cast<std::int32_t>(s.kept.height)}, s.slow = takes, s.touched = now();
        films(display, s);
    }
    // What is not exact goes as a film from now on, where somebody encodes one. Nobody is asked twice for the same picture.
    bool films(std::uint32_t display, Drawn& s) {
        const auto video = films_.video();
        if (!video) return false;
        const auto lasts = std::exchange(s.slow, 0);
        const Rect all{0, 0, static_cast<std::int32_t>(s.kept.width) & ~1, static_cast<std::int32_t>(s.kept.height) & ~1};
        const auto form = std::ranges::find_if(kForms, [&](std::string_view f) { return std::ranges::contains(reads_, f) && does(*video, codec::Way::encodes, f, static_cast<std::uint32_t>(all.width), static_cast<std::uint32_t>(all.height), lasts); });
        if (form == kForms.end() || !(s.film = Goes::begin(video, *form, all, pace(s)))) return false;
        begins(s), plays(display, s, {}, now());
        return s.plays;
    }

    static Rows rows(const d::Picture& picture) { return [&picture](std::int32_t x, std::int32_t y, std::span<std::uint32_t> into) { return picture.row(x, y, into); }; }

    // `coded`: what goes before it, of the same picture.
    void says(std::uint32_t display, Drawn& s, Other other, const std::function<void(std::uint64_t)>& coded, bool weighs = true) {
        const auto at = now();
        // One that only moved, or is a film alone, has something to say that it changed.
        if (other.changed.empty()) other.changed.push_back({0, 0, coded ? 0 : 1, coded ? 0 : 1});
        const auto u = [](std::int32_t v) { return static_cast<std::uint32_t>(v); };
        for (const auto& by : other.shifts) line_.say(d::encode(d::Shifted{display, u(by.from.x), u(by.from.y), u(by.from.width), u(by.from.height), u(by.x), u(by.y)}));
        d::Frame f{.display = display, .number = ++frames_, .memory = 1, .stride = s.kept.width * 4, .width = s.kept.width, .height = s.kept.height};
        if (other.changed != std::vector{Rect{0, 0, static_cast<std::int32_t>(s.kept.width), static_cast<std::int32_t>(s.kept.height)}}) f.changed = d::packed(other.changed);
        pace_.lasts(lasts(s)), pace_.goes(frames_, at), whose_[frames_] = display, s.goes = frames_;
        if (coded) coded(frames_);
        // What a picture cost is told of once: of one that is a film, by that.
        line_.say(Carried{d::encode(f), pixels_of(s.kept, other.changed)}, coded ? 0 : frames_);
        if (!coded && weighs) s.sent.emplace(frames_, std::move(other.changed));
    }

    // ── what is a film ──────────────────────────────────────────────

    static void drops(Drawn& s) { s.coding.clear(), s.film.reset(), s.plays = false; }
    // Whether none but the last picture of the display is looked at by whoever encodes.
    static bool free(const Drawn& s) { return s.coding.size() <= 1 || s.film->at_the_last(); }

    // How long a picture was on the stream says whether the next ones are better as video.
    void weighed(std::uint64_t frame, std::uint64_t bytes) {
        const auto whose = std::ranges::find_if(all_, [&](const auto& one) { return one.second.sent.contains(frame); });
        if (whose == all_.end()) return;
        auto& s = whose->second;
        const auto sent = std::move(s.sent.extract(frame).mapped());
        if (s.plays || reads_.empty()) return;
        const auto lasts = pace_.rate() > 0 ? static_cast<std::uint64_t>(static_cast<double>(bytes) / pace_.rate() * 1e9) : 0;    // on the way
        const auto at = s.weighs.weighs(now(), bytes, lasts, sent, s.kept.width, s.kept.height);
        const auto video = at ? films_.video() : nullptr;
        if (!video) return;
        const auto form = std::ranges::find_if(kForms, [&](std::string_view f) { return std::ranges::contains(reads_, f) && does(*video, codec::Way::encodes, f, static_cast<std::uint32_t>(at->width), static_cast<std::uint32_t>(at->height), lasts); });
        if (form == kForms.end()) return;
        if (!s.film || s.film->at != *at) s.film = Goes::begin(video, *form, *at, pace(s));
        if (s.film) begins(s);
    }
    void begins(Drawn& s) { s.behind = s.goes, s.plays = true, s.played = 0, s.looks.forgets(), s.touched = now(), s.film->whole(); }
    codec::Pace pace(const Drawn& s) const {
        // Where nothing is known yet, what a home's network bears.
        const auto bits = pace_.bears() > 0 ? pace_.bears() * 8 : 60e6;
        return {.rate = static_cast<std::uint32_t>(std::clamp<std::uint64_t>(kSecond * 1000 / lasts(s), 1000, 1'000'000)), .bits = static_cast<std::uint64_t>(std::clamp(bits, 2e6, 160e6)), .quality = 80};
    }
    // The program's memory, as whoever encodes knows it.
    std::shared_ptr<client::Memory> known(const d::Picture& picture, const std::shared_ptr<client::Video>& video) {
        std::erase_if(known_, [](const auto& one) { return one.second.first.expired(); });
        auto& [of, memory] = known_[picture.memory.get()];
        if (!memory)
            if (auto made = client::Memory::give(video, picture.memory->file(), picture.memory->size())) of = picture.memory, memory = *std::move(made);
        return memory;
    }
    // The picture's film goes to be encoded; what else is other goes with it.
    void plays(std::uint32_t, Drawn& s, Other other, std::uint64_t at) {
        const auto video = films_.video();
        auto       memory = video ? known(*s.last, video) : nullptr;
        s.touched = at;
        if (!memory || !s.film->give(memory, s.last->place(s.film->at.x, s.film->at.y), s.last->stride)) return s.left_out = kLeftOut, fails(s, std::move(other));
        s.film->paced(pace(s));
        s.coding.push_back(std::move(other));
    }
    // What is encoded goes.
    void coded(std::uint32_t display, Drawn& s) {
        while (!s.coding.empty()) {
            auto made = s.film->made();
            if (!made) return;
            one_coded(display, s, *std::move(made));
        }
    }
    void one_coded(std::uint32_t display, Drawn& s, Goes::Made made) {
        auto other = std::move(s.coding.front());
        s.coding.pop_front();
        if (!made.failed.empty()) return fails(s, std::move(other));
        s.left_out = 0;
        const auto at = s.film->at;
        const auto u  = [](std::int32_t v) { return static_cast<std::uint32_t>(v); };
        if (made.whole) s.may_lack = static_cast<std::uint32_t>(std::ranges::count(whose_ | std::views::values, display));
        says(display, s, std::move(other), [&](std::uint64_t number) {
            const d::Coded m{.display = display, .sequence = 1, .form = s.film->form, .whole = made.whole, .x = u(at.x), .y = u(at.y), .width = u(at.width), .height = u(at.height), .bytes = static_cast<std::uint32_t>(made.bytes.size())};
            line_.say(Carried{d::encode(m), std::move(made.bytes)}, number);
        });
        // A page on which only a word is written again is none.
        if (s.plays && s.played++ % kLooked == 0)
            if (const auto other_ = s.looks.other(rows(*s.last), at); !other_) throw link::Misfit{"a memory is shorter than was said"};
            else if (*other_ < kFew) ends(s);
    }
    // An encoder may leave out one: it is encoded again as the display is now. Where it goes on so the rest goes as pixels, now and from now on.
    void fails(Drawn& s, Other other) {
        const auto at   = s.film->at;
        const bool over = ++s.left_out >= kLeftOut || s.film->closed();
        s.whole |= !other.shifts.empty();
        // The next one has it as well, be it encoded already or still to go.
        if (!over && !s.coding.empty()) return s.coding.front().changed.append_range(other.changed);
        if (over) {
            for (auto& later : std::exchange(s.coding, {})) other.changed.append_range(later.changed), s.whole |= !later.shifts.empty();
            films_.gives_up(), known_.clear(), drops(s);
        }
        s.changed.append_range(other.changed), s.changed.push_back(at);
        if (!s.waits) s.waits = s.last;
    }
    // It is none any more: what it left is made exact by and by.
    void ends(Drawn& s) {
        s.plays = false, s.owed = s.film->at, s.weighs.forgets();
        for (auto y = s.owed->y; y < s.owed->y + s.owed->height; ++y)
            if (!s.last->row(s.owed->x, y, s.kept.row(s.owed->x, y, s.owed->width))) throw link::Misfit{"a memory is shorter than was said"};
    }
    void rests(std::uint32_t display, Drawn& s) {
        if (s.waits || !s.coding.empty()) return;
        if (s.plays && now() - s.touched >= kRests) ends(s);
        if (!s.owed || s.plays || !pace_.may()) return;
        if (s.slow && films(display, s)) return;
        const auto pixels = static_cast<std::int32_t>(std::clamp(pace_.carries() * kBandLasts, double{kLeastBand}, double{kBand}));
        const auto high = std::min(s.owed->height, std::max(pixels / s.owed->width, 16));
        const Rect band{s.owed->x, s.owed->y, s.owed->width, high};
        s.owed->y += high, s.owed->height -= high;
        if (s.owed->height == 0) s.owed.reset();
        says(display, s, {.changed = {band}}, nullptr, false);    // that is no change of a program's
    }

    Bell                                       bell_;
    d::Talk*                                   talk_ { nullptr };
    provider::Hello                            hello_;
    std::map<std::uint32_t, openhal::Device>   comes_;     // told of, and not yet what its class says
    std::set<std::uint32_t>                    input_;
    std::map<std::uint32_t, Drawn>             all_;
    std::vector<std::string>                   names_;     // of an answer that comes file by file
    std::vector<link::Held>                    files_;
    std::uint64_t                              came_ { 0 };    // bytes in them
    std::set<std::uint64_t>                    asked_;     // what files or a thing that is offered were asked for by
    std::map<std::uint64_t, std::uint32_t>     whose_;     // frames under way, and of which display
    std::uint64_t                              frames_ { 0 };
    Pace                                       pace_;
    Compares                                   compares_;
    std::vector<std::string>                   reads_;     // the forms the other side decodes
    bool                                       ended_ { false };
    std::map<const link::Shared*, std::pair<std::weak_ptr<link::Shared>, std::shared_ptr<client::Memory>>> known_;    // a program's memory to whoever encodes
    Films                                      films_;
    Line                                       line_;      // last: its threads are gone before the rest
};

}  // namespace

std::expected<std::unique_ptr<display::Backend>, std::string> displays(std::shared_ptr<Way> way, std::chrono::nanoseconds most, Codecs codecs) {
    auto made = std::make_unique<Near>(std::move(way), std::move(codecs));
    return made->meets(most).transform([&]() -> std::unique_ptr<display::Backend> { return std::move(made); });
}

}  // namespace openhal::far
