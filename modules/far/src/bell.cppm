// openhal.far.bell: what wakes whoever waits for several things, from any thread.
export module openhal.far.bell;

import std;
import openhal.link.talk;

export namespace openhal::far {

class Bell {
public:
    void ring() {
        {
            const std::lock_guard held{mutex_};
            rung_ = true;
        }
        changed_.notify_all();
    }
    // Until it is rung, now or before; or until then, by the clock of `link::now`.
    void wait(std::optional<std::uint64_t> due = {}) {
        std::unique_lock held{mutex_};
        if (!due) changed_.wait(held, [&] { return rung_; });
        else if (const auto at = link::now(); at < *due) changed_.wait_for(held, std::chrono::nanoseconds{*due - at}, [&] { return rung_; });
        rung_ = false;
    }

private:
    std::mutex              mutex_;
    std::condition_variable changed_;
    bool                    rung_ { false };
};

}  // namespace openhal::far
