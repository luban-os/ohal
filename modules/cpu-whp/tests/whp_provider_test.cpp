// The Windows provider, started as a machine starts it: openhal's checks, and what it keeps of its rights.
// Cases need an x86_64 Windows whose Hypervisor Platform is on and are skipped, with the provider's reason,
// where it says there is none.
import std;
import mcpplibs.mtest;
import mcpplibs.os.process;
import openhal.conformance;
import openhal.conformance.cpu;
import openhal.cpu;
import openhal.cpu.harness;

using namespace mcpplibs::mtest;
namespace os = mcpplibs::os;
namespace cpu = openhal::cpu;

namespace {

using Harness = openhal::cpu::harness::Machine;

// One provider and the machine's side of its connection.
struct Machine : Harness {
    static std::filesystem::path program() {
        const auto path = std::getenv("MCPP_BIN_OPENHAL_CPU_WHP");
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

// The integrity level of the process `pid`, as this system shows it to another program (S-1-16-<level>).
std::string integrity_of(std::uint64_t pid) {
    static constexpr std::string_view kScript = R"ps(
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Security.Principal;
public static class Label {
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, uint pid);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool GetTokenInformation(IntPtr token, int kind, IntPtr buffer, int size, out int needed);
    public static string Of(uint pid) {
        IntPtr token;
        if (!OpenProcessToken(OpenProcess(0x1000, false, pid), 0x0008, out token)) return "no token";
        IntPtr buffer = Marshal.AllocHGlobal(256);
        int needed;
        if (!GetTokenInformation(token, 25, buffer, 256, out needed)) return "no label";
        return new SecurityIdentifier(Marshal.ReadIntPtr(buffer)).Value;
    }
}
'@
[Label]::Of()ps";
    os::process::spawn_options options;
    options.program = "powershell.exe";
    if (const auto root = std::getenv("SystemRoot")) options.program = std::filesystem::path(root) / "System32/WindowsPowerShell/v1.0/powershell.exe";
    options.args = {"-NoProfile", "-NonInteractive", "-Command", std::format("{}{})", kScript, pid)};
    const auto ran = os::process::run(std::move(options));
    if (!ran) return "PowerShell cannot be started";
    auto out = ran->out + ran->err;
    while (!out.empty() && std::string_view(" \r\n").contains(out.back())) out.pop_back();
    return out;
}

}  // namespace

UTest CpuWhp__TheConversationHolds{"CpuWhp.TheConversationHolds", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto report = openhal::conformance::check_processors(machine);
    expect(report.ok()) << told(report);
}};

// A Linux here cannot measure its time stamp counter and is told how fast it counts, so it is always said.
UTest CpuWhp__ItSaysHowFastTheCounterCounts{"CpuWhp.ItSaysHowFastTheCounterCounts", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto first = machine.receive();
    expect(fatal(first.has_value()));
    const auto* hello = std::get_if<cpu::Hello>(&*first);
    expect(fatal(hello != nullptr));
    expect(hello->counter_hz > 100'000'000u) << hello->counter_hz;
}};

UTest CpuWhp__AGuestsAccessesEventsAndEnd{"CpuWhp.AGuestsAccessesEventsAndEnd", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto report = openhal::conformance::check_guest(machine);
    expect(report.ok()) << told(report);
}};

UTest CpuWhp__TheOtherProcessorsAreStarted{"CpuWhp.TheOtherProcessorsAreStarted", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    need_processors();
    Machine machine;
    const auto report = openhal::conformance::check_start(machine);
    expect(report.ok()) << told(report);
}};

UTest CpuWhp__ItKeepsOnlyWhatAMachineNeeds{"CpuWhp.ItKeepsOnlyWhatAMachineNeeds", tag{"cpu"}, clause{"HAL-CPU-CONFINED"}, [] {
    need_processors();
    Machine machine;
    machine.receive();
    machine.memory((2u << 20) + cpu::kRegisterBytes);
    machine.send(cpu::Create{.processors = 2, .memory_bytes = 2u << 20,
                             .start = {.mode = cpu::Mode::x86_32_protected, .instruction = 0x1000}});
    const auto made = machine.receive();
    expect(fatal(made.has_value()));
    if (const auto* refused = std::get_if<cpu::Refused>(&*made)) expect(false) << refused->reasons.front();
    expect(fatal(std::holds_alternative<cpu::Created>(*made)));
    expect(eq(integrity_of(machine.pid()), std::string("S-1-16-4096")));    // low
}};
