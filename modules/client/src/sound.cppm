// openhal.client.sound: a program's side of a provider of sound (openhal §5): the endpoints there are, and streams that are
// written to or read from as files are, by any thread.
export module openhal.client.sound;

import std;
export import openhal.audio;
export import openhal.client.user;

export namespace openhal::client {

class Stream;

class Sound : public User, public std::enable_shared_from_this<Sound> {
public:
    // The provider OPENHAL_AUDIO names, or `openhal-audio` (§3.5).
    static std::expected<std::shared_ptr<Sound>, std::string> open(std::span<const std::string> words = {});
    static std::expected<std::shared_ptr<Sound>, std::string> at(link::Provider provider);
    ~Sound() { leave(); }

    struct End {
        openhal::Device device;
        audio::Endpoint is;
    };
    std::vector<End> endpoints() const;

    struct Wish {
        audio::Direction direction { audio::Direction::output };
        audio::Format    format;
        std::uint32_t    frames { 4096 };       // what is held between the two, a power of two: more of it bears more delay
        std::optional<std::chrono::nanoseconds> latency {};    // as `Stream::latency`, from the start; none: by `frames`
        std::uint32_t    device { 0 };          // an endpoint's number; 0: the default one, wherever it moves
    };
    // It does not run yet.
    std::expected<std::shared_ptr<Stream>, std::string> stream(const Wish& wish);
    bool say(const audio::Message& message) { return post(audio::encode(message)); }

private:
    friend class Stream;
    explicit Sound(link::Provider provider) : User{std::move(provider), [this] { hear(); }} {}
    void hear();

    mutable std::mutex                                  mutex_;
    std::condition_variable                             changed_;
    bool                                                met_ { false };
    std::map<std::uint32_t, End>                        ends_;
    std::map<std::uint32_t, std::optional<std::string>> streams_;    // why one is closed
    std::uint32_t                                       next_ { 1 };
};

class Stream {
public:
    ~Stream();
    const Sound::Wish& is() const { return wish_; }

    bool start();
    bool stop();
    bool volume(float level, bool muted = false);
    // How long what was given may lie at the provider before it is heard, or what was heard before it is here, beside what waits between the two
    // (openhal §5.8): 0, as little as can be kept up; much, where nobody waits for it, and the computer wakes the less for it. At any time. False where
    // the provider lets nobody say so: it goes by `frames` then.
    bool latency(std::chrono::nanoseconds most);
    // Whole frames, as many as there is room for, or as there are; how many.
    std::uint32_t put(std::span<const std::byte> sound) { return ring_.put(sound); }
    std::uint32_t take(std::span<std::byte> sound) { return ring_.take(sound); }
    // Waits until so many can be put or taken; false when that is not so in time, or never will be.
    bool wait(std::uint32_t frames, std::chrono::nanoseconds most);
    // Waits until all that was put was given to be heard.
    bool drained(std::chrono::nanoseconds most) { return wait(wish_.frames, most); }
    // How long until what is put now is heard, or since what is taken now was.
    std::chrono::nanoseconds delay() const;
    std::uint32_t lacked() const { return ring_.lacked(); }
    // What was put and is not taken by the provider yet, or what it has put and nobody has taken: frames.
    std::uint32_t under_way() const { return ring_.there(); }
    // Why it goes on no more, if it does not.
    std::optional<std::string> closed() const;

private:
    friend class Sound;
    Stream(std::shared_ptr<Sound> of, std::uint32_t number, const Sound::Wish& wish, std::shared_ptr<Memory> memory)
        : of_{std::move(of)}, number_{number}, wish_{wish}, memory_{std::move(memory)}, ring_{memory_->bytes(), wish.format, wish.frames} {}
    bool ready(std::uint32_t frames) const { return (wish_.direction == audio::Direction::output ? ring_.room() : ring_.there()) >= frames; }

    std::shared_ptr<Sound>  of_;
    std::uint32_t           number_;
    Sound::Wish             wish_;
    std::shared_ptr<Memory> memory_;
    audio::Ring             ring_;
};

}  // namespace openhal::client

module :private;

