// The KVM provider, started as a machine starts it: openhal's checks, and what it keeps of its rights.
// Cases need an x86_64 Linux with /dev/kvm and are skipped, with the provider's reason, where it says
// there is none.
import std;
import mcpplibs.mtest;
import mcpplibs.os.channel;
import mcpplibs.os.process;
import openhal.conformance;
import openhal.conformance.cpu;
import openhal.cpu;
import openkal.conn;
import openkal.event;
import openkal.fs;
import openkal.map;
import openkal.stream;
import openkal.types;

using namespace mcpplibs::mtest;
namespace os = mcpplibs::os;
namespace cpu = openhal::cpu;

namespace {

constexpr std::uint64_t kPatience = 5'000'000'000;    // a provider that says nothing this long is broken

// One provider and the machine's side of its connection.
struct Machine {
    os::channel::endpoint  mine;
    os::process::process   provider;
    kal_event              queue{};
    std::vector<kal_stream> events;
    std::span<std::byte>   mapped;
    kal_file               file{};

    Machine() {
        const auto program = std::getenv("MCPP_BIN_OPENHAL_CPU_KVM");
        if (!program) skip("the provider program is given by `mcpp test`");
        auto pair = os::channel::endpoint::pair();
        os::process::spawn_options options;
        options.program = program;
        options.input_channel = &pair->second;
        options.out = options.err = os::process::stdio::inherit;
        options.bound_lifetime = true;
        auto started = os::process::process::spawn(options);
        expect(fatal(started.has_value()));
        mine = std::move(pair->first);
        provider = std::move(*started);
        pair->second.close();
        expect(fatal(kal_event_open(&queue) == kal_ok));
    }
    std::span<std::byte> memory(std::uint64_t bytes) {
        if (bytes == 0) return mapped;
        void* region = nullptr;
        expect(fatal(kal_fs_open(kal_dir{}, nullptr, 0, (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits, &file) == kal_ok));
        expect(fatal(kal_fs_truncate(file, bytes) == kal_ok));
        expect(fatal(kal_map_file(file, 0, bytes, (kal::map::write | kal::map::shared).bits, &region) == kal_ok));
        return mapped = std::span(static_cast<std::byte*>(region), bytes);
    }
    void send(const cpu::Message& message) {
        auto bytes = cpu::encode(message);
        kal_handle handle{kal::kind::file, file.h};
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &handle, cpu::handles_of(message)};
        kal_uintptr sent = 0;
        kal_conn_send(kal_conn{mine.handle()}, &out, &sent);
    }
    // The bytes moved by one operation on the queue, or nothing when the provider stays silent.
    std::optional<kal_completion> waited() {
        kal_completion done{.size = sizeof(kal_completion)};
        if (kal_event_wait(queue, &done, 1, kPatience) == 1) return done;
        kal_event_cancel(queue, 1);
        kal_event_wait(queue, &done, 1, kPatience);
        return std::nullopt;
    }
    std::optional<cpu::Message> receive() {
        std::array<std::byte, cpu::kMaxMessage> bytes;
        std::array<kal_handle, 4> handles;
        kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        if (kal_event_recv(queue, kal_conn{mine.handle()}, &in, 1) != kal_ok) return std::nullopt;
        const auto done = waited();
        if (!done || done->result < 0) return std::nullopt;
        for (std::size_t i = 0; i < done->count; ++i) events.push_back(kal_stream{handles[i].h});
        auto message = cpu::decode(std::span(bytes).first(static_cast<std::size_t>(done->result)));
        if (!message) return std::nullopt;
        return *std::move(message);
    }
    bool wait(std::size_t event) {
        std::uint64_t count = 0;
        if (event >= events.size() || kal_event_read(queue, events[event], &count, sizeof count, 1) != kal_ok) return false;
        const auto done = waited();
        return done && done->result == sizeof count && count > 0;
    }
    bool signal(std::size_t event) {
        const std::uint64_t one = 1;
        return event < events.size() && kal_stream_write(events[event], &one, sizeof one) == sizeof one;
    }
};
static_assert(openhal::conformance::MachineHarness<Machine>);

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
