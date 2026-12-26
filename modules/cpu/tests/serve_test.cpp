// openhal.cpu.provider's conversation, with a host of the test's own and the machine's side played here: what
// a message carries and the provider does not take is closed, a pause is answered when the processors are out
// of guest code, and an answer that nothing waits for is a fault.
import std;
import mcpplibs.mtest;
import openhal.cpu;
import openhal.cpu.provider;
import openkal.conn;
import openkal.fs;
import openkal.stream;
import openkal.timeout;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace openhal::cpu;

namespace {

// Gives a machine, and does nothing with it.
struct Nothing final : provider::Host {
    Hello describe() const override {
        return {.backend = "test", .processors = 1, .memory_bytes = kMemoryUnit, .modes = {Mode::x86_64_long}};
    }
    std::expected<void, std::vector<std::string>> create(const Create&, std::span<std::byte>, provider::Say) override { return {}; }
    std::expected<std::uintptr_t, std::string> notify(const Notify&) override { return std::unexpected("none"); }
    std::expected<std::uintptr_t, std::string> interrupt(const Interrupt&) override { return std::unexpected("none"); }
    std::expected<void, std::string> share(const Register&) override { return std::unexpected("none"); }
    std::expected<void, std::string> place(std::uint64_t, std::span<std::byte>) override { return {}; }
    std::expected<void, std::string> withdraw(std::uint64_t, std::span<std::byte>) override { return {}; }
    void run() override {}
    void pause() override {}
    void answer(const Answer&) override {}
    bool stop() override { return false; }
};

std::expected<std::unique_ptr<provider::Host>, std::string> open_nothing() { return std::make_unique<Nothing>(); }

// Released by a processor of `Late` each time it is in "guest code".
std::counting_semaphore<> inside{0};

// One processor, in "guest code" from `run` until it is brought out, which takes it a while: then it asks one
// thing of the machine before it parks, as a processor whose last exit was an access.
struct Late final : provider::Host {
    std::counting_semaphore<> out{0};
    provider::Processors      processors{{.leave = [this](std::uint32_t) { out.release(); }, .admit = {}}};

    Hello describe() const override {
        return {.backend = "test", .processors = 1, .memory_bytes = kMemoryUnit, .modes = {Mode::x86_64_long}};
    }
    std::expected<void, std::vector<std::string>> create(const Create&, std::span<std::byte>, provider::Say say) override {
        processors.say_to(std::move(say));
        const auto started = processors.start(1, [](std::uint32_t) -> std::expected<void, std::string> { return {}; }, [this](std::uint32_t i) {
            while (processors.may_run(i)) {
                inside.release();
                out.acquire();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                processors.ask(i, {.space = Space::port, .address = 0x80, .size = 1, .write = true, .value = 7});
            }
        });
        if (!started) return std::unexpected(std::vector<std::string>{started.error()});
        return {};
    }
    std::expected<std::uintptr_t, std::string> notify(const Notify&) override { return std::unexpected("none"); }
    std::expected<std::uintptr_t, std::string> interrupt(const Interrupt&) override { return std::unexpected("none"); }
    std::expected<void, std::string> share(const Register&) override { return std::unexpected("none"); }
    std::expected<void, std::string> place(std::uint64_t, std::span<std::byte>) override { return {}; }
    std::expected<void, std::string> withdraw(std::uint64_t, std::span<std::byte>) override { return {}; }
    void run() override { processors.run(); }
    void pause() override { processors.pause(); }
    void answer(const Answer& answer) override { processors.answer(answer); }
    bool stop() override { return processors.stop(); }
};

std::expected<std::unique_ptr<provider::Host>, std::string> open_late() { return std::make_unique<Late>(); }

// The machine's side of a provider served on a thread.
struct Machine {
    kal_conn    mine{}, theirs{};
    std::thread provider;
    int         status{-1};

    explicit Machine(provider::Open open = open_nothing) {
        if (kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) != kal_ok) return;
        provider = std::thread([this, open] {
            status = provider::serve(theirs.h, open);
            kal::conn::close(theirs);
        });
    }
    ~Machine() {
        kal::conn::close(mine);
        if (provider.joinable()) provider.join();
    }
    void say(const Message& message) {
        auto bytes = encode(message);
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), nullptr, 0};
        kal_uintptr sent = 0;
        expect(eq(kal_conn_send(mine, &out, &sent), int{kal_ok}));
    }
    void send(std::vector<std::byte> bytes, kal_handle carried) {
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &carried, 1};
        kal_uintptr sent = 0;
        expect(eq(kal_conn_send(mine, &out, &sent), int{kal_ok}));
    }
    std::optional<Message> receive() {
        std::array<std::byte, kMaxMessage> bytes;
        std::array<kal_handle, 4> handles;
        kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        if (kal_conn_recv(mine, &in) != kal_ok) return std::nullopt;
        auto message = decode(std::span(bytes).first(in.len));
        return message ? std::optional(*std::move(message)) : std::nullopt;
    }
};