namespace openhal::client {

std::expected<std::shared_ptr<Sound>, std::string> Sound::open(std::span<const std::string> words) {
    return link::reach("OPENHAL_AUDIO", "openhal-audio", words).and_then([](link::Provider provider) { return at(std::move(provider)); });
}

std::expected<std::shared_ptr<Sound>, std::string> Sound::at(link::Provider provider) {
    std::shared_ptr<Sound> made{new Sound{std::move(provider)}};
    if (auto met = made->meet(); !met) return std::unexpected(met.error());
    {
        const std::lock_guard held{made->mutex_};
        made->met_ = true;
    }
    made->hear();
    return made;
}

// On the thread that receives, but for what came before the hello was taken.
void Sound::hear() {
    {
        const std::lock_guard held{mutex_};
        if (!met_) return;
        while (const auto received = heard(std::chrono::nanoseconds{0})) {
            const auto message = audio::decode(received->bytes);
            if (!message) continue;
            if (const auto* m = std::get_if<provider::There>(&*message)) ends_[m->number].device = m->device;
            else if (const auto* m = std::get_if<provider::Gone>(&*message)) ends_.erase(m->number);
            else if (const auto* m = std::get_if<audio::Endpoint>(&*message)) ends_[m->device].is = *m;
            else if (const auto* m = std::get_if<audio::Closed>(&*message); m && streams_.contains(m->stream)) streams_[m->stream] = m->reason;
        }
    }
    changed_.notify_all();
}

std::vector<Sound::End> Sound::endpoints() const {
    const std::lock_guard held{mutex_};
    // One that is there without its form is one of which the provider is still telling.
    return ends_ | std::views::values | std::views::filter([](const End& e) { return e.is.device != 0; }) | std::ranges::to<std::vector>();
}

std::expected<std::shared_ptr<Stream>, std::string> Sound::stream(const Wish& wish) {
    if (!wish.format.taken() || !audio::holds(wish.frames)) return std::unexpected("there is no stream of this form");
    auto memory = Memory::share(shared_from_this(), audio::ring_bytes(wish.format, wish.frames));
    if (!memory) return std::unexpected(memory.error());
    const std::lock_guard held{mutex_};
    const auto number = next_++;
    const auto id     = (*memory)->id();
    if (!say(audio::Open{number, wish.direction, wish.format, wish.frames, id, 0, wish.device})) return std::unexpected("the provider is gone");
    streams_.emplace(number, std::nullopt);
    auto made = std::shared_ptr<Stream>(new Stream{shared_from_this(), number, wish, *std::move(memory)});
    if (wish.latency) made->latency(*wish.latency);
    return made;
}

Stream::~Stream() {
    of_->say(audio::Close{number_});
    const std::lock_guard held{of_->mutex_};
    of_->streams_.erase(number_);
}

bool Stream::start() { return of_->say(audio::Start{number_}); }
bool Stream::stop() { return of_->say(audio::Stop{number_}); }
bool Stream::volume(float level, bool muted) { return of_->say(audio::Volume{number_, static_cast<std::uint32_t>(std::clamp(level, 0.f, 1.f) * 65536), muted}); }

bool Stream::latency(std::chrono::nanoseconds most) {
    return of_->does(audio::part::latency) && of_->say(audio::Latency{number_, static_cast<std::uint64_t>(std::max<std::int64_t>(most.count(), 0))});
}

bool Stream::wait(std::uint32_t frames, std::chrono::nanoseconds most) {
    if (frames > wish_.frames) return false;
    if (ready(frames)) return true;
    // Where the provider's counter is when that holds.
    of_->say(audio::Tell{number_, wish_.direction == audio::Direction::output ? ring_.written() + frames - wish_.frames : ring_.read() + frames});
    std::unique_lock held{of_->mutex_};
    of_->changed_.wait_for(held, most, [&] { return ready(frames) || of_->streams_[number_] || of_->over(); });
    return ready(frames);
}

std::chrono::nanoseconds Stream::delay() const {
    const auto [behind, when] = ring_.delay();
    const auto held = std::chrono::nanoseconds{(std::uint64_t{ring_.there()} + behind) * 1'000'000'000 / wish_.format.rate};
    if (when == 0) return held;
    const auto passed = std::chrono::steady_clock::now().time_since_epoch() - std::chrono::nanoseconds{when};
    if (wish_.direction == audio::Direction::input) return held + passed;
    return std::max(held - passed, std::chrono::nanoseconds{0});
}

std::optional<std::string> Stream::closed() const {
    const std::lock_guard held{of_->mutex_};
    const auto& why = of_->streams_[number_];
    return why ? why : of_->over() ? std::optional<std::string>{"the provider is gone"} : std::nullopt;
}

}  // namespace openhal::client
