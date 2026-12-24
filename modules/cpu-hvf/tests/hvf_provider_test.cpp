// The Hypervisor.framework provider, started as a machine starts it: what it says first, and openhal's
// checks where it gives processors. Those need a Mac with Apple silicon whose system gives virtual machines
// and a program signed for it (tools/try-on-a-mac.sh); elsewhere they are skipped, with the reason.
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.cpu;
import openhal.cpu;
import openhal.cpu.harness;

using namespace mcpplibs::mtest;
namespace cpu = openhal::cpu;

namespace {

using Harness = openhal::cpu::harness::Machine;

struct Machine : Harness {
    static std::filesystem::path program() {
        const auto path = std::getenv("MCPP_BIN_OPENHAL_CPU_HVF");
        if (!path) skip("the provider program is given by `mcpp test`");
        return path;
    }
    Machine() : Harness(program()) { expect(fatal(error().empty())) << error(); }
};

// Skips the case where this host gives no processors.
void need_processors() {
    Machine probe;
    const auto first = probe.receive();
    expect(fatal(first.has_value()));
    if (const auto* refused = std::get_if<cpu::Refused>(&*first)) skip(refused->reasons.front());
}

std::string told(const openhal::conformance::Report& report) {
    std::string all;
    for (const auto& f : report.failed) all += f + "; ";
    return all;
}

}  // namespace

UTest CpuHvf__ItSaysFirstWhatItGives{"CpuHvf.ItSaysFirstWhatItGives", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    Machine machine;
    const auto first = machine.receive();
    expect(fatal(first.has_value()));
    if (const auto* refused = std::get_if<cpu::Refused>(&*first)) {
        expect(fatal(!refused->reasons.empty() && !refused->reasons.front().empty()));
        std::println("refused: {}", refused->reasons.front());
        return;
    }
    const auto* hello = std::get_if<cpu::Hello>(&*first);
    expect(fatal(hello != nullptr));
    expect(eq(hello->backend, std::string("hvf")));
    expect(std::ranges::contains(hello->modes, cpu::Mode::arm64_el1));
}};

UTest CpuHvf__TheConversationHolds{"CpuHvf.TheConversationHolds", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto report = openhal::conformance::check_processors(machine);
    expect(report.ok()) << told(report);
}};

UTest CpuHvf__AGuestsAccessesEventsAndEnd{"CpuHvf.AGuestsAccessesEventsAndEnd", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto report = openhal::conformance::check_guest(machine);
    expect(report.ok()) << told(report);
}};

UTest CpuHvf__TheOtherProcessorsAreStarted{"CpuHvf.TheOtherProcessorsAreStarted", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto report = openhal::conformance::check_start(machine);
    expect(report.ok()) << told(report);
}};
