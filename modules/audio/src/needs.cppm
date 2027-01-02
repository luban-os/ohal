// openhal.audio.needs: how much has to lie at an output's endpoint for it to play without a break. It is as little as its user wants, and where that
// was too little, more: how much more is found out by playing, at the price of a gap. So it is kept for the next stream, of this program and of the
// others of the same user, and nobody finds it out twice.
//
// What is kept is one number for each endpoint, in a directory that goes when its user leaves. Without one a program remembers for itself.
export module openhal.audio.needs;

import std;

export namespace openhal::audio {

class Needs {
public:
    using Time = std::chrono::nanoseconds;
    static constexpr Time kMost = std::chrono::milliseconds{40};    // what it ever comes to: who is late by more is not helped by more of it
    explicit Needs(std::filesystem::path where = {}) : where_{std::move(where)} {}
    static std::filesystem::path users();                           // the one of the user's programs, beneath their run-time directory; or none

    Time of(std::string_view endpoint);                             // 0: nobody was ever late
    void lacked(std::string_view endpoint, Time held);              // so much was too little: it takes twice that
    // A stream is over that was never late with so much. One that was long says that it may take less by now: the next tries a quarter less.
    void sufficed(std::string_view endpoint, Time held, Time played);

private:
    std::filesystem::path file(std::string_view endpoint) const;
    void keep(std::string_view endpoint, Time needed);
    std::filesystem::path              where_;
    std::mutex                         mutex_;
    std::map<std::string, Time, std::less<>> known_;                // where there is no directory
};

// How much of one output lies at its endpoint just now, in frames.
class Lies {
public:
    Lies(std::shared_ptr<Needs> needs, std::string endpoint, std::uint32_t rate, std::uint32_t may_lie);
    Lies(const Lies&) = delete;
    Lies& operator=(const Lies&) = delete;
    ~Lies();
    std::uint32_t frames() const { return held_; }
    // Before `wants` are given; whether it is other from now on. Less at once; more as far as there is sound for it beside them (`there`), for who writes
    // a little ahead is heard as before.
    bool turns(std::uint32_t may_lie, std::uint32_t there, std::uint32_t wants);
    // There was nothing to be played in time; whether it is more from now on. `lay`: as many as there were, where that is more than was asked for.
    bool lacked(std::uint32_t lay = 0);

private:
    std::uint32_t least() const { return rate_ / 400; }             // 2.5 ms
    Needs::Time   time(std::uint32_t frames) const { return Needs::Time{std::uint64_t{frames} * 1'000'000'000 / rate_}; }
    std::shared_ptr<Needs>                needs_;
    std::string                           endpoint_;
    std::uint32_t                         rate_, needed_, held_;
    std::chrono::steady_clock::time_point since_ { std::chrono::steady_clock::now() };
    bool                                  late_ { false };
};

// The memory of a device that says when it has room, in whole periods of its. It is let down by a quarter, or by a period, and filled again. What lies
// there is counted by its room alone, as the device does when it says so: what it holds beyond it, as one on a wire of USB does, is neither.
struct Level {
    std::uint32_t period { 0 }, room { 0 };
    // What may lie there where `frames` are wanted: two periods at the least, and no more than there is room for.
    std::uint32_t of(std::uint32_t frames) const { return std::clamp(frames / period, 2u, room / period) * period; }
    std::uint32_t less(std::uint32_t held) const { return std::max(held / 4 / period, 1u) * period; }
    // The room at which it says so, and what is written then; 0: not yet.
    std::uint32_t told_at(std::uint32_t held) const { return room - (held - less(held)); }
    std::uint32_t wants(std::uint32_t held, std::uint32_t free) const { return free < told_at(held) ? 0 : (held - (room - std::min(free, room))) / period * period; }
};

}  // namespace openhal::audio

module :private;

namespace openhal::audio {

namespace fs = std::filesystem;

fs::path Needs::users() {
    const auto* const at = std::getenv("XDG_RUNTIME_DIR");
    return at && *at ? fs::path{at} / "openhal-audio" : fs::path{};
}

fs::path Needs::file(std::string_view endpoint) const {
    std::string name{endpoint.empty() ? "default" : endpoint.substr(0, 120)};
    for (auto& c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') c = '_';
    return where_ / name;
}

Needs::Time Needs::of(std::string_view endpoint) {
    std::uint64_t said = 0;
    if (!where_.empty()) {
        if (std::ifstream in{file(endpoint)}; !(in && in >> said)) said = 0;
    } else {
        const std::lock_guard held{mutex_};
        if (const auto at = known_.find(endpoint); at != known_.end()) said = static_cast<std::uint64_t>(at->second.count());
    }
    return Time{std::min<std::uint64_t>(said, static_cast<std::uint64_t>(kMost.count()))};
}

// Whole, or as it was: another reads it meanwhile.
void Needs::keep(std::string_view endpoint, Time needed) {
    if (where_.empty()) {
        const std::lock_guard held{mutex_};
        known_.insert_or_assign(std::string(endpoint), needed);
        return;
    }
    std::error_code none;
    if (fs::create_directory(where_, none)) fs::permissions(where_, fs::perms::owner_all, none);
    const auto at = file(endpoint);
    auto       anew = at;
    anew += std::format(".{}", std::chrono::steady_clock::now().time_since_epoch().count());
    {
        std::ofstream out{anew};
        if (!(out << needed.count() << '\n').flush()) return void(fs::remove(anew, none));
    }
    fs::rename(anew, at, none);
    if (none) fs::remove(anew, none);
}

void Needs::lacked(std::string_view endpoint, Time held) {
    if (const auto needed = std::min(held * 2, kMost); needed > of(endpoint)) keep(endpoint, needed);
}

void Needs::sufficed(std::string_view endpoint, Time held, Time played) {
    // Who had more than that says nothing of it.
    if (const auto needed = of(endpoint); held <= needed && played >= std::chrono::minutes{1}) keep(endpoint, held < needed ? std::max(held, needed * 3 / 4) : needed * 3 / 4);
}

Lies::Lies(std::shared_ptr<Needs> needs, std::string endpoint, std::uint32_t rate, std::uint32_t may_lie)
    : needs_{std::move(needs)}, endpoint_{std::move(endpoint)}, rate_{rate}, needed_{std::max(static_cast<std::uint32_t>(static_cast<std::uint64_t>(needs_->of(endpoint_).count()) * rate / 1'000'000'000), least())},
      held_{std::clamp(may_lie, needed_, std::max(needed_, rate / 25))} {}

Lies::~Lies() {
    if (!late_) needs_->sufficed(endpoint_, time(held_), std::chrono::steady_clock::now() - since_);
}

bool Lies::turns(std::uint32_t may_lie, std::uint32_t there, std::uint32_t wants) {
    const auto may = std::max(may_lie, needed_);
    if (may == held_) return false;
    const auto now = std::min(may, held_ * 2);
    if (now > held_ && there < wants + (now - held_)) return false;
    return held_ = now, true;
}

bool Lies::lacked(std::uint32_t lay) {
    late_ = true;
    held_ = std::max(held_, lay);
    const auto most = static_cast<std::uint32_t>(static_cast<std::uint64_t>(Needs::kMost.count()) * rate_ / 1'000'000'000);
    if (held_ >= most) return false;
    needs_->lacked(endpoint_, time(held_));
    return needed_ = held_ = std::min(held_ * 2, most), true;
}

}  // namespace openhal::audio
