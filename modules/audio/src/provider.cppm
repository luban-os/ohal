// openhal.audio.provider: a provider of sound (openhal §5), but for what plays and records it: that is a `Backend`, one for
// each way to have sound. The conversation with the user, the rings and what is asked of them are here.
export module openhal.audio.provider;

import std;
export import openhal.audio;
export import openhal.link;

export namespace openhal::audio {

// A stream as a backend moves it, on a thread of the backend's and at the pace of what is heard.
class Moves {
public:
    virtual ~Moves() = default;
    // The next frames to be played, whole ones: all of `into`, silence where there is none. `delay`: how many given before are not heard yet.
    virtual void play(std::span<std::byte> into, std::uint32_t delay) = 0;
    // The next that were recorded; `delay`: how long ago the last of them was, in frames.
    virtual void recorded(std::span<const std::byte> from, std::uint32_t delay) = 0;
    // It does not go on.
    virtual void fails(std::string reason) = 0;
    // How many frames may lie with the backend, beside those in the ring: by the time its user said (openhal §5.8), or by the ring's room, for who would be
    // heard soon has chosen little of it. It may be other at every call. A backend that cannot keep to it has more, and `delay` says how many.
    virtual std::uint32_t may_lie() const = 0;
    // Of an output: the frames there are to be played now.
    virtual std::uint32_t there() const = 0;
};

struct Heard_at {
    openhal::Device device;
    bool            is_default { false };
    std::uint32_t   rate { 0 }, channels { 0 };
    bool operator==(const Heard_at& o) const { return device.id == o.device.id && is_default == o.is_default && rate == o.rate && channels == o.channels; }
};

class Backend {
public:
    virtual ~Backend() = default;
    virtual std::vector<std::string> parts() const = 0;
    // The endpoints there are now, asked for now and then.
    virtual std::vector<Heard_at> endpoints() = 0;
    // `moves` is called until what this gives is let go, and not after. `endpoint`: its id, or nothing for the default one.
    virtual std::expected<std::shared_ptr<void>, std::string> open(Direction direction, const Format& format, const std::string& endpoint, std::shared_ptr<Moves> moves) = 0;
};

// The conversation with one user, until either side ends it. `parts`: those of the backend's that were given; none: all.
void serve(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> parts = {});
void refuse(link::End& end, std::vector<std::string> reasons);    // in the place of a hello

}  // namespace openhal::audio

module :private;

import openhal.link.talk;

namespace openhal::audio {

using link::Bell, link::Misfit, link::now;

namespace {

class Stream final : public Moves {
public:
    Stream(Open as, std::string at, std::shared_ptr<link::Shared> memory, std::shared_ptr<Bell> bell)
        : open{as}, endpoint{std::move(at)}, memory_{std::move(memory)},
          ring_{memory_->bytes().subspan(static_cast<std::size_t>(as.offset)), as.format, as.frames}, bell_{std::move(bell)} {}

