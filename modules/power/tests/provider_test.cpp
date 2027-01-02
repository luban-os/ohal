// What a computer runs by, told over a connection: against openhal's check, by what a program states and by this system's own.
import std;
import mcpplibs.mtest;
import openhal.client.power;
import openhal.conformance;
import openhal.conformance.power;
import openhal.power.stated;
import openhal.power.system;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::power;
using namespace std::chrono_literals;

namespace {

const Now kAway{{Known::no, Known::no}, {{{.kind = Kind::Power, .id = "0", .name = "the battery"}, {0, true, Does::used, 80, 7200, Stands::enough}},
                                         {{.kind = Kind::Power, .id = "mouse", .name = "a mouse"}, {0, false, Does::unknown, Battery::kNotKnown, 0, Stands::low}}}};
Now plugged(Now now) {
    now.supply.outside = Known::yes, now.cells[0].is.does = Does::charged, now.cells[0].is.charge = 81;
    return now;
}

// One conversation with a provider on a thread of this program.
struct Talk {
    std::shared_ptr<link::End> end;
    std::jthread               provides;
    explicit Talk(Backend& backend, std::vector<std::string> parts = {}) {
        auto ends = link::End::pair();
        if (!ends) return;
        end      = std::move(ends->first);
        provides = std::jthread{[&backend, parts = std::move(parts), other = std::move(ends->second)] { serve(other, backend, parts); }};
    }
};

struct Harness : Talk {
    std::optional<link::Inbox>                 inbox;
    std::vector<std::shared_ptr<link::Shared>> made;
    using Talk::Talk;
    void listen() { inbox.emplace(end); }
    std::span<std::byte> memory(std::uint64_t bytes) {
        auto shared = link::Shared::make(bytes);
        return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
    }
    void send(const Message& m) { end->send(encode(m), provider::handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
    std::optional<Message> receive() {
        const auto received = inbox->wait(5s);
        if (!received) return std::nullopt;
        auto m = decode(received->bytes);
        return m ? std::optional(*std::move(m)) : std::nullopt;
    }
};
struct Changing : Harness {
    Stated& stated;
    explicit Changing(Stated& of) : Harness{of}, stated{of} {}
    void change() { stated.state(plugged(kAway)); }
};

void holds(const conformance::Report& report, int least) {
    for (const auto& line : report.failed) expect(false) << line;
    expect(report.held >= least) << report.held;
}

// What is so within some time.
bool comes(auto&& is) {
    for (int i = 0; i < 250 && !is(); ++i) std::this_thread::sleep_for(20ms);
    return is();
}

}  // namespace

UTest Power__HoldsWhatOpenhalAsks{"Power.HoldsWhatOpenhalAsks", tag{"power"}, clause{"HAL-POWER"}, [] {
    Stated   stated{kAway};
    Changing talk{stated};
    expect(fatal(talk.end != nullptr));
    talk.listen();
    holds(conformance::check_power(talk), 14);
    Harness any{stated};
    any.listen();
    holds(conformance::check_provider<Message>(any, kInterface), 7);
}};

UTest Power__TheSystemsOwnHoldsIt{"Power.TheSystemsOwnHoldsIt", tag{"power"}, clause{"HAL-POWER-SYSTEM"}, [] {
    const auto system = by_system();
    const auto now    = system->now();
    const auto said   = [](Known k) { return k == Known::yes ? "yes" : k == Known::no ? "no" : "not known"; };
    std::println("      from outside: {}, saves: {}, batteries: {}", said(now.supply.outside), said(now.supply.saves), now.cells.size());
    for (const auto& c : now.cells)
        std::println("      {}: {}% does {} stands {} left {} s{}", c.device.name, c.is.charge, std::to_underlying(c.is.does), std::to_underlying(c.is.stands), c.is.left, c.is.feeds ? ", feeds" : "");
    Harness talk{*system};
    talk.listen();
    holds(conformance::check_power(talk), 10);
}};

UTest Power__AProgramHasWhatIsNow{"Power.AProgramHasWhatIsNow", tag{"power"}, clause{"HAL-POWER"}, [] {
    Stated stated{kAway};
    Talk   talk{stated};
    std::atomic<int> woken = 0;
    const auto met = client::Power::at({std::move(talk.end), nullptr}, [&] { ++woken; });
    expect(fatal(met.has_value())) << (met ? "" : met.error());
    auto& power = **met;
    expect(comes([&] { return power.supply() && power.batteries().size() == 2; }));
    expect(power.supply() == kAway.supply && is_short(*power.supply()));
    expect(power.batteries()[0].device.name == "the battery" && power.batteries()[0].is.charge == 80u && power.batteries()[1].is.stands == Stands::low);
    // The time left alone wakes nobody.
    std::this_thread::sleep_for(100ms);
    const int before = woken;
    auto later = kAway;
    later.cells[0].is.left = 7140;
    stated.state(later);
    std::this_thread::sleep_for(200ms);
    expect(woken == before);
    // A mouse that is switched off is gone, and the other battery keeps its number.
    later.cells.pop_back(), later.supply.saves = Known::yes;
    stated.state(later);
    expect(comes([&] { return power.batteries().size() == 1 && power.supply()->saves == Known::yes; }));
    expect(power.batteries()[0].device.id == "0");
}};

UTest Power__APartThatWasNotGivenIsNotSaid{"Power.APartThatWasNotGivenIsNotSaid", tag{"power"}, clause{"HAL-POWER"}, [] {
    Stated stated{kAway};
    Talk   talk{stated, {"supply"}};
    const auto met = client::Power::at({std::move(talk.end), nullptr});
    expect(fatal(met.has_value()));
    auto& power = **met;
    expect(power.parts() == std::vector<std::string>{"supply"});
    expect(comes([&] { return power.supply().has_value(); }));
    stated.state(plugged(kAway));
    expect(comes([&] { return power.supply()->outside == Known::yes; }));
    expect(power.batteries().empty());
}};

UTest Power__TheProgramIsStartedByItsUser{"Power.TheProgramIsStartedByItsUser", tag{"power"}, clause{"HAL-POWER-SYSTEM"}, [] {
    const auto open = [](std::string word) {
        const char* const program = std::getenv("MCPP_BIN_OPENHAL_POWER");
        const std::array  words{std::move(word)};
        return link::reach("OPENHAL_POWER", "openhal-power", words, program ? program : "").and_then([](link::Provider provider) { return client::Power::at(std::move(provider)); });
    };
    const auto met = open("--parts=supply");
    expect(fatal(met.has_value())) << (met ? "" : met.error());
    expect(comes([&] { return (*met)->supply().has_value(); }) && (*met)->parts() == std::vector<std::string>{"supply"});
    expect(!open("--loud").has_value()) << "a word it does not know is no provider";
}};
