// openhal.audio.mix: many streams, each of a form of its own, on one endpoint that takes one form: for a system that has a
// sound device and nobody who shares it out. Everything between is floats at the endpoint's rate.
export module openhal.audio.mix;

import std;
export import openhal.audio.provider;

export namespace openhal::audio {

// From one rate to another, by a windowed sinc that is as wide as the lower of the two asks. Where nothing changes nothing is done.
class Resampler {
public:
    Resampler(std::uint32_t from, std::uint32_t to, std::uint32_t channels);
    // How many frames have to be given before so many can be taken.
    std::size_t lacks(std::size_t out) const;
    void give(std::span<const float> frames);
    void take(std::span<float> frames);       // those `lacks` answers 0 for
    std::size_t there() const;                // frames that can be taken
    std::size_t behind() const { return same_ ? 0 : side_; }    // frames given that are not in what was taken

private:
    static constexpr std::size_t kPlaces = 256;    // between two frames, and what is between two places is drawn from both
    std::uint32_t      from_, to_, channels_;
    bool               same_;
    std::size_t        side_ { 0 };                // frames to each side
    std::vector<float> table_;                     // kPlaces + 1 rows of 2 * side_
    std::deque<float>  held_;                      // the frames around the next one
    std::size_t        at_ { 0 };                  // that one's, in `held_`
    std::uint32_t      part_ { 0 };                // and how far beyond it, of `to_`
};

// Between two numbers of channels: each is heard where it was, or as near to it as there is one.
void spread(std::span<const float> in, std::uint32_t from, std::span<float> out, std::uint32_t to);

// One endpoint's streams; it has one to eight channels. The endpoint's thread calls `play` or `recorded`; streams come and go on any other.
class Mixer {
public:
    Mixer(Direction direction, std::uint32_t rate, std::uint32_t channels) : direction_{direction}, rate_{rate}, channels_{channels} {}
    // It is there until what this gives is let go, and is called no more after that.
    static std::shared_ptr<void> add(const std::shared_ptr<Mixer>& mixer, const Format& format, std::shared_ptr<Moves> moves);
    std::uint32_t rate() const { return rate_; }
    std::uint32_t channels() const { return channels_; }

    // The sum of all, within -1 and 1; `delay` in the endpoint's frames, as of `Moves`.
    void play(std::span<float> into, std::uint32_t delay);
    void recorded(std::span<const float> from, std::uint32_t delay);
    // Of `Moves`, for all of them and in the endpoint's frames: the least of each holds.
    std::uint32_t may_lie();
    std::uint32_t there();
    // For all there are, and for those that still come.
    void fails(const std::string& reason);
    bool failed();

private:
    std::uint32_t least(std::uint32_t (Moves::*of)() const);
    struct Voice {
        Format                 format;
        std::shared_ptr<Moves> moves;
        Resampler              rates;
        std::vector<std::byte> bytes;
        std::vector<float>     own, spread, out;
    };
    Direction                         direction_;
    std::uint32_t                     rate_, channels_;
    std::mutex                        mutex_;
    std::list<std::unique_ptr<Voice>> voices_;
    std::optional<std::string>        failed_;
};

}  // namespace openhal::audio

module :private;

namespace openhal::audio {

namespace {

constexpr double kPi = std::numbers::pi;

void floats(std::span<const std::byte> bytes, Sample sample, std::vector<float>& out) {
    if (sample == Sample::float32) {
        out.resize(bytes.size() / 4);
        std::memcpy(out.data(), bytes.data(), out.size() * 4);
        for (auto& v : out) v = std::isfinite(v) ? v : 0.f;
        return;
    }
    out.resize(bytes.size() / 2);
    for (std::size_t i = 0; i < out.size(); ++i) {
        std::int16_t v;
        std::memcpy(&v, bytes.data() + 2 * i, 2);
        out[i] = static_cast<float>(v) / 32768.f;
    }
}

void bytes_of(std::span<const float> frames, Sample sample, std::vector<std::byte>& out) {
    if (sample == Sample::float32) {
        out.resize(frames.size() * 4);
        std::memcpy(out.data(), frames.data(), out.size());
        return;
    }
    out.resize(frames.size() * 2);
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto v = static_cast<std::int16_t>(std::lround(std::clamp(frames[i], -1.f, 1.f) * 32767.f));
        std::memcpy(out.data() + 2 * i, &v, 2);
    }
}

}  // namespace

