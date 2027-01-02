// openhal.far.sounds: the sound of another computer, for whoever serves a program of this one with it (`openhal.audio.provider`): its endpoints
// are endpoints as any. What is played is sent as far ahead as the way there is long, and no further: what waits longer is heard later
// (openhal §5.7).
export module openhal.far.sounds;

import std;
export import openhal.audio.provider;
export import openhal.far.line;

export namespace openhal::far {

// Waits for the first word from there, at most so long; the error says why there is nothing.
std::expected<std::unique_ptr<audio::Backend>, std::string> sounds(std::shared_ptr<Way> way, std::chrono::nanoseconds most = std::chrono::seconds{10});

}  // namespace openhal::far

module :private;

import openhal.far.meets;
import openhal.link.talk;

namespace openhal::far {
namespace {

using link::Bell, link::now;
namespace a = openhal::audio;

constexpr std::uint64_t kSecond = 1'000'000'000, kTick = 5'000'000, kTells = 20'000'000;
constexpr std::uint64_t kAhead = 30'000'000, kMostAhead = 1'000'000'000;    // what is sent ahead, beside the time an answer takes

// A stream, on the thread below; whoever holds it may let it go at any time.
struct One {
    std::mutex                mutex;                    // held while `moves` is called
    std::shared_ptr<a::Moves> moves;                    // none: it was let go
    a::Direction              direction { a::Direction::output };
    a::Format                 format;
    std::uint32_t             frames { 0 };             // the room of the ring there
    bool                      begun { false };          // it was answered, and runs
    std::uint64_t             asked { 0 };              // when it was opened
    std::uint64_t             ahead { kAhead };         // nanoseconds of sound that are under way or wait there, beside what the waits are late
    std::uint32_t             sent { 0 };               // of an output: to where it was sent; of an input: to where it has come
    std::uint64_t             way { 0 };                // of an input: what it takes to come here
    std::optional<std::uint64_t> said {};               // how long it may lie there, as that was told last: nanoseconds
    a::Heard                  heard;                    // as it was told last, and when
    std::uint64_t             heard_at { 0 }, told { 0 };
    std::uint64_t             settles { 0 };            // until then what is lacked there is no sign that more is to be sent ahead
};

// How much later than it is asked to a wait ends here, in nanoseconds: on Windows by up to a sixty-fourth of a second, anywhere by more where others
// work. There is one in the program, one here and one there, so that sound goes ahead by three of them. It is the most of the last seconds.
class Late {
public:
    void was(std::uint64_t until, std::uint64_t ended) {
        if (ended - began_ > kWhile) before_ = std::exchange(most_, 0), began_ = ended;
        if (ended > until) most_ = std::max(most_, std::min<std::uint64_t>(ended - until, 50'000'000));
    }
    std::uint64_t most() const { return std::max(before_, most_); }

private:
    static constexpr std::uint64_t kWhile = 5 * kSecond;
    std::uint64_t most_ { 0 }, before_ { 0 }, began_ { 0 };
};

class Near final : public a::Backend {
public:
    Near(std::shared_ptr<Way> way) : line_{std::make_unique<Line>(std::move(way), [this] { bell_.ring(); })} {}
    std::expected<void, std::string> meets(std::chrono::nanoseconds most) {
        auto hello = meet(*line_, bell_, a::kInterface, most);
        if (!hello) return std::unexpected(hello.error());
        hello_ = *std::move(hello);
        moves_ = std::jthread{[this](const std::stop_token& stop) { run(stop); }};
        return {};
    }
    ~Near() override {
        moves_.request_stop(), bell_.ring();
        if (moves_.joinable()) moves_.join();
        if (!line_->over()) line_->say(a::encode(provider::Ended{"it is not used any more"})), line_->finish(std::chrono::seconds{1});
    }

