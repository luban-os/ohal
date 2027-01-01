// openhal.far.film: a part of a picture that changes as a whole again and again, as a film or a game does, goes as video (openhal §6.16 to
// §6.18). When that is so, and what both ends have of it, is found here; what goes over the stream is theirs.
export module openhal.far.film;

import std;
export import openhal.client.video;
export import openhal.far.picture;
import openhal.link.talk;

export namespace openhal::far {

// Who codes video here: the provider is started when it is asked for, on a thread of its own, for a graphics card takes its time.
using Codecs = std::function<std::expected<link::Provider, std::string>()>;
class Films {
public:
    // `ready` is called, from any thread, when there is one, and when it has said something.
    Films(Codecs codecs, std::function<void()> ready) : codecs_{std::move(codecs)}, ready_{std::move(ready)} {}
    void starts();
    std::shared_ptr<client::Video> video() const;
    // None any more: what it does not do now it is not asked for again.
    void gives_up();

private:
    Codecs                         codecs_;
    std::function<void()>          ready_;
    mutable std::mutex             mutex_;
    std::shared_ptr<client::Video> video_;
    std::jthread                   starts_;
};
// What both can, the first that hardware of this side does. A program does what is small; larger pictures where each lasts longer on the way
// as it is, `lasts` nanoseconds, than a program takes for it; and it decodes any, which is a third of the work.
inline constexpr std::array kForms{codec::form::hevc, codec::form::av1, codec::form::h264, codec::form::vp9};
bool does(const client::Video& video, codec::Way way, std::string_view form, std::uint32_t width, std::uint32_t height, std::uint64_t lasts = 0);

std::int64_t      area(const Rect& r);
std::optional<Rect> common(const Rect& a, const Rect& b);
std::vector<Rect> without(const Rect& all, const Rect& hole);    // what is left of it, in at most four

// Looks at what each picture cost, and says when a part of it is a film.
class Weighs {
public:
    // `lasts`: nanoseconds it is on the way.
    std::optional<Rect> weighs(std::uint64_t now, std::uint64_t bytes, std::uint64_t lasts, std::span<const Rect> changed, std::uint32_t width, std::uint32_t height);
    void forgets() { heavy_.clear(); }

private:
    struct One { std::uint64_t when; Rect all; };
    std::deque<One> heavy_;
};

// Looks now and then whether what goes as a film is one still: at one row of every sixteen, for a whole picture takes longer than it lasts.
class Looks {
public:
    using Row = std::function<bool(std::int32_t x, std::int32_t y, std::span<std::uint32_t> into)>;
    // How much of it is other than at the last look, from 0 to 1; 1 at the first. None: a row could not be read.
    std::optional<double> other(const Row& row, const Rect& at);
    void forgets() { kept_.clear(); }

private:
    std::vector<std::uint32_t> kept_, now_;
};

// One that goes: its pictures are encoded from where a program drew them.
class Goes {
public:
    static std::unique_ptr<Goes> begin(std::shared_ptr<client::Video> video, std::string_view form, const Rect& at, const codec::Pace& pace);
    const Rect        at;
    const std::string form;

    bool give(std::shared_ptr<client::Memory> memory, std::uint64_t offset, std::uint32_t stride);
    // Whether the encoder looks at the last one that was given, and at none before it.
    bool at_the_last() const { return coder_->read() + 1 >= last_; }
    struct Made { std::vector<std::byte> bytes; bool whole { false }; std::string failed; };
    std::optional<Made> made();
    void whole() { next_whole_ = true; }
    bool closed() const { return coder_->closed().has_value(); }
    void paced(const codec::Pace& pace);

private:
    Goes(std::shared_ptr<client::Coder> coder, std::string_view form, const Rect& at, const codec::Pace& pace) : at{at}, form{form}, coder_{std::move(coder)}, pace_{pace} {}
    std::shared_ptr<client::Coder>  coder_;
    std::deque<std::shared_ptr<client::Memory>> memories_; // of the pictures that are under way
    std::uint64_t                   last_ { 0 };
    codec::Pace                     pace_;
    bool                            next_whole_ { true };
};

// One that comes: its pictures, each where the decoder put it.
class Comes {
public:
    static std::expected<std::shared_ptr<Comes>, std::string> begin(std::shared_ptr<client::Video> video, std::string_view form, std::uint32_t width, std::uint32_t height);
    // A picture that stays as it is for as long as somebody has it.
    struct Seen {
        std::shared_ptr<Comes>     of;
        client::Coder::Place       place;
        ~Seen() { of->coder_->let_go(place); }
        std::span<const std::uint32_t> row(std::int32_t y) const { return {reinterpret_cast<const std::uint32_t*>(place.picture.data() + std::size_t{place.stride} * static_cast<std::uint32_t>(y)), place.stride / 4}; }
    };
    // False where there is no place yet.
    bool give(std::span<const std::byte> bytes);
    // The next one in their order, once it is there. The error says why it is none.
    std::optional<std::expected<std::shared_ptr<Seen>, std::string>> next();
    const client::Coder& coder() const { return *coder_; }
    bool closed() const { return coder_->closed().has_value(); }

private:
    explicit Comes(std::shared_ptr<client::Coder> coder) : coder_{std::move(coder)} {}
    std::shared_ptr<client::Coder> coder_;
    std::weak_ptr<Comes>           own_;
};

}  // namespace openhal::far

