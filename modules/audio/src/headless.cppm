// openhal.audio.headless: sound that nobody hears, at the pace it would be heard, and that is kept for whoever asks; and what
// is recorded there, as it is given. Over openkal alone.
export module openhal.audio.headless;

import std;
export import openhal.audio.provider;

export namespace openhal::audio {

class Headless final : public Backend {
public:
    struct Options {
        bool          records { true };
        std::uint32_t keeps { 480000 };                                                   // frames of what was played, at most
        // Fills whole frames of what is recorded: silence where there is none.
        std::function<void(std::span<std::byte> into, const Format& format)> records_what {};
    };
    Headless();
    explicit Headless(Options options);
    ~Headless() override;

    // What was played last, by the stream that began last; and its form.
    std::pair<std::vector<std::byte>, Format> played() const;
    // How often a stream asked for sound, or gave it: what a system would have had to wake for.
    std::uint64_t woke() const;
    // The output is taken away, and is there again.
    void has_an_output(bool has);

    std::vector<std::string> parts() const override;
    std::vector<Heard_at> endpoints() override;
    std::expected<std::shared_ptr<void>, std::string> open(Direction direction, const Format& format, const std::string& endpoint, std::shared_ptr<Moves> moves) override;

private:
    struct State;
    std::shared_ptr<State> s_;
};

}  // namespace openhal::audio

module :private;

namespace openhal::audio {

struct Headless::State {
    Options                options;
    mutable std::mutex     mutex;
    bool                   output { true };
    std::vector<std::byte> played;
    Format                 format;
    std::atomic<std::uint64_t> woke { 0 };
};

Headless::Headless() : Headless(Options{}) {}
Headless::Headless(Options options) : s_{std::make_shared<State>()} { s_->options = std::move(options); }
Headless::~Headless() = default;

std::pair<std::vector<std::byte>, Format> Headless::played() const {
    const std::lock_guard held{s_->mutex};
    return {s_->played, s_->format};
}
std::uint64_t Headless::woke() const { return s_->woke; }
void Headless::has_an_output(bool has) {
    const std::lock_guard held{s_->mutex};
    s_->output = has;
}

std::vector<std::string> Headless::parts() const {
    std::vector<std::string> out{std::string(part::play), std::string(part::latency)};
    if (s_->options.records) out.emplace_back(part::record);
    return out;
}

std::vector<Heard_at> Headless::endpoints() {
    const std::lock_guard held{s_->mutex};
    std::vector<Heard_at> out;
    if (s_->output) out.push_back({{.kind = Kind::AudioOutput, .id = "nobody", .name = "nobody's ears"}, true, 48000, 2});
    if (s_->options.records) out.push_back({{.kind = Kind::AudioInput, .id = "nothing", .name = "what is given"}, true, 48000, 2});
    return out;
}

std::expected<std::shared_ptr<void>, std::string> Headless::open(Direction direction, const Format& format, const std::string&, std::shared_ptr<Moves> moves) {
    {
        const std::lock_guard held{s_->mutex};
        if (direction == Direction::output && !s_->output) return std::unexpected("there is no output");
        if (direction == Direction::output) s_->played.clear(), s_->format = format;
    }
    return std::make_shared<std::jthread>([state = s_, direction, format, moves = std::move(moves)](std::stop_token over) {
        std::vector<std::byte> piece;
        for (auto next = std::chrono::steady_clock::now(); !over.stop_requested();) {
            // As much at once as may lie here, for it wakes once for each; of an output no more than there is, but for what it cannot do without.
            auto frames = std::max(moves->may_lie(), format.rate / 400);
            if (direction == Direction::output) frames = std::clamp(moves->there(), std::min(frames, format.rate / 100), frames);
            piece.resize(frames * format.frame_bytes()), ++state->woke;
            if (direction == Direction::output) {
                const std::lock_guard held{state->mutex};    // what was taken is heard at once: nobody finds a time between the two
                moves->play(piece, 0);
                state->played.insert(state->played.end(), piece.begin(), piece.end());
                if (const auto most = std::size_t{state->options.keeps} * format.frame_bytes(); state->played.size() > most)
                    state->played.erase(state->played.begin(), state->played.end() - static_cast<std::ptrdiff_t>(most));
            } else {
                std::ranges::fill(piece, std::byte{0});
                if (state->options.records_what) state->options.records_what(piece, format);
                moves->recorded(piece, 0);
            }
            std::this_thread::sleep_until(next += std::chrono::nanoseconds{std::uint64_t{frames} * 1'000'000'000 / format.rate});
        }
    });
}

}  // namespace openhal::audio
