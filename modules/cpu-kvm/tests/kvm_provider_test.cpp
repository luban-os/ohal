// The KVM provider, started as a machine starts it: openhal's checks, and what it keeps of its rights.
// Cases need a Linux with KVM, x86_64 or arm64, and are skipped, with the provider's reason, where it says
// there is none. On x86_64 they run where /dev/kvm is, on arm64 in an emulated machine (tools/ci/arm64-kvm.sh).
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.cpu;
import openhal.cpu;
import openhal.cpu.harness;
import openhal.cpu.kvm;
import openhal.cpu.provider;
import mcpplibs.os.process;
import openkal.conn;
import openkal.datagram;
import openkal.process;

using namespace mcpplibs::mtest;
namespace cpu = openhal::cpu;
namespace os = mcpplibs::os;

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

// ── what is left of the provider's rights ───────────────────────────

kal_endpoint loopback(std::uint16_t port) {
    kal_endpoint e{};
    e.addr[0] = 127, e.addr[3] = 1;
    e.addr_len = 4;
    e.port = port;
    return e;
}

// Whether this program, started again as the child `name`, ran and ended well.
bool started(std::string_view name) {
    os::process::spawn_options options;
    const auto command = child_command(name);
    options.program = command.front();
    options.args.assign(command.begin() + 1, command.end());
    options.out = options.err = os::process::stdio::inherit;
    auto one = os::process::process::spawn(options);
    if (!one) return false;
    const auto status = one->wait();
    return status && status->success();
}

const child nothing{"openhal.cpu-kvm.nothing", [](std::vector<std::string>) { return 0; }};
const child sleeps{"openhal.cpu-kvm.sleeps", [](std::vector<std::string>) {
    while (std::cin.get() != std::char_traits<char>::eof()) {}
    return 0;
}};

// What a program might do with rights it kept, tried after one stage of giving them up: a line for each,
// `done` or `refused`.
struct Tries {
    std::string   told;
    std::string   file;                   // a file that is there, and can be written beside
    std::uint16_t port{0};                // of a listener on the loopback
    std::FILE*    before{nullptr};        // opened before the provider did anything

    void note(std::string_view stage, std::string_view what, bool done) {
        told += std::format("{} {}: {}\n", stage, what, done ? "done" : "refused");
    }
    void files_and_network(std::string_view stage) {
        note(stage, "read a file", std::ifstream(file).is_open());
        note(stage, "write a file", std::ofstream(file + ".new").is_open());
        note(stage, "connect", kal::conn::open(kal::conn::stream, kal::conn::at(loopback(port))).e == kal_ok);
        note(stage, "start a program", started("openhal.cpu-kvm.nothing"));
        std::clearerr(before);
        note(stage, "read what was open before", std::fgetc(before) >= 0);
    }
};