Resampler::Resampler(std::uint32_t from, std::uint32_t to, std::uint32_t channels) : from_{from}, to_{to}, channels_{channels}, same_{from == to} {
    if (same_) return;
    const double passes = std::min(1.0, double(to) / from) * 0.94;    // of what the lower rate can hold
    side_ = static_cast<std::size_t>(std::ceil(16 / std::min(1.0, double(to) / from)));
    table_.resize((kPlaces + 1) * 2 * side_);
    for (std::size_t place = 0; place <= kPlaces; ++place) {
        double sum = 0;
        for (std::size_t i = 0; i < 2 * side_; ++i) {
            const double x = double(i) - double(side_ - 1) - double(place) / kPlaces, t = x / double(side_);
            const double window = std::abs(t) >= 1 ? 0 : 0.42 + 0.5 * std::cos(kPi * t) + 0.08 * std::cos(2 * kPi * t);
            const double y = x == 0 ? passes : std::sin(kPi * passes * x) / (kPi * x);
            table_[place * 2 * side_ + i] = static_cast<float>(y * window);
            sum += y * window;
        }
        for (std::size_t i = 0; i < 2 * side_; ++i) table_[place * 2 * side_ + i] /= static_cast<float>(sum);
    }
    held_.resize((side_ - 1) * channels_, 0.f);
    at_ = side_ - 1;
}

std::size_t Resampler::lacks(std::size_t out) const {
    const auto held = held_.size() / channels_;
    const auto last = same_ ? out : out == 0 ? 0 : at_ + (part_ + (std::uint64_t{out} - 1) * from_) / to_ + side_ + 1;
    return last > held ? last - held : 0;
}

std::size_t Resampler::there() const {
    const auto held = held_.size() / channels_;
    if (same_) return held;
    if (held < at_ + side_ + 1) return 0;
    // The most `out` with part + (out - 1) * from < (held - at - side) * to.
    return ((held - at_ - side_) * std::uint64_t{to_} - part_ - 1) / from_ + 1;
}

void Resampler::give(std::span<const float> frames) { held_.insert(held_.end(), frames.begin(), frames.end()); }

void Resampler::take(std::span<float> frames) {
    if (same_) {
        std::copy_n(held_.begin(), frames.size(), frames.begin());
        held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(frames.size()));
        return;
    }
    const auto width = 2 * side_;
    for (std::size_t o = 0; o < frames.size(); o += channels_) {
        const auto   place = std::uint64_t{part_} * kPlaces;
        const auto*  row   = &table_[static_cast<std::size_t>(place / to_) * width];
        const float  rest  = static_cast<float>(place % to_) / static_cast<float>(to_);
        const auto   first = (at_ + 1 - side_) * channels_;
        for (std::uint32_t c = 0; c < channels_; ++c) {
            float sum = 0;
            for (std::size_t i = 0; i < width; ++i) sum += held_[first + i * channels_ + c] * (row[i] + rest * (row[i + width] - row[i]));
            frames[o + c] = sum;
        }
        const auto next = std::uint64_t{part_} + from_;
        at_ += next / to_, part_ = static_cast<std::uint32_t>(next % to_);
    }
    const auto gone = std::min(at_ + 1 - side_, held_.size() / channels_);
    held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(gone * channels_));
    at_ -= gone;
}

void spread(std::span<const float> in, std::uint32_t from, std::span<float> out, std::uint32_t to) {
    if (from == to) return void(std::ranges::copy(in, out.begin()));
    const auto frames = in.size() / from;
    // What the left and the right of two hear of each.
    std::array<std::array<float, 2>, 8> front{};
    std::array<float, 2>                all{};
    for (std::uint32_t c = 0; c < from; ++c) {
        switch (positions(from)[c]) {
            case Position::one: front[c] = {1, 1}; break;
            case Position::left: front[c] = {1, 0}; break;
            case Position::right: front[c] = {0, 1}; break;
            case Position::centre: front[c] = {.707f, .707f}; break;
            case Position::low: case Position::back_centre: front[c] = {.5f, .5f}; break;
            case Position::back_left: case Position::side_left: front[c] = {.707f, 0}; break;
            case Position::back_right: case Position::side_right: front[c] = {0, .707f}; break;
        }
        all[0] += front[c][0], all[1] += front[c][1];
    }
    for (std::size_t f = 0; f < frames; ++f) {
        const auto* a = &in[f * from];
        auto* const b = &out[f * to];
        float left = 0, right = 0;
        for (std::uint32_t c = 0; c < from; ++c) left += a[c] * front[c][0] / all[0], right += a[c] * front[c][1] / all[1];
        if (to == 1) b[0] = (left + right) / 2;
        else if (to == 2 || from == 1) std::fill_n(b, to, 0.f), b[0] = left, b[1] = right;
        else {
            // Each where it is heard; one that is nowhere there goes to the front.
            std::fill_n(b, to, 0.f);
            const auto there = positions(to);
            for (std::uint32_t c = 0; c < from; ++c) {
                const auto at = std::ranges::find(there, positions(from)[c]);
                if (at != there.end()) b[at - there.begin()] += a[c];
                else b[0] += a[c] * front[c][0], b[1] += a[c] * front[c][1];
            }
        }
    }
}

