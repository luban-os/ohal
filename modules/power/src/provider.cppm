// openhal.power.provider: what a computer runs by, told to one program over a connection (openhal §3, §14). What the system says
// is a backend's; what is worth a message, and which battery has which number, is here.
export module openhal.power.provider;

import std;
export import openhal.power;
export import openhal.link;

export namespace openhal::power {

// One battery there is. `is.device` is the conversation's.
struct Cell {
    Device  device;
    Battery is;
    bool operator==(const Cell& other) const { return device.id == other.device.id && device.name == other.device.name && is == other.is; }
};
struct Now {
    Supply            supply;
    std::vector<Cell> cells;
    bool operator==(const Now&) const = default;
};

// What one way to know it has to answer.
class Backend {
public:
    virtual ~Backend() = default;
    virtual Now now() = 0;
    // `woken` is called, from any thread, where something is other, for as long as the answer is held.
    virtual std::shared_ptr<void> tells(std::function<void()> woken) = 0;
    // How long what it does not tell of may go unseen (§14.5); none where it tells of everything.
    virtual std::optional<std::chrono::milliseconds> looks() const { return std::nullopt; }
};

// Until the user is gone. `parts`: those that were given; none: all.
void serve(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> parts = {});
void refuse(link::End& end, std::vector<std::string> reasons);    // in the place of a hello

}  // namespace openhal::power

module :private;

import openhal.link.talk;

namespace openhal::power {

namespace {

using link::Misfit;

class Conversation {
public:
    Conversation(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> given)
        : end_{end}, backend_{backend}, parts_{{std::string(part::supply), std::string(part::batteries)}, given}, inbox_{std::move(end), [this] { ring(); }} {}

    void run() {
        say(link::hello({kInterface}, parts_));
        const auto told  = backend_.tells([this] { ring(); });
        const auto looks = backend_.looks();
        look();
        if (parts_.states(part::batteries)) say(Battery{});
        while (!over_) {
            wait(looks);
            while (!over_) {
                auto received = inbox_.next();
                if (!received) break;
                hear(*received);
            }
            over_ = over_ || inbox_.over();
            if (!over_) look();
        }
    }

private:
    void ring() {
        {
            const std::lock_guard held{mutex_};
            rung_ = true;
        }
        rings_.notify_all();
    }
    void wait(std::optional<std::chrono::milliseconds> most) {
        std::unique_lock held{mutex_};
        const auto rung = [this] { return rung_; };
        if (most) rings_.wait_for(held, *most, rung);
        else rings_.wait(held, rung);
        rung_ = false;
    }
    void say(const Message& message) {
        if (!end_->send(encode(message))) over_ = true;
    }

    // What is, against what was told.
    void look() {
        auto now = backend_.now();
        if (parts_.states(part::batteries)) {
            std::erase_if(there_, [&](const auto& t) {
                const bool gone = !std::ranges::contains(now.cells, t.second.device.id, [](const Cell& c) { return c.device.id; });
                if (gone) say(provider::Gone{t.first, "it was taken away"});
                return gone;
            });
            for (auto& cell : now.cells) {
                const auto known = std::ranges::find_if(there_, [&](const auto& t) { return t.second.device.id == cell.device.id; });
                cell.is.device   = known == there_.end() ? next_++ : known->first;
                if (!cell.is.taken()) cell.is.charge = Battery::kNotKnown;
                if (known == there_.end()) say(provider::There{cell.is.device, cell.device});
                else if (!cell.is.other_than(known->second.is)) continue;
                say(cell.is);
                there_.insert_or_assign(cell.is.device, cell);
            }
        }
        if (parts_.states(part::supply) && (!supply_ || *supply_ != now.supply)) say(now.supply), supply_ = now.supply;
    }

    void hear(link::Received& received) {
        try {
            const auto message = decode(received.bytes);
            if (!message) throw Misfit{message.error()};
            if (provider::handles_of(*message) != received.handles.size()) throw Misfit{"a message came with another number of handles than it says"};
            if (const auto* memory = std::get_if<provider::Memory>(&*message)) memories_.take(*memory, received.handles, link::Memories::Use::hands_on);
            else if (const auto* forget = std::get_if<provider::Forget>(&*message)) memories_.forget(*forget);
            else throw Misfit{"what a computer runs by is read, and not written"};
        } catch (const Misfit& misfit) {
            say(provider::Ended{misfit.reason});
            over_ = true;
        }
    }

    std::shared_ptr<link::End>    end_;
    Backend&                      backend_;
    link::Parts                   parts_;
    link::Memories                memories_;
    std::map<std::uint32_t, Cell> there_;
    std::optional<Supply>         supply_;
    std::uint32_t                 next_ { 1 };
    bool                          over_ { false };
    std::mutex                    mutex_;
    std::condition_variable       rings_;
    bool                          rung_ { false };
    link::Inbox                   inbox_;    // last: its thread is gone before the rest
};

}  // namespace

void serve(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> parts) { Conversation{std::move(end), backend, parts}.run(); }
void refuse(link::End& end, std::vector<std::string> reasons) { end.send(encode(provider::Refused{std::move(reasons)})); }

}  // namespace openhal::power