// The child: gives up its rights as the provider does, stage by stage, and tries. Its arguments are the
// file, the listener's port and the process group of a program it may try to end.
const child confined{"openhal.cpu-kvm.confined", [](std::vector<std::string> args) {
    Tries tries{.file = args.at(0), .port = static_cast<std::uint16_t>(std::stoul(args.at(1)))};
    // Several, so that the one read is not a number the provider's own next descriptor takes.
    for (int i = 0; i < 8; ++i) tries.before = std::fopen(tries.file.c_str(), "r");
    std::setbuf(tries.before, nullptr);
    auto host = openhal::cpu::kvm::open();
    if (!host) return std::println("none: {}", host.error()), 0;
    tries.files_and_network("opened");

    constexpr std::uint64_t kGuest = 2u << 20;
    const std::size_t bytes = kGuest + cpu::kRegisterBytes;
    constexpr std::size_t kPage = 65536;    // the largest a Linux here has
    std::vector<std::byte> room(bytes + kPage);
    void* at = room.data();
    std::size_t left = room.size();
    auto* memory = static_cast<std::byte*>(std::align(kPage, bytes, at, left));
    const auto made = (*host)->create({.processors = 2, .memory_bytes = kGuest,
                                       .start = {.mode = (*host)->describe().modes.front(), .instruction = 0x1000}},
                                      {memory, bytes}, [](const cpu::Message&) {});
    if (!made) return std::println("none: {}", made.error().front()), 0;
    tries.files_and_network("created");
    const auto datagrams = kal::datagram::open();
    tries.note("created", "send a datagram", datagrams.e == kal_ok && kal::datagram::send_to(datagrams.d, "x", 1, loopback(tries.port)) == 1);
    tries.note("created", "signal another program", kal_process_job_terminate(kal_job{std::stoul(args.at(2))}) == kal_ok);
    std::print("{}", tries.told);
    std::fflush(nullptr);
    return 0;
}};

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
    const auto first = machine.receive();
    const auto* hello = first ? std::get_if<cpu::Hello>(&*first) : nullptr;
    expect(fatal(hello && !hello->modes.empty()));
    machine.memory((2u << 20) + cpu::kRegisterBytes);
    machine.send(cpu::Create{.processors = 2, .memory_bytes = 2u << 20,
                             .start = {.mode = hello->modes.front(), .instruction = 0x1000}});
    expect(fatal(std::holds_alternative<cpu::Created>(machine.receive().value_or(cpu::Run{}))));
    auto status = status_of_child();
    expect(eq(status["NoNewPrivs"], std::string("1")));
    expect(eq(status["Seccomp"], std::string("2")));    // a filter
    expect(eq(status["CapEff"], std::string("0000000000000000")));
    // The descriptors it holds: three streams, the hypervisor, the machine, its processors.
    expect(le(std::stoi(status["FDSize"]), 64));
}};

UTest CpuKvm__WhatItGaveUpIsRefused{"CpuKvm.WhatItGaveUpIsRefused", tag{"cpu"}, clause{"HAL-CPU-CONFINED"}, [] {
    need_processors();
    const auto file = temp_dir() / "there";
    std::ofstream(file) << "something\n";
    const auto address = loopback(0);
    const auto listener = kal::conn::listen(kal::conn::stream, kal::conn::at(address));
    expect(fatal(listener.e == kal_ok));
    // A program in a group of its own, which the child tries to end.
    os::process::spawn_options options;
    const auto command = child_command("openhal.cpu-kvm.sleeps");
    options.program = command.front();
    options.args.assign(command.begin() + 1, command.end());
    options.in = os::process::stdio::pipe;
    options.out = options.err = os::process::stdio::inherit;
    options.own_unit = true;
    options.bound_lifetime = true;
    auto sleeper = os::process::process::spawn(options);
    expect(fatal(sleeper.has_value()));

    const auto confinement = child_command("openhal.cpu-kvm.confined", std::vector<std::string>{
        file.string(), std::to_string(kal::conn::local(listener.l).ep.port), std::to_string(sleeper->id())});
    options = {};
    options.program = confinement.front();
    options.args.assign(confinement.begin() + 1, confinement.end());
    options.err = os::process::stdio::inherit;
    auto one = os::process::process::spawn(options);
    expect(fatal(one.has_value()));
    std::string told;
    for (auto part = one->read_output(); part && !part->empty(); part = one->read_output()) told += *part;
    const auto status = one->wait();
    expect(fatal(status && status->success())) << told;

    // Linux knows TCP among a program's rights from 6.7: before that a connection is refused only once the
    // system calls are.
    int major = 0, minor = 0;
    char dot = 0;
    std::ifstream("/proc/sys/kernel/osrelease") >> major >> dot >> minor;
    std::vector<std::string> refused{"opened read a file", "opened write a file", "opened start a program",
                                     "opened read what was open before", "created read a file", "created write a file",
                                     "created connect", "created start a program", "created read what was open before",
                                     "created send a datagram", "created signal another program"};
    if (major > 6 || (major == 6 && minor >= 7)) refused.push_back("opened connect");
    for (const auto& what : refused) expect(told.contains(what + ": refused\n")) << what << "\n" << told;
    const auto ended = sleeper->try_wait();
    expect(ended && !*ended) << "the other program runs on";
    sleeper->close_input();
    expect(sleeper->wait().has_value());
    kal::conn::close(listener.l);
}};
