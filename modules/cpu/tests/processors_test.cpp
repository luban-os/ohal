// openhal.cpu.provider's processors, run by threads of the test's own in place of a hypervisor.
import std;
import mcpplibs.mtest;
import openhal.cpu;
import openhal.cpu.provider;

using namespace mcpplibs::mtest;
using namespace openhal::cpu;

namespace {

std::expected<void, std::string> made(std::uint32_t) { return {}; }

}  // namespace

// What `leave` reaches into is the provider's to delete once `stop` returned: nothing calls it after, the
// destructor included.
UTest Processors__NoneIsBroughtOutOnceStopReturned{"Processors.NoneIsBroughtOutOnceStopReturned", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    std::atomic<bool> deleted{false};
    std::atomic<int> late{0};
    {
        provider::Processors processors{{.leave = [&](std::uint32_t) { late += deleted.load(); }, .admit = {}}};
        processors.say_to([](const Message&) {});
        expect(fatal(processors.start(2, made, [&](std::uint32_t i) {
            while (processors.may_run(i)) std::this_thread::yield();
        }).has_value()));
        processors.run();
        processors.stop();
        deleted = true;
    }
    expect(eq(late.load(), 0));
}};

UTest Processors__NothingIsAskedOnceTheMachineEnded{"Processors.NothingIsAskedOnceTheMachineEnded", tag{"cpu"}, clause{"HAL-CPU-PROCESSORS"}, [] {
    std::mutex mutex;
    std::vector<std::string> said;
    std::binary_semaphore over{0};
    provider::Processors processors{{.leave = [](std::uint32_t) {}, .admit = {}}};
    processors.say_to([&](const Message& m) {
        const std::scoped_lock held{mutex};
        said.emplace_back(std::holds_alternative<Ended>(m) ? "ended" : std::holds_alternative<Access>(m) ? "access" : "another");
    });
    expect(fatal(processors.start(1, made, [&](std::uint32_t i) {
        if (processors.may_run(i)) {
            processors.end(End::power_off, "off");
            processors.ask(i, {.space = Space::port, .address = 0x80, .size = 1, .write = true, .value = 1});
        }
        over.release();
    }).has_value()));
    processors.run();
    over.acquire();
    processors.stop();
    const std::scoped_lock held{mutex};
    expect(said == std::vector<std::string>{"ended"}) << said.size();
}};
