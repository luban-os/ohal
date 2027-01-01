// openhal.far.pace: how much of a stream's room pictures may take. A stream takes what it is given and lets it wait, and a picture that waits is
// one of the past. So no more is under way than arrives in the time an answer takes and one picture of the screen lasts.
export module openhal.far.pace;

import std;

export namespace openhal::far {

class Pace {
public:
    // `lasts`: one picture of the screen, in nanoseconds.
    explicit Pace(std::uint64_t lasts = 16'666'667) : lasts_{lasts} {}
    void lasts(std::uint64_t one) { lasts_ = one; }
    // Whether another may go now.
    bool may() const { return under_way_.empty() || (under_way_.size() < kMost && waits_ < window()); }
    // One goes, and how long it is once that is known.
    void goes(std::uint64_t number, std::uint64_t now) { under_way_.push_back({number, 0, now, arrived_, arrived_at_ ? arrived_at_ : now}); }
    void is_long(std::uint64_t number, std::uint64_t bytes);
    // It has arrived, and all before it.
    void arrives(std::uint64_t number, std::uint64_t now);
    // It is not waited for: nobody sees it.
    void forgets(std::uint64_t number);
    std::size_t under_way() const { return under_way_.size(); }
    // How long an answer takes where nothing waits, and how many bytes arrive in a second.
    std::uint64_t answers_in() const { return least_; }
    double        rate() const;

private:
    static constexpr std::size_t   kMost = 64;
    static constexpr std::uint64_t kLeast = 64u << 10, kForgets = 10'000'000'000;    // bytes; nanoseconds after which a least time is asked for anew
    struct One { std::uint64_t number { 0 }, bytes { 0 }, at { 0 }, arrived { 0 }, arrived_at { 0 }; };
    std::uint64_t window() const { return window_; }

    std::uint64_t            lasts_;
    std::deque<One>          under_way_;
    std::uint64_t            waits_ { 0 };                             // bytes under way
    std::uint64_t            arrived_ { 0 }, arrived_at_ { 0 };        // bytes so far, and when the last came
    std::uint64_t            least_ { 0 }, least_at_ { 0 };            // the shortest time to an answer
    std::uint64_t            window_ { 256u << 10 };
    std::deque<std::pair<std::uint64_t, double>> rates_;               // when, and bytes a second: the greatest of late counts
};

}  // namespace openhal::far

module :private;

namespace openhal::far {

void Pace::is_long(std::uint64_t number, std::uint64_t bytes) {
    const auto of = std::ranges::find(under_way_, number, &One::number);
    if (of != under_way_.end()) of->bytes = bytes, waits_ += bytes;
}

double Pace::rate() const { return rates_.empty() ? 0 : std::ranges::max(rates_ | std::views::values); }

void Pace::arrives(std::uint64_t number, std::uint64_t now) {
    const auto of = std::ranges::find(under_way_, number, &One::number);
    if (of == under_way_.end()) return;
    const auto last = *of;
    for (auto it = under_way_.begin(); it <= of; ++it) waits_ -= it->bytes, arrived_ += it->bytes;
    under_way_.erase(under_way_.begin(), of + 1);
    const auto took = now - last.at;
    if (least_ == 0 || took <= least_ || now - least_at_ > kForgets) least_ = std::max<std::uint64_t>(took, 1), least_at_ = now;
    // What arrived since this one went, in that time.
    const auto began = std::max(last.arrived_at, last.at);
    if (now > began && last.bytes) rates_.emplace_back(now, static_cast<double>(arrived_ - last.arrived) * 1e9 / static_cast<double>(now - last.at));
    while (rates_.size() > 1 && (now - rates_.front().first > kForgets / 5 || rates_.size() > 256)) rates_.pop_front();
    arrived_at_ = now;
    const auto room = least_ + lasts_;
    // Where nothing waited there is more to be had: twice as much, until an answer comes later.
    if (took <= room) window_ = std::min<std::uint64_t>(window_ + last.bytes, 1u << 28);
    else window_ = std::max<std::uint64_t>(kLeast, static_cast<std::uint64_t>(rate() * static_cast<double>(room) / 1e9));
}

void Pace::forgets(std::uint64_t number) {
    const auto of = std::ranges::find(under_way_, number, &One::number);
    if (of == under_way_.end()) return;
    waits_ -= of->bytes;
    under_way_.erase(of);
}

}  // namespace openhal::far
