// openhal-cpu over the Windows Hypervisor Platform: how it counts, and what it keeps of its rights. Cases need an x86_64
// Windows whose Hypervisor Platform is on.
import std;
import mcpplibs.mtest;
import mcpplibs.os.process;
import openhal.cpu;
import openhal.cpu.harness;

using namespace mcpplibs::mtest;
using namespace openhal::cpu::harness;
namespace os = mcpplibs::os;
namespace cpu = openhal::cpu;

namespace {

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

// A Linux here cannot measure its time stamp counter and is told how fast it counts, so it is always said.
UTest CpuWhp__ItSaysHowFastTheCounterCounts{"CpuWhp.ItSaysHowFastTheCounterCounts", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    const auto hello = given("whp");
    expect(hello.counter_hz > 100'000'000u) << hello.counter_hz;
}};

UTest CpuWhp__ItKeepsOnlyWhatAMachineNeeds{"CpuWhp.ItKeepsOnlyWhatAMachineNeeds", tag{"cpu"}, clause{"HAL-CPU-CONFINED"}, [] {
    given("whp");
    Provider machine;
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