    void play(std::span<std::byte> into, std::uint32_t delay) override {
        const auto frames = static_cast<std::uint32_t>(into.size() / open.format.frame_bytes());
        const auto taken  = ring_.take(into);
        const auto sound  = into.first(taken * open.format.frame_bytes());
        std::ranges::fill(into.subspan(sound.size()), std::byte{0});
        if (taken < frames) ring_.lack(frames - taken);
        loud(sound);
        ring_.stands(delay + frames, now());
        reached();
    }
    void recorded(std::span<const std::byte> from, std::uint32_t delay) override {
        std::vector<std::byte> own;
        if (level_ != 65536) own.assign(from.begin(), from.end()), loud(own), from = own;
        const auto frames = static_cast<std::uint32_t>(from.size() / open.format.frame_bytes());
        const auto put    = ring_.put(from);
        if (put < frames) ring_.lack(frames - put);
        ring_.stands(delay, now());
        reached();
    }
    void fails(std::string reason) override {
        {
            const std::lock_guard held{mutex_};
            if (!failed_) failed_ = std::move(reason);
        }
        bell_->ring();
    }
    std::uint32_t may_lie() const override {
        const bool output = open.direction == Direction::output;
        if (const std::uint64_t most = most_; most != kUnsaid) {
            // No more of an input than what finds room as it comes, all at once.
            const auto frames = static_cast<std::uint32_t>(std::min<std::uint64_t>(most, 500'000'000) * open.format.rate / 1'000'000'000);
            return output ? frames : std::min(frames, open.frames / 2);
        }
        return std::min(open.frames / 4, open.format.rate / (output ? 25 : 100));
    }
    std::uint32_t there() const override { return ring_.there(); }

    void latency(const Latency& l) { most_ = std::min(l.most, kUnsaid - 1); }
    void volume(const Volume& v) { level_ = v.muted ? 0 : std::min(v.level, 65536u); }
    void tell(std::uint32_t position) {
        const std::lock_guard held{mutex_};
        asked_.push_back(position);
    }
    // The positions asked for that the counter has come to, each once.
    std::vector<std::uint32_t> told() {
        const auto at = counter();
        std::vector<std::uint32_t> out;
        const std::lock_guard held{mutex_};
        std::erase_if(asked_, [&](std::uint32_t p) { return audio::reached(at, p) && (out.push_back(p), true); });
        return out;
    }
    std::optional<std::string> failed() {
        const std::lock_guard held{mutex_};
        return failed_;
    }

    Open                  open;
    std::string           endpoint;
    std::shared_ptr<void> runs;    // the backend's, while it does

private:
    static constexpr std::uint64_t kUnsaid = ~std::uint64_t{0};
    std::uint32_t counter() const { return open.direction == Direction::output ? ring_.read() : ring_.written(); }
    void reached() {
        const auto at = counter();
        {
            const std::lock_guard held{mutex_};
            if (std::ranges::none_of(asked_, [&](std::uint32_t p) { return audio::reached(at, p); })) return;
        }
        bell_->ring();
    }
    void loud(std::span<std::byte> sound) const {
        const std::uint32_t level = level_;
        if (level == 65536) return;
        const auto each = [&]<class T>(T) {
            for (std::size_t i = 0; i + sizeof(T) <= sound.size(); i += sizeof(T)) {
                T v;
                std::memcpy(&v, sound.data() + i, sizeof v);
                if constexpr (std::is_floating_point_v<T>) v *= static_cast<float>(level) / 65536.f;
                else v = static_cast<T>(std::int64_t{v} * level / 65536);
                std::memcpy(sound.data() + i, &v, sizeof v);
            }
        };
        open.format.sample == Sample::float32 ? each(float{}) : each(std::int16_t{});
    }

    std::shared_ptr<link::Shared> memory_;
    Ring                          ring_;
    std::shared_ptr<Bell>         bell_;
    std::atomic<std::uint32_t>    level_ { 65536 };
    std::atomic<std::uint64_t>    most_ { kUnsaid };    // nanoseconds
    std::mutex                    mutex_;
    std::vector<std::uint32_t>    asked_;
    std::optional<std::string>    failed_;
};

class Conversation {
public:
    Conversation(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> given)
        : end_{end}, backend_{backend}, parts_{backend.parts(), given}, bell_{std::make_shared<Bell>()}, inbox_{std::move(end), bell_} {}

    void run() {
        say(link::hello({kInterface}, parts_));
        for (auto looked = std::chrono::steady_clock::time_point::min(); !over_;) {
            if (const auto now = std::chrono::steady_clock::now(); looked == std::chrono::steady_clock::time_point::min() || now - looked > std::chrono::milliseconds{700}) look(), looked = now;
            while (!over_) {
                auto received = inbox_.next();
                if (!received) break;
                hear(*received);
            }
            over_ = over_ || inbox_.over();
            std::vector<std::uint32_t> ended;
            for (auto& [id, s] : streams_) {
                for (const auto position : s->told()) say(Reached{id, position});
                if (const auto why = s->failed()) say(Closed{id, *why}), ended.push_back(id);
            }
            for (const auto id : ended) streams_.erase(id);
            if (!over_) bell_->wait(now() + 750'000'000);
        }
    }

private:
    void say(const Message& message) {
        if (!end_->send(encode(message))) over_ = true;
    }

    // What there is, against what was told.
    void look() {
        auto now = backend_.endpoints();
        std::erase_if(now, [&](const Heard_at& e) { return !parts_.states(e.device.kind == Kind::AudioInput ? part::record : part::play); });
        for (auto at = there_.begin(); at != there_.end();) {
            if (std::ranges::contains(now, at->second.device.id, [](const Heard_at& e) { return e.device.id; })) { ++at; continue; }
            say(provider::Gone{at->first, "it was taken away"});
            at = there_.erase(at);
        }
        for (const auto& e : now) {
            auto known = std::ranges::find_if(there_, [&](const auto& t) { return t.second.device.id == e.device.id; });
            if (known != there_.end() && known->second == e) continue;
            const auto number = known == there_.end() ? next_++ : known->first;
            if (known == there_.end()) say(provider::There{number, e.device});
            there_.insert_or_assign(number, e);
            say(Endpoint{number, e.is_default, e.rate, e.channels});
        }
    }