    std::vector<std::string> parts() const override {
        auto all = hello_.parts;
        std::erase(all, std::string(provider::kFar));
        return all;
    }
    std::vector<a::Heard_at> endpoints() override {
        // The first time: what is there is being told of.
        for (const auto until = now() + kSecond; now() < until && !there(); std::this_thread::sleep_for(std::chrono::milliseconds{5})) {}
        const std::lock_guard held{mutex_};
        return ends_ | std::views::values | std::views::filter([](const a::Heard_at& e) { return e.channels != 0; }) | std::ranges::to<std::vector>();
    }
    std::expected<std::shared_ptr<void>, std::string> open(a::Direction direction, const a::Format& format, const std::string& endpoint, std::shared_ptr<a::Moves> moves) override {
        const std::lock_guard held{mutex_};
        if (over_) return std::unexpected(why_);
        std::uint32_t device = 0;
        for (const auto& [n, e] : ends_)
            if (!endpoint.empty() && e.device.id == endpoint) device = n;
        if (!endpoint.empty() && device == 0) return std::unexpected("the endpoint is not there");
        const auto one = std::make_shared<One>();
        one->moves = std::move(moves), one->direction = direction, one->format = format, one->asked = now();
        one->frames = std::bit_ceil(static_cast<std::uint32_t>(std::uint64_t{format.rate} * 3 / 2));
        const auto number = next_++;
        all_.emplace(number, one);
        line_->say(a::encode(a::Open{.stream = number, .direction = direction, .format = format, .frames = one->frames, .device = device}));
        lies(number, *one);
        if (direction == a::Direction::input) line_->say(a::encode(a::Start{number}));
        bell_.ring();
        return std::shared_ptr<void>{one.get(), [this, one, number](void*) {
            {
                const std::lock_guard calls{one->mutex};
                one->moves.reset();
            }
            const std::lock_guard mine{mutex_};
            if (all_.erase(number)) line_->say(a::encode(a::Close{number}));
        }};
    }

private:
    bool there() {
        const std::lock_guard held{mutex_};
        return over_ || std::ranges::any_of(ends_ | std::views::values, [](const a::Heard_at& e) { return e.channels != 0; });
    }

    void run(const std::stop_token& stop) {
        for (int i = 0; i < 3; ++i) {
            const auto until = now() + 1'000'000;
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
            late_.was(until, now());
        }
        while (!stop.stop_requested()) {
            std::vector<std::pair<std::uint32_t, std::shared_ptr<One>>> all;
            {
                const std::lock_guard held{mutex_};
                if (over_) return;
                all.assign_range(all_);
            }
            const auto until = now() + kTick;
            bell_.wait(all.empty() ? std::optional<std::uint64_t>{} : std::optional{until});
            if (!all.empty()) late_.was(until, now());
            while (auto carried = line_->next())
                if (const auto message = a::decode(carried->message)) std::visit([&](const auto& m) { hear(m, carried->content); }, *message);
                else return ends(message.error());
            if (line_->over()) return ends(line_->why().empty() ? "the other computer is not reached any more" : line_->why());
            for (const auto& [number, one] : all)
                if (one->direction == a::Direction::output) plays(number, *one);
                else reads(number, *one);
        }
    }

    // How long it may lie at the provider there is for its user here to say, and the room of the ring there says nothing of it. What the way takes is
    // not in that (openhal §3.18), and is in `delay`.
    void lies(std::uint32_t number, One& s) {
        if (!std::ranges::contains(hello_.parts, a::part::latency)) return;
        const auto most = std::uint64_t{s.moves->may_lie()} * kSecond / s.format.rate;
        if (std::exchange(s.said, most) != most) line_->say(a::encode(a::Latency{number, most}));
    }
    // To where it has been heard there by now, as far as is known: what was told, and the time since.
    static std::uint32_t by_now(const One& s, std::uint64_t at) {
        if (!s.begun) return s.heard.position;
        const auto passed = (at - s.heard_at) * s.format.rate / kSecond;
        return s.heard.position + static_cast<std::uint32_t>(std::min<std::uint64_t>(passed, s.sent - s.heard.position));
    }
    void plays(std::uint32_t number, One& s) {
        const std::lock_guard calls{s.mutex};
        if (!s.moves || s.heard_at == 0) return;
        lies(number, s);
        const auto at = now();
        const auto in_frames = [&](std::uint64_t ns) { return static_cast<std::uint32_t>(ns * s.format.rate / kSecond); };
        // The ring there has room for that much, whatever it plays meanwhile.
        const auto room = s.frames - std::min(s.sent - s.heard.position, s.frames);
        const auto under_way = s.sent - by_now(s, at), ahead = in_frames(s.ahead + 3 * late_.most());
        // More than that goes where its user lets more lie there and has written it: a way that stands still for a while is not heard then.
        const auto more  = std::min(s.moves->may_lie() - std::min(s.moves->may_lie(), under_way + s.heard.delay), s.moves->there());
        // It is drawn from the program in pieces, so that one that writes as there is room keeps up where much is to be sent ahead.
        for (auto wants = std::min({std::max(ahead > under_way ? ahead - under_way : 0u, more), room, in_frames(4 * kTick)}); wants != 0;) {
            const auto n = std::min(wants, in_frames(kTick));
            if (n == 0) break;
            std::vector<std::byte> sound(n * s.format.frame_bytes());
            s.moves->play(sound, under_way + s.heard.delay);
            const a::Sound m{number, s.sent, static_cast<std::uint32_t>(sound.size())};
            line_->say(Carried{a::encode(m), std::move(sound)});
            s.sent += n, wants -= n;
        }
        // It runs there once the first of it is on its way, so that it begins with sound.
        if (!std::exchange(s.begun, s.begun || s.sent != 0) && s.begun) line_->say(a::encode(a::Start{number})), s.heard_at = at, s.settles = at + 2 * s.ahead;
    }
    void reads(std::uint32_t number, One& s) {
        const std::lock_guard calls{s.mutex};
        if (s.moves) lies(number, s);
        if (const auto at = now(); s.moves && at - s.told >= kTells) s.told = at, line_->say(a::encode(a::Heard{number, s.sent, 0, 0}));
    }