std::shared_ptr<void> Mixer::add(const std::shared_ptr<Mixer>& mixer, const Format& format, std::shared_ptr<Moves> moves) {
    const bool plays = mixer->direction_ == Direction::output;
    auto voice = std::unique_ptr<Voice>(new Voice{format, std::move(moves), Resampler{plays ? format.rate : mixer->rate_, plays ? mixer->rate_ : format.rate, format.channels}, {}, {}, {}, {}});
    auto* const one = voice.get();
    {
        const std::lock_guard held{mixer->mutex_};
        if (mixer->failed_) one->moves->fails(*mixer->failed_);
        mixer->voices_.push_back(std::move(voice));
    }
    return std::shared_ptr<void>(one, [mixer](void* gone) {
        std::unique_ptr<Voice> last;    // beyond the lock: what it holds ends there
        const std::lock_guard  held{mixer->mutex_};
        for (auto at = mixer->voices_.begin(); at != mixer->voices_.end(); ++at)
            if (at->get() == gone) {
                last = std::move(*at);
                mixer->voices_.erase(at);
                break;
            }
    });
}

void Mixer::play(std::span<float> into, std::uint32_t delay) {
    std::ranges::fill(into, 0.f);
    const auto frames = into.size() / channels_;
    const std::lock_guard held{mutex_};
    for (const auto& v : voices_) {
        if (const auto lacks = v->rates.lacks(frames)) {
            v->bytes.resize(lacks * v->format.frame_bytes());
            v->moves->play(v->bytes, static_cast<std::uint32_t>(std::uint64_t{delay} * v->format.rate / rate_ + v->rates.behind()));
            floats(v->bytes, v->format.sample, v->own);
            v->rates.give(v->own);
        }
        v->out.resize(frames * v->format.channels);
        v->rates.take(v->out);
        v->spread.resize(into.size());
        spread(v->out, v->format.channels, v->spread, channels_);
        for (std::size_t i = 0; i < into.size(); ++i) into[i] += v->spread[i];
    }
    for (auto& s : into) s = std::clamp(s, -1.f, 1.f);
}

void Mixer::recorded(std::span<const float> from, std::uint32_t delay) {
    const auto frames = from.size() / channels_;
    const std::lock_guard held{mutex_};
    for (const auto& v : voices_) {
        v->spread.resize(frames * v->format.channels);
        spread(from, channels_, v->spread, v->format.channels);
        v->rates.give(v->spread);
        v->out.resize(v->rates.there() * v->format.channels);
        if (v->out.empty()) continue;
        v->rates.take(v->out);
        bytes_of(v->out, v->format.sample, v->bytes);
        v->moves->recorded(v->bytes, static_cast<std::uint32_t>((std::uint64_t{delay} + v->rates.behind()) * v->format.rate / rate_));
    }
}

std::uint32_t Mixer::least(std::uint32_t (Moves::*of)() const) {
    const std::lock_guard held{mutex_};
    std::uint64_t out = rate_;    // a second, where nobody is
    for (const auto& v : voices_) out = std::min(out, std::uint64_t{((*v->moves).*of)()} * rate_ / v->format.rate);
    return static_cast<std::uint32_t>(out);
}
std::uint32_t Mixer::may_lie() { return least(&Moves::may_lie); }
std::uint32_t Mixer::there() { return least(&Moves::there); }

void Mixer::fails(const std::string& reason) {
    const std::lock_guard held{mutex_};
    if (!failed_) failed_ = reason;
    for (const auto& v : voices_) v->moves->fails(reason);
}

bool Mixer::failed() {
    const std::lock_guard held{mutex_};
    return failed_.has_value();
}

}  // namespace openhal::audio
