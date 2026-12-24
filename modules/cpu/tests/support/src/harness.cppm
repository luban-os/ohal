// openhal.cpu.harness: whoever runs a machine, as the tests of a provider stand for it: the program started
// with one end of a connection as its input, the memory file made and mapped, the events read and signalled.
export module openhal.cpu.harness;

import std;
import mcpplibs.mtest;
import mcpplibs.os.channel;
import mcpplibs.os.process;
import openhal.conformance;
import openhal.conformance.cpu;
import openhal.cpu;

export namespace openhal::cpu::harness {

// One provider and the machine's side of its connection. A step that cannot be taken answers nothing.
class Machine {
public:
    // The provider program at `program`, ended with this object. `error` says why none was started.
    explicit Machine(const std::filesystem::path& program);
    Machine(const Machine&) = delete;
    ~Machine();

    const std::string& error() const { return error_; }
    std::uint64_t pid() const { return provider_.id(); }

    std::span<std::byte> memory(std::uint64_t bytes);
    void send(const Message& message);
    std::optional<Message> receive();    // within `kPatience`
    bool wait(std::size_t event);
    bool signal(std::size_t event);

    // How long a provider that says nothing is waited for.
    static constexpr std::uint64_t kPatience = 10'000'000'000;

private:
    struct State;
    mcpplibs::os::channel::endpoint mine_;
    mcpplibs::os::process::process  provider_;
    std::unique_ptr<State>          state_;
    std::string                     error_;
};

// The provider this package builds, openhal-cpu, and the machine's side of its connection.
struct Provider : Machine {
    Provider();
};

// What the provider gives here. The case is skipped, with the provider's reason, where that is nothing, and where another
// hypervisor than `backend` is this system's.
Hello given(std::string_view backend = {});

// Every check that failed, in a line.
std::string told(const openhal::conformance::Report& report);

}  // namespace openhal::cpu::harness

module :private;

import openkal.conn;
import openkal.event;
import openkal.fs;
import openkal.map;
import openkal.stream;
import openkal.types;

namespace openhal::cpu::harness {

namespace os = mcpplibs::os;

struct Machine::State {
    kal_event               queue{};
    std::vector<kal_stream> events;
    std::span<std::byte>    mapped;
    kal_file                file{};

    // The result of the one operation that was submitted, or nothing when the provider stays silent.
    std::optional<kal_completion> waited() {
        kal_completion done{.size = sizeof(kal_completion)};
        if (kal_event_wait(queue, &done, 1, kPatience) == 1) return done;
        kal_event_cancel(queue, 1);
        kal_event_wait(queue, &done, 1, kPatience);
        return std::nullopt;
    }
    bool map(std::uint64_t bytes) {
        void* region = nullptr;
        const auto how = (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits;
        if (kal_fs_open(kal_dir{}, nullptr, 0, how, &file) != kal_ok || kal_fs_truncate(file, bytes) != kal_ok
            || kal_map_file(file, 0, bytes, (kal::map::write | kal::map::shared).bits, &region) != kal_ok)
            return false;
        mapped = std::span(static_cast<std::byte*>(region), static_cast<std::size_t>(bytes));
        return true;
    }
};

Machine::Machine(const std::filesystem::path& program) : state_(std::make_unique<State>()) {
    auto pair = os::channel::endpoint::pair();
    if (!pair) {
        error_ = "no connection for a provider";
        return;
    }
    os::process::spawn_options options;
    options.program = program;
    options.input_channel = &pair->second;
    options.out = options.err = os::process::stdio::inherit;
    options.bound_lifetime = true;
    auto started = os::process::process::spawn(options);
    if (!started || kal_event_open(&state_->queue) != kal_ok) {
        error_ = std::format("{} cannot be started", program.string());
        return;
    }
    mine_ = std::move(pair->first);
    provider_ = std::move(*started);
    pair->second.close();
}

Machine::~Machine() {
    if (!state_->mapped.empty()) kal_map_release(state_->mapped.data(), state_->mapped.size());
}

std::span<std::byte> Machine::memory(std::uint64_t bytes) {
    if (bytes != 0 && !state_->map(bytes)) return {};
    return state_->mapped;
}

void Machine::send(const Message& message) {
    auto bytes = encode(message);
    kal_handle handle{kal::kind::file, state_->file.h};
    const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &handle, static_cast<kal_uintptr>(handles_of(message))};
    kal_uintptr sent = 0;
    kal_conn_send(kal_conn{mine_.handle()}, &out, &sent);
}

std::optional<Message> Machine::receive() {
    std::array<std::byte, kMaxMessage> bytes;
    std::array<kal_handle, 4> handles;
    kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
    if (kal_event_recv(state_->queue, kal_conn{mine_.handle()}, &in, 1) != kal_ok) return std::nullopt;
    const auto done = state_->waited();
    if (!done || done->result < 0) return std::nullopt;
    for (std::size_t i = 0; i < done->count; ++i) state_->events.push_back(kal_stream{handles[i].h});
    auto message = decode(std::span(bytes).first(static_cast<std::size_t>(done->result)));
    if (!message) return std::nullopt;
    return *std::move(message);
}

bool Machine::wait(std::size_t event) {
    std::uint64_t count = 0;
    if (event >= state_->events.size() || kal_event_read(state_->queue, state_->events[event], &count, sizeof count, 1) != kal_ok)
        return false;
    const auto done = state_->waited();
    return done && done->result == sizeof count && count > 0;
}

bool Machine::signal(std::size_t event) {
    const std::uint64_t one = 1;
    return event < state_->events.size() && kal_stream_write(state_->events[event], &one, sizeof one) == sizeof one;
}

static_assert(conformance::MachineHarness<Machine>);

Provider::Provider() : Machine([] {
    const auto path = std::getenv("MCPP_BIN_OPENHAL_CPU");
    if (!path) mcpplibs::mtest::skip("the provider program is given by `mcpp test`");
    return std::filesystem::path{path};
}()) {
    mcpplibs::mtest::expect(mcpplibs::mtest::fatal(error().empty())) << error();
}

Hello given(std::string_view backend) {
    using namespace mcpplibs::mtest;
    Provider   probe;
    const auto first = probe.receive();
    expect(fatal(first.has_value()));
    if (const auto* refused = std::get_if<Refused>(&*first)) skip(refused->reasons.front());
    const auto* hello = std::get_if<Hello>(&*first);
    expect(fatal(hello != nullptr));
    if (!backend.empty() && hello->backend != backend) skip(std::format("the hypervisor here is {}", hello->backend));
    return *hello;
}

std::string told(const openhal::conformance::Report& report) {
    std::string all;
    for (const auto& f : report.failed) all += f + "; ";
    return all;
}

}  // namespace openhal::cpu::harness
