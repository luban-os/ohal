// openhal.far.line: a stream between two devices, and the messages upon it (openhal §3.13). What comes is read, and what goes is written, by
// threads of their own: nobody who says something waits for a network.
export module openhal.far.line;

import std;
export import openhal.stream;

export namespace openhal::far {

using stream::Carried;

// The stream: whoever makes one says what is beneath, a network or a machine's channel.
class Way {
public:
    virtual ~Way() = default;
    // Waits until all of it is taken. False when there is no stream any more. One thread sends.
    virtual bool send(std::span<const std::byte> bytes) = 0;
    // Waits for some. None: there is no stream any more. One thread receives.
    virtual std::size_t receive(std::span<std::byte> into) = 0;
    // Whoever sends or receives is let go, and nothing passes from now on. From any thread.
    virtual void shut() = 0;
};

class Line {
public:
    // `woken` is called, from any thread, when something has come, was taken, or the stream has ended. `measure`: of what messages they are.
    Line(std::shared_ptr<Way> way, std::function<void()> woken, stream::Measure measure = stream::content_of);
    ~Line();
    Line(const Line&) = delete;
    Line& operator=(const Line&) = delete;

    // It goes after what was said before. `counted`: `taken` tells of it.
    void say(Carried carried, std::uint64_t counted = 0);
    void say(std::vector<std::byte> message) { say(Carried{std::move(message), {}}); }
    // The next that has come; none when there is none now.
    std::optional<Carried> next();
    // One that was counted, how many bytes it was, and when the stream had taken it.
    struct Taken { std::uint64_t counted { 0 }, bytes { 0 }, when { 0 }; };
    std::optional<Taken> taken();
    // Nothing is left of what came, and nothing more comes.
    bool over() const;
    // Why, where the other side said what is no message; empty where the stream has ended by itself.
    std::string why() const;
    // What was said is let go, and whoever hears that it was the last closes the stream: waited for at most so long. What they say until
    // then is read and let go. A stream that is closed with some of that unread ends at once, and what had been said last is lost with it.
    void finish(std::chrono::nanoseconds most);
    // Nothing passes from now on.
    void shut() { way_->shut(); }

private:
    // What may wait here that nobody has taken: then no more is read.
    static constexpr std::size_t kMost = 256, kMostBytes = 1u << 28;
    void reads();
    void writes();

    std::shared_ptr<Way>    way_;
    std::function<void()>   woken_;
    stream::Measure         measure_;
    mutable std::mutex      mutex_;
    std::condition_variable changed_;
    std::deque<std::pair<Carried, std::uint64_t>> goes_;
    std::deque<Carried>     come_;
    std::deque<Taken>       taken_;
    std::size_t             bytes_ { 0 };    // of `come_`
    bool                    over_ { false }, leaving_ { false }, writing_ { false }, deaf_ { false };
    std::string             why_;
    std::jthread            reader_, writer_;
};

}  // namespace openhal::far

module :private;

import openhal.link.talk;

namespace openhal::far {

Line::Line(std::shared_ptr<Way> way, std::function<void()> woken, stream::Measure measure)
    : way_{std::move(way)}, woken_{std::move(woken)}, measure_{std::move(measure)}, reader_{[this] { reads(); }}, writer_{[this] { writes(); }} {}
Line::~Line() {
    {
        const std::lock_guard held{mutex_};
        leaving_ = true;
    }
    way_->shut();
    changed_.notify_all();
}

void Line::say(Carried carried, std::uint64_t counted) {
    {
        const std::lock_guard held{mutex_};
        if (over_) return;
        goes_.emplace_back(std::move(carried), counted);
    }
    changed_.notify_all();
}
std::optional<Carried> Line::next() {
    std::optional<Carried> one;
    {
        const std::lock_guard held{mutex_};
        if (come_.empty()) return one;
        one = std::move(come_.front());
        come_.pop_front();
        bytes_ -= one->content.size();
    }
    changed_.notify_all();
    return one;
}
std::optional<Line::Taken> Line::taken() {
    const std::lock_guard held{mutex_};
    if (taken_.empty()) return std::nullopt;
    const auto one = taken_.front();
    taken_.pop_front();
    return one;
}
bool Line::over() const {
    const std::lock_guard held{mutex_};
    return over_ && come_.empty();
}
std::string Line::why() const {
    const std::lock_guard held{mutex_};
    return why_;
}
void Line::finish(std::chrono::nanoseconds most) {
    const auto       until = std::chrono::steady_clock::now() + most;
    std::unique_lock held{mutex_};
    deaf_ = true;
    come_.clear();
    changed_.notify_all();
    changed_.wait_until(held, until, [&] { return over_ || (goes_.empty() && !writing_); });
    changed_.wait_until(held, until, [&] { return over_; });
}

void Line::reads() {
    stream::Reader         reader{measure_};
    std::vector<std::byte> piece(1u << 18);
    std::string            why;
    while (why.empty()) {
        const auto n = way_->receive(piece);
        if (n == 0) break;
        reader.feed(std::span(piece).first(n));
        while (why.empty()) {
            auto one = reader.next();
            if (!one) why = one.error();
            if (!one || !*one) break;
            {
                std::unique_lock held{mutex_};
                changed_.wait(held, [&] { return leaving_ || deaf_ || (come_.size() < kMost && bytes_ < kMostBytes); });
                if (leaving_) return;
                if (deaf_) continue;
                bytes_ += (*one)->content.size();
                come_.push_back(**std::move(one));
            }
            woken_();
        }
    }
    {
        const std::lock_guard held{mutex_};
        over_ = true, why_ = std::move(why);
    }
    way_->shut();
    changed_.notify_all();
    woken_();
}

void Line::writes() {
    while (true) {
        std::pair<Carried, std::uint64_t> one;
        {
            std::unique_lock held{mutex_};
            writing_ = false;
            changed_.notify_all();
            changed_.wait(held, [&] { return leaving_ || over_ || !goes_.empty(); });
            if (leaving_ || over_) return;
            one = std::move(goes_.front());
            goes_.pop_front();
            writing_ = true;
        }
        const auto packed = stream::pack(one.first, measure_);
        if (!packed) continue;    // more than a stream carries
        if (!way_->send(*packed)) {
            // The other side has closed it, and what it said last may be unread here still: whoever reads says that it is over.
            std::unique_lock held{mutex_};
            writing_ = false;
            changed_.wait_for(held, std::chrono::seconds{1}, [&] { return leaving_ || over_; });
            held.unlock();
            return way_->shut();
        }
        if (one.second == 0) continue;
        {
            const std::lock_guard held{mutex_};
            taken_.push_back({one.second, packed->size(), openhal::link::now()});
        }
        woken_();
    }
}

}  // namespace openhal::far
