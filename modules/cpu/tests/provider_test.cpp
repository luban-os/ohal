// openhal-cpu, started as a machine starts it: what it says first, and openhal's checks where it gives processors. The
// cases are the same whatever the hypervisor is; they are skipped, with the provider's reason, where it says there is
// none. On arm64 Linux they run in an emulated machine (tools/ci/arm64-kvm.sh), on a Mac by hand (tools/try-on-a-mac.sh).
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.cpu;
import openhal.cpu;
import openhal.cpu.harness;

using namespace mcpplibs::mtest;
using namespace openhal::cpu::harness;
namespace cpu = openhal::cpu;

UTest Cpu__ItSaysFirstWhatItGives{"Cpu.ItSaysFirstWhatItGives", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    Provider machine;
    const auto first = machine.receive();
    expect(fatal(first.has_value()));
    if (const auto* refused = std::get_if<cpu::Refused>(&*first)) {
        expect(fatal(!refused->reasons.empty() && !refused->reasons.front().empty()));
        std::println("refused: {}", refused->reasons.front());
        return;
    }
    const auto* hello = std::get_if<cpu::Hello>(&*first);
    expect(fatal(hello != nullptr));
    static const std::map<std::string_view, std::vector<cpu::Mode>> kGives{
        {"kvm", {cpu::Mode::x86_64_long, cpu::Mode::arm64_el1}}, {"whp", {cpu::Mode::x86_64_long}}, {"hvf", {cpu::Mode::arm64_el1}}};
    expect(fatal(kGives.contains(hello->backend))) << hello->backend;
    expect(std::ranges::any_of(kGives.at(hello->backend), [&](cpu::Mode mode) { return std::ranges::contains(hello->modes, mode); }));
}};

UTest Cpu__TheConversationHolds{"Cpu.TheConversationHolds", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    given();
    Provider machine;
    const auto report = openhal::conformance::check_processors(machine);
    expect(report.ok()) << told(report);
}};

UTest Cpu__AGuestsAccessesEventsAndEnd{"Cpu.AGuestsAccessesEventsAndEnd", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    given();
    Provider machine;
    const auto report = openhal::conformance::check_guest(machine);
    expect(report.ok()) << told(report);
}};

UTest Cpu__TheOtherProcessorsAreStarted{"Cpu.TheOtherProcessorsAreStarted", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    given();
    Provider machine;
    const auto report = openhal::conformance::check_start(machine);
    expect(report.ok()) << told(report);
}};