module :private;

namespace openhal::far {

namespace {
constexpr std::uint64_t kHeavy = 96u << 10, kWithin = 700'000'000;       // bytes of a picture, and nanoseconds in which three of them come
constexpr std::uint64_t kVeryHeavy = 1u << 20, kLong = 100'000'000, kSlowly = 3'000'000'000;    // of these, or of any that are on the way so long, two are enough
constexpr std::uint64_t kByAProgram = 20;    // nanoseconds a program takes for a pixel: a picture of 1920 by 1080 in 40 ms
constexpr std::int32_t  kLeastWide = 160, kLeastHigh = 96, kGrain = 16;
}  // namespace

void Films::starts() {
    const std::scoped_lock held{mutex_};
    if (!codecs_ || starts_.joinable()) return;
    starts_ = std::jthread{[this] {
        auto met = codecs_().and_then([&](link::Provider provider) { return client::Video::at(std::move(provider), ready_); });
        if (!met) return;
        {
            const std::scoped_lock held{mutex_};
            video_ = *std::move(met);
        }
        ready_();
    }};
}
std::shared_ptr<client::Video> Films::video() const {
    const std::scoped_lock held{mutex_};
    return video_ && !video_->ended() ? video_ : nullptr;
}
void Films::gives_up() {
    const std::scoped_lock held{mutex_};
    video_.reset();
}

bool does(const client::Video& video, codec::Way way, std::string_view form, std::uint32_t width, std::uint32_t height, std::uint64_t lasts) {
    const auto hardware = video.does(way, form, codec::kind::halved, width, height);
    const auto pixels   = std::uint64_t{width} * height;
    return hardware && (*hardware || way == codec::Way::decodes || pixels <= 1280u * 720u || lasts > pixels * kByAProgram);
}

std::int64_t area(const Rect& r) { return std::int64_t{r.width} * r.height; }
std::optional<Rect> common(const Rect& a, const Rect& b) {
    const auto x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    const Rect out{x, y, std::min(a.x + a.width, b.x + b.width) - x, std::min(a.y + a.height, b.y + b.height) - y};
    return out.width > 0 && out.height > 0 ? std::optional(out) : std::nullopt;
}
std::vector<Rect> without(const Rect& all, const Rect& hole) {
    const auto h = common(all, hole);
    if (!h) return {all};
    std::vector<Rect> out;
    const auto add = [&](const Rect& r) { if (r.width > 0 && r.height > 0) out.push_back(r); };
    add({all.x, all.y, all.width, h->y - all.y});
    add({all.x, h->y, h->x - all.x, h->height});
    add({h->x + h->width, h->y, all.x + all.width - h->x - h->width, h->height});
    add({all.x, h->y + h->height, all.width, all.y + all.height - h->y - h->height});
    return out;
}

std::optional<Rect> Weighs::weighs(std::uint64_t now, std::uint64_t bytes, std::uint64_t lasts, std::span<const Rect> changed, std::uint32_t width, std::uint32_t height) {
    const std::size_t enough = bytes >= kVeryHeavy || lasts >= kLong ? 2 : 3;
    std::erase_if(heavy_, [&](const One& o) { return now - o.when > (enough == 2 ? kSlowly : kWithin); });
    if (bytes < kHeavy || changed.empty()) return std::nullopt;
    const auto both = [](const Rect& a, const Rect& b) {
        const auto x = std::min(a.x, b.x), y = std::min(a.y, b.y);
        return Rect{x, y, std::max(a.x + a.width, b.x + b.width) - x, std::max(a.y + a.height, b.y + b.height) - y};
    };
    heavy_.push_back({now, std::ranges::fold_left(changed.subspan(1), changed.front(), both)});
    if (heavy_.size() < enough) return std::nullopt;
    const auto last = std::views::all(heavy_) | std::views::drop(heavy_.size() - enough) | std::views::transform(&One::all);
    const auto all  = std::ranges::fold_left(last, heavy_.back().all, both);
    // Three that lie apart are no film of one place.
    if (area(all) > 2 * area(heavy_.back().all)) return std::nullopt;
    const auto w = static_cast<std::int32_t>(width) & ~1, h = static_cast<std::int32_t>(height) & ~1;
    const auto x = all.x / kGrain * kGrain, y = all.y / kGrain * kGrain;
    const Rect out{x, y, std::min(w, (all.x + all.width + kGrain - 1) / kGrain * kGrain) - x, std::min(h, (all.y + all.height + kGrain - 1) / kGrain * kGrain) - y};
    return out.width >= kLeastWide && out.height >= kLeastHigh ? std::optional(out) : std::nullopt;
}

std::optional<double> Looks::other(const Row& row, const Rect& at) {
    const auto width = static_cast<std::size_t>(at.width), rows = static_cast<std::size_t>((at.height + kGrain / 2) / kGrain);
    now_.resize(width * rows);
    for (std::size_t i = 0; i < rows; ++i)
        if (!row(at.x, at.y + static_cast<std::int32_t>(i) * kGrain + kGrain / 2 - 1, std::span(now_).subspan(i * width, width))) return std::nullopt;
    std::swap(kept_, now_);
    if (now_.size() != kept_.size()) return 1;
    std::size_t other = 0, all = 0;
    for (std::size_t x = 0; x < kept_.size(); x += kGrain, ++all) {
        const auto count = std::min<std::size_t>(kGrain, kept_.size() - x);
        other += !std::ranges::equal(std::span(kept_).subspan(x, count), std::span(now_).subspan(x, count));
    }
    return static_cast<double>(other) / static_cast<double>(std::max<std::size_t>(all, 1));
}

std::unique_ptr<Goes> Goes::begin(std::shared_ptr<client::Video> video, std::string_view form, const Rect& at, const codec::Pace& pace) {
    auto coder = video->coder({.way = codec::Way::encodes, .form = std::string{form}, .width = static_cast<std::uint32_t>(at.width), .height = static_cast<std::uint32_t>(at.height), .pace = pace, .places = 2});
    return coder ? std::unique_ptr<Goes>{new Goes{*std::move(coder), form, at, pace}} : nullptr;
}
bool Goes::give(std::shared_ptr<client::Memory> memory, std::uint64_t offset, std::uint32_t stride) {
    const auto place = coder_->place();
    if (!place) return false;
    memories_.push_back(std::move(memory));
    last_ = coder_->give(*place, *memories_.back(), offset, stride, 0, std::exchange(next_whole_, false));
    return true;
}
std::optional<Goes::Made> Goes::made() {
    const auto one = coder_->done();
    if (!one) {
        if (auto why = coder_->closed()) return Made{.failed = *std::move(why)};
        return std::nullopt;
    }
    Made out{.whole = one->whole, .failed = one->failed};
    if (out.failed.empty()) out.bytes.assign(one->place.bytes.begin(), one->place.bytes.end());
    coder_->let_go(one->place);
    memories_.pop_front();
    return out;
}
void Goes::paced(const codec::Pace& pace) {
    const auto far = [](std::uint64_t a, std::uint64_t b) { return a > b + b / 4 || b > a + a / 4; };
    if (pace.rate == pace_.rate && !far(pace.bits, pace_.bits)) return;
    coder_->pace(pace_ = pace);
}

std::expected<std::shared_ptr<Comes>, std::string> Comes::begin(std::shared_ptr<client::Video> video, std::string_view form, std::uint32_t width, std::uint32_t height) {
    return video->coder({.way = codec::Way::decodes, .form = std::string{form}, .width = width, .height = height, .places = 6}).transform([](std::shared_ptr<client::Coder> coder) {
        std::shared_ptr<Comes> made{new Comes{std::move(coder)}};
        made->own_ = made;
        return made;
    });
}
bool Comes::give(std::span<const std::byte> bytes) {
    const auto place = coder_->place();
    if (!place) return false;
    const auto count = std::min(bytes.size(), place->bytes.size());
    std::ranges::copy(bytes.first(count), place->bytes.begin());
    coder_->give(*place, static_cast<std::uint32_t>(std::max<std::size_t>(count, 1)));
    return true;
}
std::optional<std::expected<std::shared_ptr<Comes::Seen>, std::string>> Comes::next() {
    const auto one = coder_->done();
    if (!one) {
        if (auto why = coder_->closed()) return std::unexpected(*std::move(why));
        return std::nullopt;
    }
    if (!one->failed.empty()) return coder_->let_go(one->place), std::unexpected(one->failed);
    return std::shared_ptr<Seen>(new Seen{own_.lock(), one->place});
}

}  // namespace openhal::far
