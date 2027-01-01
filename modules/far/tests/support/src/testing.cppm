// openhal.far.testing: a network between two sides in one program, which takes as long as one would. `Way` is openhal.far's, which depends
// upon this for its cases.
export module openhal.far.testing;

import std;

export namespace openhal::far::testing {

using namespace std::chrono_literals;

struct Network {
    std::chrono::nanoseconds each_way { 0 };              // what a byte takes
    std::uint64_t            bytes_a_second { 0 };        // 0: as many as there are
    std::size_t              holds { 1u << 22 };          // what it takes and lets wait, as a system's sockets do
    // It stands still so long, about so often, and then gives all it held at once: as a wireless network does.
    std::chrono::nanoseconds stands { 0 }, every { 0 };
};
inline constexpr Network kHere{}, kAway{.each_way = 15ms, .bytes_a_second = 6'000'000};

using Clock = std::chrono::steady_clock;

struct Pipe {
    explicit Pipe(Network how) : how{how} {}
    Network                                                          how;
    std::mutex                                                       mutex;
    std::condition_variable                                          changed;
    std::deque<std::pair<Clock::time_point, std::vector<std::byte>>> goes;
    std::size_t                                                      waits { 0 }, taken { 0 };    // bytes that wait; of the first piece, those that are taken
    Clock::time_point                                                free {};
    Clock::time_point                                                stands { Clock::now() + how.every }, until {};    // when it stands still next, and until when it did last
    std::mt19937_64                                                  dice { 7 };
    Clock::time_point goes_on(Clock::time_point at) {
        const auto about = [&](std::chrono::nanoseconds of) { return std::chrono::nanoseconds{static_cast<std::int64_t>(static_cast<double>(of.count()) * std::uniform_real_distribution{0.5, 1.5}(dice))}; };
        while (how.stands > 0ns && at >= stands) until = stands + about(how.stands), stands = until + about(how.every);
        return std::max(at, at < until ? until : at);
    }
    bool                                                             over { false };
    std::atomic<std::uint64_t>                                       sent { 0 };

    bool send(std::span<const std::byte> bytes) {
        sent += bytes.size();
        while (!bytes.empty()) {
            const auto       piece = bytes.first(std::min<std::size_t>(bytes.size(), 16384));
            std::unique_lock held{mutex};
            changed.wait(held, [&] { return over || waits < how.holds; });
            if (over) return false;
            free = std::max(free, Clock::now());
            if (how.bytes_a_second) free += std::chrono::nanoseconds{piece.size() * 1'000'000'000 / how.bytes_a_second};
            goes.emplace_back(goes_on(free) + how.each_way, std::vector<std::byte>{piece.begin(), piece.end()});
            waits += piece.size();
            held.unlock();
            changed.notify_all();
            bytes = bytes.subspan(piece.size());
        }
        return true;
    }
    std::size_t receive(std::span<std::byte> into) {
        std::unique_lock held{mutex};
        while (true) {
            if (over) return 0;
            if (goes.empty()) changed.wait(held);
            else if (const auto at = goes.front().first; Clock::now() < at) changed.wait_until(held, at);
            else break;
        }
        std::size_t n = 0;
        while (!goes.empty() && n < into.size() && goes.front().first <= Clock::now()) {
            const auto& piece = goes.front().second;
            const auto  part = std::span(piece).subspan(taken, std::min(piece.size() - taken, into.size() - n));
            std::ranges::copy(part, into.begin() + static_cast<std::ptrdiff_t>(n));
            n += part.size(), taken += part.size(), waits -= part.size();
            if (taken == piece.size()) goes.pop_front(), taken = 0;
        }
        held.unlock();
        changed.notify_all();
        return n;
    }
    void shut() {
        {
            const std::lock_guard held{mutex};
            over = true;
        }
        changed.notify_all();
    }
};

template <class Way>
class Side final : public Way {
public:
    Side(std::shared_ptr<Pipe> out, std::shared_ptr<Pipe> in) : out_{std::move(out)}, in_{std::move(in)} {}
    ~Side() override { shut(); }
    bool send(std::span<const std::byte> bytes) override { return out_->send(bytes); }
    std::size_t receive(std::span<std::byte> into) override { return in_->receive(into); }
    // What was sent arrives before the end does, as over a network.
    void shut() override {
        in_->shut();
        std::unique_lock held{out_->mutex};
        out_->changed.wait_for(held, std::chrono::seconds{2}, [&] { return out_->over || out_->goes.empty(); });
        held.unlock();
        out_->shut();
    }

private:
public:
    std::uint64_t sent() const { return out_->sent; }

private:
    std::shared_ptr<Pipe> out_, in_;
};


template <class Way>
std::pair<std::shared_ptr<Way>, std::shared_ptr<Way>> between(Network how = {}) {
    const auto there = std::make_shared<Pipe>(how), back = std::make_shared<Pipe>(how);
    return {std::make_shared<Side<Way>>(there, back), std::make_shared<Side<Way>>(back, there)};
}

}  // namespace openhal::far::testing
