// The KVM provider, started as a machine starts it: openhal's checks, and what it keeps of its rights.
// Cases need an x86_64 Linux with /dev/kvm and are skipped, with the provider's reason, where it says
// there is none.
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

// One provider and the machine's side of its connection.
struct Machine : Harness {
    static std::filesystem::path program() {
        const auto path = std::getenv("MCPP_BIN_OPENHAL_CPU_KVM");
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

// The provider's process as this system shows it.
std::map<std::string, std::string> status_of_child() {
    std::string self;
    std::ifstream("/proc/self/stat") >> self;
    for (const auto& entry : std::filesystem::directory_iterator("/proc")) {
        std::ifstream file(entry.path() / "status");
        std::map<std::string, std::string> fields;
        for (std::string line; std::getline(file, line);)
            if (const auto colon = line.find(':'); colon != std::string::npos)
                fields[line.substr(0, colon)] = line.substr(std::min(line.size(), line.find_first_not_of(" \t", colon + 1)));
        if (fields["PPid"] == self && fields["Name"] == "openhal-cpu-kvm") return fields;
    }
    return {};
}

}  // namespace

UTest CpuKvm__TheConversationHolds{"CpuKvm.TheConversationHolds", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto report = openhal::conformance::check_processors(machine);
    expect(report.ok()) << told(report);
}};

UTest CpuKvm__AGuestsAccessesEventsAndEnd{"CpuKvm.AGuestsAccessesEventsAndEnd", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto report = openhal::conformance::check_guest(machine);
    expect(report.ok()) << told(report);
}};

UTest CpuKvm__TheOtherProcessorsAreStarted{"CpuKvm.TheOtherProcessorsAreStarted", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto report = openhal::conformance::check_start(machine);
    expect(report.ok()) << told(report);
}};

UTest CpuKvm__ItKeepsOnlyWhatAMachineNeeds{"CpuKvm.ItKeepsOnlyWhatAMachineNeeds", tag{"cpu"}, clause{"HAL-CPU-CONFINED"}, [] {
    need_processors();
    Machine machine;
    machine.receive();
    machine.memory((2u << 20) + cpu::kRegisterBytes);
    machine.send(cpu::Create{.processors = 2, .memory_bytes = 2u << 20,
                             .start = {.mode = cpu::Mode::x86_32_protected, .instruction = 0x1000}});
    expect(fatal(std::holds_alternative<cpu::Created>(machine.receive().value_or(cpu::Run{}))));
    auto status = status_of_child();
    expect(eq(status["NoNewPrivs"], std::string("1")));
    expect(eq(status["Seccomp"], std::string("2")));    // a filter
    expect(eq(status["CapEff"], std::string("0000000000000000")));
    // The descriptors it holds: three streams, the hypervisor, the machine, its processors.
    expect(le(std::stoi(status["FDSize"]), 64));
}};