    void hear(link::Received& received) {
        try {
            const auto message = decode(received.bytes);
            if (!message) throw Misfit{message.error()};
            if (handles_of(*message) != received.handles.size()) throw Misfit{"a message came with another number of handles than it says"};
            std::visit([&]<class M>(const M& m) {
                if constexpr (requires { take(m, received.handles); }) take(m, received.handles);
                else if constexpr (requires { take(m); }) take(m);
                else throw Misfit{"a user says no such message"};
            }, *message);
        } catch (const Misfit& misfit) {
            say(provider::Ended{misfit.reason});
            over_ = true;
        }
    }

    void take(const provider::Memory& m, std::vector<link::Held>& handles) { memories_.take(m, handles, link::Memories::Use::writes); }
    void take(const provider::Forget& f) { memories_.forget(f); }
    void take(const Open& o) {
        if (streams_.contains(o.stream)) throw Misfit{std::format("a stream has the number {} already", o.stream)};
        const auto no = [&](std::string why) { say(Closed{o.stream, std::move(why)}); };
        if (!parts_.states(o.direction == Direction::output ? part::play : part::record)) return no(o.direction == Direction::output ? "playing was not given" : "recording was not given");
        if (!o.format.taken()) return no("no stream is of this rate, or of so many channels");
        if (!holds(o.frames) || o.frames < 64) return no("the room of a ring is a power of two, from 64 to 1048576");
        auto memory = memories_.at(o.memory);
        const auto bytes = ring_bytes(o.format, o.frames), all = memory->bytes().size();
        if (o.offset % kHead != 0 || o.offset > all || bytes > all - o.offset) throw Misfit{std::format("a ring does not lie within memory {}", o.memory)};
        std::string endpoint;
        if (o.device != 0) {
            const auto at = there_.find(o.device);
            if (at == there_.end()) return no("the endpoint is not there");
            if ((at->second.device.kind == Kind::AudioInput) != (o.direction == Direction::input)) return no("the endpoint is of the other direction");
            endpoint = at->second.device.id;
        }
        if (streams_.size() >= 64) return no("there are too many streams");
        streams_.emplace(o.stream, std::make_shared<Stream>(o, std::move(endpoint), std::move(memory), bell_));
    }
    void take(const Start& m) {
        const auto s = stream(m.stream);
        if (!s || s->runs) return;
        auto runs = backend_.open(s->open.direction, s->open.format, s->endpoint, s);
        if (runs) s->runs = *std::move(runs);
        else s->fails(runs.error());
    }
    void take(const Stop& m) { if (const auto s = stream(m.stream)) s->runs.reset(); }
    void take(const Volume& m) { if (const auto s = stream(m.stream)) s->volume(m); }
    void take(const Latency& m) {
        if (!parts_.states(part::latency)) throw Misfit{"how soon it is heard is not the user's to say here"};
        if (const auto s = stream(m.stream)) s->latency(m);
    }
    void take(const Tell& m) {
        if (const auto s = stream(m.stream)) s->tell(m.position), bell_->ring();
    }
    void take(const Close& m) {
        if (const auto s = stream(m.stream)) s->runs.reset(), streams_.erase(m.stream);
    }
    // One that is closed meanwhile is no fault of the user's.
    std::shared_ptr<Stream> stream(std::uint32_t id) const {
        const auto at = streams_.find(id);
        return at == streams_.end() ? nullptr : at->second;
    }

    std::shared_ptr<link::End>                       end_;
    Backend&                                         backend_;
    link::Parts                                      parts_;
    link::Memories                                   memories_;
    std::map<std::uint32_t, Heard_at>                there_;
    std::uint32_t                                    next_ { 1 };
    // What a backend holds of a stream is let go with the stream here: `runs` first, and then nobody calls it.
    struct Let_go { std::map<std::uint32_t, std::shared_ptr<Stream>>& all; ~Let_go() { for (auto& [id, s] : all) s->runs.reset(); } };
    std::map<std::uint32_t, std::shared_ptr<Stream>> streams_;
    Let_go                                           at_the_end_ { streams_ };
    bool                                             over_ { false };
    std::shared_ptr<Bell>                            bell_;
    link::Inbox                                      inbox_;    // last: its thread is gone before the rest
};

}  // namespace

void serve(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> parts) { Conversation{std::move(end), backend, parts}.run(); }
void refuse(link::End& end, std::vector<std::string> reasons) { end.send(encode(provider::Refused{std::move(reasons)})); }

}  // namespace openhal::audio
