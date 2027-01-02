// openhal.power.stated: what a computer runs by as a program states it -- one that heard it elsewhere, as an application of Android
// does from its own system, or a test. Over openkal alone.
export module openhal.power.stated;

import std;
export import openhal.power.provider;

export namespace openhal::power {

class Stated final : public Backend {
public:
    explicit Stated(Now now = {}) : now_{std::move(now)} {}
    // Everyone who is told is told at once.
    void state(Now now) {
        const std::lock_guard held{mutex_};
        if (now == now_) return;
        now_ = std::move(now);
        for (const auto& [id, woken] : told_) woken();
    }

    Now now() override {
        const std::lock_guard held{mutex_};
        return now_;
    }
    std::shared_ptr<void> tells(std::function<void()> woken) override {
        const std::lock_guard held{mutex_};
        const auto id = next_++;
        told_.emplace(id, std::move(woken));
        return {this, [id](Stated* all) {
            const std::lock_guard ends{all->mutex_};
            all->told_.erase(id);
        }};
    }

private:
    std::mutex                           mutex_;
    Now                                  now_;
    std::map<int, std::function<void()>> told_;
    int                                  next_ { 0 };
};

}  // namespace openhal::power