// An end of a connection to carry, and the end that says whether it was closed.
struct Carried {
    kal_conn kept{}, sent{};
    Carried() { kal_conn_pair(kal::conn::stream.bits, &kept, &sent); }
    ~Carried() { kal::conn::close(kept); }
    // Sends the one end with `bytes`, and lets go of it here.
    void with(Machine& machine, std::vector<std::byte> bytes) {
        machine.send(std::move(bytes), kal_handle{kal::kind::stream, kal::conn::stream_of(sent).h});    // a connection is not passed as one
        kal::conn::close(sent);
    }
    // The other end reads the end of input: nobody holds the one that was sent.
    bool closed() {
        std::byte one{};
        return kal_timeout_read(kal::conn::stream_of(kept), &one, 1, 10'000'000'000) == 0;
    }
};

}  // namespace

UTest Serve__WhatIsCarriedAndNotTakenIsClosed{"Serve.WhatIsCarriedAndNotTakenIsClosed", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    Machine machine;
    expect(fatal(machine.provider.joinable()));
    expect(fatal(machine.receive().has_value()));    // what can be given

    const Create create{.processors = 1, .memory_bytes = kMemoryUnit, .start = {.mode = Mode::x86_64_long}};
    // In place of the memory file, something else.
    Carried wrong;
    wrong.with(machine, encode(Message{create}));
    auto answer = machine.receive();
    expect(fatal(answer.has_value() && std::holds_alternative<Refused>(*answer)));
    expect(wrong.closed());

    kal_file memory{};
    const auto how = (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits;
    expect(fatal(kal_fs_open(kal_dir{}, nullptr, 0, how, &memory) == kal_ok));
    expect(fatal(kal_fs_truncate(memory, kMemoryUnit + kRegisterBytes) == kal_ok));
    machine.send(encode(Message{create}), kal_handle{kal::kind::file, memory.h});
    kal_close(kal_handle{kal::kind::file, memory.h});
    answer = machine.receive();
    expect(fatal(answer.has_value() && std::holds_alternative<Created>(*answer)));

    // A second machine, with what came for it.
    Carried second;
    second.with(machine, encode(Message{create}));
    answer = machine.receive();
    expect(fatal(answer.has_value() && std::holds_alternative<Refused>(*answer)));
    expect(second.closed());

    // What is no message ends the provider, which keeps nothing of it.
    Carried nonsense;
    nonsense.with(machine, std::vector<std::byte>(8, std::byte{0xff}));
    expect(nonsense.closed());
    expect(!machine.receive().has_value());
    machine.provider.join();
    expect(eq(machine.status, 1));
}};

UTest Serve__APauseIsAnsweredWhenTheProcessorsAreOutAndAStrayAnswerIsAFault{"Serve.APauseIsAnsweredWhenTheProcessorsAreOutAndAStrayAnswerIsAFault",
    tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    Machine machine{open_late};
    expect(fatal(machine.receive().has_value()));    // what can be given
    kal_file memory{};
    const auto how = (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits;
    expect(fatal(kal_fs_open(kal_dir{}, nullptr, 0, how, &memory) == kal_ok));
    expect(fatal(kal_fs_truncate(memory, kMemoryUnit + kRegisterBytes) == kal_ok));
    const Create create{.processors = 1, .memory_bytes = kMemoryUnit, .start = {.mode = Mode::x86_64_long}};
    machine.send(encode(Message{create}), kal_handle{kal::kind::file, memory.h});
    kal_close(kal_handle{kal::kind::file, memory.h});
    auto answer = machine.receive();
    expect(fatal(answer.has_value() && std::holds_alternative<Created>(*answer)));

    // What the processor does until it is out is seen before the pause is answered.
    machine.say(Run{});
    expect(fatal(inside.try_acquire_for(std::chrono::seconds(10))));
    machine.say(Pause{});
    answer = machine.receive();
    expect(fatal(answer.has_value() && std::holds_alternative<Access>(*answer))) << "the processor's last access comes first";
    answer = machine.receive();
    expect(fatal(answer.has_value() && std::holds_alternative<Paused>(*answer)));
    machine.say(openhal::cpu::Answer{.processor = 0, .value = 0});

    // A second answer has no access to go to: kept, it would answer the next one, and every later one.
    machine.say(openhal::cpu::Answer{.processor = 0, .value = 1});
    machine.say(Pause{});
    answer = machine.receive();
    expect(fatal(answer.has_value() && std::holds_alternative<Ended>(*answer)));
    expect(std::get<Ended>(*answer).how == End::fault) << std::get<Ended>(*answer).reason;
    answer = machine.receive();
    expect(answer.has_value() && std::holds_alternative<Paused>(*answer));
}};