    std::shared_ptr<One> at(std::uint32_t number) {
        const std::lock_guard held{mutex_};
        const auto found = all_.find(number);
        return found == all_.end() ? nullptr : found->second;
    }
    using Content = std::span<const std::byte>;
    void hear(const provider::There& t, Content) {
        const std::lock_guard held{mutex_};
        ends_[t.number].device = t.device;
    }
    void hear(const provider::Gone& g, Content) {
        const std::lock_guard held{mutex_};
        ends_.erase(g.number);
    }
    void hear(const a::Endpoint& e, Content) {
        const std::lock_guard held{mutex_};
        if (const auto found = ends_.find(e.device); found != ends_.end()) found->second.is_default = e.is_default, found->second.rate = e.rate, found->second.channels = e.channels;
    }
    void hear(const a::Heard& h, Content) {
        const auto s = at(h.stream);
        if (!s) return;
        const std::lock_guard calls{s->mutex};
        const auto at = now();
        if (s->direction == a::Direction::input) {
            if (s->heard_at == 0) s->heard_at = at, s->way = (at - s->asked) / 2;    // the first is the answer to `open`, which went both ways
            return void(s->heard = h);
        }
        if (s->heard_at == 0) s->ahead = kAhead + (at - s->asked);    // the first is the answer to `open`, which took so long
        else if (h.lacked != s->heard.lacked && at > s->settles) s->ahead = std::min(s->ahead + s->ahead / 2, kMostAhead), s->settles = at + 2 * s->ahead;
        if (h.position - s->heard.position <= s->sent - s->heard.position) s->heard = h, s->heard_at = at;
    }
    void hear(const a::Sound& m, Content content) {
        const auto s = at(m.stream);
        if (!s) return;
        const std::lock_guard calls{s->mutex};
        if (!s->moves || s->direction != a::Direction::input || content.size() % s->format.frame_bytes() != 0) return;
        s->sent = m.position + static_cast<std::uint32_t>(content.size() / s->format.frame_bytes());
        s->moves->recorded(content, s->heard.delay + static_cast<std::uint32_t>(s->way * s->format.rate / kSecond));
    }
    void hear(const a::Closed& c, Content) {
        if (const auto s = at(c.stream)) fails(*s, c.reason);
        const std::lock_guard held{mutex_};
        all_.erase(c.stream);
    }
    void hear(const provider::Ended& e, Content) { ends(e.reason); }
    template <class M> void hear(const M&, Content) {}

    static void fails(One& s, const std::string& why) {
        const std::lock_guard calls{s.mutex};
        if (s.moves) s.moves->fails(why);
    }
    // Everything there is, is unplugged (§3.15).
    void ends(const std::string& why) {
        std::map<std::uint32_t, std::shared_ptr<One>> all;
        {
            const std::lock_guard held{mutex_};
            over_ = true, why_ = why;
            ends_.clear();
            all = std::exchange(all_, {});
        }
        line_->shut();
        for (const auto& s : all | std::views::values) fails(*s, why);
    }

    Bell                                          bell_;
    provider::Hello                               hello_;
    std::mutex                                    mutex_;
    std::map<std::uint32_t, a::Heard_at>          ends_;
    std::map<std::uint32_t, std::shared_ptr<One>> all_;
    std::uint32_t                                 next_ { 1 };
    bool                                          over_ { false };
    std::string                                   why_;
    Late                                          late_;      // of the thread below
    std::unique_ptr<Line>                         line_;
    std::jthread                                  moves_;     // last: it is gone before the rest
};

}  // namespace

std::expected<std::unique_ptr<audio::Backend>, std::string> sounds(std::shared_ptr<Way> way, std::chrono::nanoseconds most) {
    auto made = std::make_unique<Near>(std::move(way));
    return made->meets(most).transform([&]() -> std::unique_ptr<audio::Backend> { return std::move(made); });
}

}  // namespace openhal::far
