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
    // Whether another may go now. Behind one whose length is not known yet, and which is still being made short, one may wait and no more.
    bool may() const { return under_way_.empty() || (under_way_.size() < kMost && waits_ < window() && std::ranges::count(under_way_, 0u, &One::bytes) < 2); }
    // One goes, and how long it is once that is known.
    void goes(std::uint64_t number, std::uint64_t now) { under_way_.push_back({number, 0, now, arrived_, arrived_at_ ? arrived_at_ : now}); }
    void is_long(std::uint64_t number, std::uint64_t bytes);
    // It has arrived, and all before it.
    void arrives(std::uint64_t number, std::uint64_t now);
    // It is not waited for: nobody sees it.
    void forgets(std::uint64_t number);
    std::size_t under_way() const { return under_way_.size(); }
    // Whether this one or one before it has not arrived.
    bool waits_for(std::uint64_t number) const { return !under_way_.empty() && under_way_.front().number <= number; }
    // What comes now is of another length: how long the way takes is found anew.
    void anew() { least_ = 0, window_ = kFirst, took_.clear(); }
    // How long an answer takes where nothing waits, and how many bytes arrive in a second.
    std::uint64_t answers_in() const { return least_; }
    double        rate() const;
    // Bytes a second that whoever decides how long a picture is may make them: as many as come without waiting. 0 while nothing is known.
    double        bears() const { return bears_; }
    // Bytes a second the way was seen to carry, of what was long enough to tell; 0 where nothing was. `rate` is less where little goes.
    double        carries() const { return carried_.empty() ? 0 : std::ranges::max(carried_); }

private:
    static constexpr std::size_t   kMost = 64;
    static constexpr std::uint64_t kLong = 256u << 10, kLeast = 64u << 10, kFirst = 256u << 10, kForgets = 10'000'000'000, kLate = 2'000'000'000;    // bytes; nanoseconds after which a least time is asked for anew, and of what is of late
    struct One { std::uint64_t number { 0 }, bytes { 0 }, at { 0 }, arrived { 0 }, arrived_at { 0 }; };
    std::uint64_t window() const { return window_; }

    std::uint64_t            lasts_;
    std::deque<One>          under_way_;
    std::uint64_t            waits_ { 0 };                             // bytes under way
    std::uint64_t            arrived_ { 0 }, arrived_at_ { 0 };        // bytes so far, and when the last came
    std::uint64_t            least_ { 0 }, least_at_ { 0 };            // the shortest time to an answer
    std::uint64_t            window_ { kFirst };
    std::deque<std::pair<std::uint64_t, double>> rates_;               // when, and bytes a second: the greatest of late counts
    std::deque<std::pair<std::uint64_t, std::uint64_t>> took_;         // when, and how long it was under way: those of late
    std::deque<double>       carried_;                                 // of the last few that were long
    double                   bears_ { 0 }, bore_ { 0 };                // and where that was too much last
    std::uint64_t            lowered_ { 0 };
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
    // What is long says how quick the way is: of less, most of the time it takes is the answer's.
    if (const auto much = arrived_ - last.arrived; last.bytes && much >= kLong) {
        carried_.push_back(static_cast<double>(much) * 1e9 / static_cast<double>(std::max<std::uint64_t>(took, 1)));
        if (carried_.size() > 5) carried_.pop_front();
    }
    // What arrived since this one went, in that time.
    const auto began = std::max(last.arrived_at, last.at);
    if (now > began && last.bytes) rates_.emplace_back(now, static_cast<double>(arrived_ - last.arrived) * 1e9 / static_cast<double>(now - last.at));
    while (rates_.size() > 1 && (now - rates_.front().first > kForgets / 5 || rates_.size() > 256)) rates_.pop_front();
    const auto since = now - std::exchange(arrived_at_, now);
    const auto room  = least_ + lasts_;
    // Where nothing waited there is more to be had: twice as much, until an answer comes later.
    if (took <= room) window_ = std::min<std::uint64_t>(window_ + last.bytes, 1u << 28);
    else window_ = std::max<std::uint64_t>(kLeast, static_cast<std::uint64_t>(rate() * static_cast<double>(room) / 1e9));
    // More and more until pictures wait for each other, quickly up to where they did the last time and slowly from there. They do where even the
    // quickest of a few takes much longer than the quickest of late: what is made of them there takes its time as well, and always the same.
    took_.emplace_back(now, took);
    while (now - took_.front().first > kLate) took_.pop_front();
    const auto least = [](auto&& of) { return std::ranges::min(of | std::views::values); };
    const auto of_late = least(took_), waited = least(took_ | std::views::drop(took_.size() - std::min<std::size_t>(took_.size(), 5))) - of_late;
    const auto come = static_cast<double>(arrived_ - last.arrived) * 1e9 / static_cast<double>(took);
    if (bears_ == 0) bears_ = bore_ = come * 0.7;
    else if (waited <= lasts_) bears_ *= 1 + (bears_ < bore_ ? 0.5 : 0.1) * std::min(static_cast<double>(since) / 1e9, 0.1);
    else if (waited > 2 * lasts_ && now - lowered_ > of_late + lasts_) bore_ = come, bears_ = std::min(bears_, std::max(come * 0.85, bears_ * 0.7)), lowered_ = now;
}

void Pace::forgets(std::uint64_t number) {
    const auto of = std::ranges::find(under_way_, number, &One::number);
    if (of == under_way_.end()) return;
    waits_ -= of->bytes;
    under_way_.erase(of);
}

}  // namespace openhal::far
