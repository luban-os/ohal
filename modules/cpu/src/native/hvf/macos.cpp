// Apple's Hypervisor.framework: a machine's processors on a Mac with Apple silicon, each on a thread, with the framework's
// GICv3. The calling program is signed with the entitlement com.apple.security.hypervisor. Once `create` has returned it
// is in a sandbox that allows nothing: it opens no file, reaches no network and starts no program. What an exit asks is
// openhal.cpu.hvf.guest's; PSCI is openhal.cpu.arm64's, since the framework gives the `hvc` and no more.
module;

#include <Hypervisor/Hypervisor.h>
#include <os/object.h>
#include <sys/sysctl.h>

// The sandbox's entry, which no header of the system declares (openkal-macos declares it so).
extern "C" int sandbox_init_with_parameters(const char* profile, unsigned long long flags, const char* const parameters[],
                                            char** errorbuf);

module openhal.cpu.hypervisor;

import std;
import openhal.cpu;
import openhal.cpu.arm64;
import openhal.cpu.hvf.guest;
import openhal.cpu.provider;

namespace openhal::cpu::hypervisor {

using namespace hvf;

namespace {

// Where openhal §8.4 puts the controller, and the lines of a machine: shared peripheral interrupts 0 to 63.
constexpr std::uint64_t kDistributor = 0xff000000, kRedistributors = 0xfd000000;
constexpr std::uint32_t kLines = 64, kFirstShared = 32, kMostProcessors = 128;
// EL1 with its own stack pointer, every exception masked.
constexpr std::uint64_t kStartingState = 0x3c5;

std::string failed(std::string_view what, hv_return_t result) {
    return std::format("{}: Hypervisor.framework answers {:#x}", what, static_cast<std::uint32_t>(result));
}

// Why no virtual machine can be had, for the person who asked: the framework's common answer said as what it
// means.
std::string none(hv_return_t result) {
    if (result != HV_UNSUPPORTED) return failed("this Mac gives no virtual machine", result);
    return "this Mac gives no virtual machine: neither it, nor the virtual machine it is, has one to give (HV_UNSUPPORTED)";
}

// Nothing allowed: no file, no network, no program. What is open stays open.
std::expected<void, std::string> confine() {
    char* error = nullptr;
    if (sandbox_init_with_parameters("(version 1)(deny default)", 0, nullptr, &error) == 0) return {};
    return std::unexpected(std::format("the sandbox cannot be entered: {}", error ? error : "no reason given"));
}

// A processor's registers, for the thread that owns it.
struct Held {
    hv_vcpu_t id;

    static hv_reg_t general(std::uint32_t n) { return static_cast<hv_reg_t>(static_cast<std::uint32_t>(HV_REG_X0) + n); }
    std::uint64_t x(std::uint32_t n) const {
        std::uint64_t value = 0;
        ::hv_vcpu_get_reg(id, general(n), &value);
        return value;
    }
    void set_x(std::uint32_t n, std::uint64_t value) { ::hv_vcpu_set_reg(id, general(n), value); }
    void advance() {
        std::uint64_t pc = 0;
        ::hv_vcpu_get_reg(id, HV_REG_PC, &pc);
        ::hv_vcpu_set_reg(id, HV_REG_PC, pc + 4);
    }
};

// What a processor begins with when it is turned on.
struct Entry {
    std::uint64_t pc { 0 }, x0 { 0 }, x1 { 0 };
    std::optional<std::uint64_t> stack;
};

struct Processor {
    hv_vcpu_t            id { 0 };
    hv_vcpu_exit_t*      exit { nullptr };
    std::atomic<bool>    made { false };
    std::uint64_t        control { 0 };    // SCTLR_EL1 as made: what every start begins with
    std::optional<Entry> entry;            // under the machine's `mutex_`
};

class Hvf final : public provider::Host {
public:
    Hvf(Hello hello, std::uint32_t address_bits)
        : hello_(std::move(hello)), address_bits_(address_bits),
          // Held until the next run of that processor, whether or not it is in the guest now.
          processors_({[this](std::uint32_t i) {
                           if (all_[i].made) ::hv_vcpus_exit(&all_[i].id, 1);
                       },
                       {}}) {}

    ~Hvf() override {
        stop();
        events_.reset();    // no line is raised from here on
    }

    Hello describe() const override { return hello_; }

    std::expected<void, std::vector<std::string>> create(const Create& create, std::span<std::byte> memory, provider::Say say) override;

    std::expected<std::uintptr_t, std::string> notify(const Notify& notify) override {
        const bool sized = notify.size == 1 || notify.size == 2 || notify.size == 4 || notify.size == 8;
        if (!sized || !made_) return std::unexpected("no event for a notify address: a machine, and a size of 1, 2, 4 or 8");
        const auto made = events_->notifier();
        if (!made) return std::unexpected(made.error());
        registers_.notify(notify.address, notify.size, made->signal);
        return made->stream;
    }

    std::expected<std::uintptr_t, std::string> interrupt(const Interrupt& interrupt) override {
        if (interrupt.line >= kLines || !made_) return std::unexpected("no event for an interrupt: a machine, and a line below 64");
        return events_->interrupt([this, id = kFirstShared + interrupt.line] {
            if (__builtin_available(macOS 15.0, *)) {    // an edge; the level's fall says nothing
                ::hv_gic_set_spi(id, true);
                ::hv_gic_set_spi(id, false);
            }
            ++raised_;
            processors_.wake();
        });
    }

    std::expected<void, std::string> share(const Register& shared) override {
        if (!made_ || processors_.ran()) return std::unexpected("a shared register is named after a machine and before it runs");
        return registers_.share(shared);
    }

    std::expected<void, std::string> place(std::uint64_t address, std::span<std::byte> memory) override {
        const auto r = ::hv_vm_map(memory.data(), address, memory.size(), HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC);
        if (r != HV_SUCCESS) return std::unexpected(failed("hv_vm_map", r));
        return {};
    }
    std::expected<void, std::string> withdraw(std::uint64_t address, std::span<std::byte> memory) override {
        if (const auto r = ::hv_vm_unmap(address, memory.size()); r != HV_SUCCESS) return std::unexpected(failed("hv_vm_unmap", r));
        return {};
    }

    void run() override { processors_.run(); }
    void pause() override { processors_.pause(); }
    void answer(const Answer& answer) override { processors_.answer(answer); }
    bool stop() override { return processors_.stop(); }

private:
    // Processor `index`, on the thread that will run it: the framework takes every call for it from there.
    std::expected<void, std::string> prepare(std::uint32_t index) {
        auto& p = all_[index];
        if (const auto r = ::hv_vcpu_create(&p.id, &p.exit, nullptr); r != HV_SUCCESS) return std::unexpected(failed("hv_vcpu_create", r));
        p.made = true;
        const std::uint64_t affinity = 0x80000000u | arm64::affinity(index);    // bit 31 of MPIDR_EL1 reads as one
        if (const auto r = ::hv_vcpu_set_sys_reg(p.id, HV_SYS_REG_MPIDR_EL1, affinity); r != HV_SUCCESS)
            return std::unexpected(failed("the processor's number", r));
        if (const auto r = ::hv_vcpu_get_sys_reg(p.id, HV_SYS_REG_SCTLR_EL1, &p.control); r != HV_SUCCESS)
            return std::unexpected(failed("the processor's state", r));
        return {};
    }

    // Waits until processor `index` is turned on, and gives it the state it starts with; false once the
    // machine is ending.
    bool begin(std::uint32_t index) {
        auto& p = all_[index];
        const auto turned_on = [this, &p] {
            const std::lock_guard lock(mutex_);
            return p.entry.has_value();
        };
        if (!processors_.wait(index, turned_on)) return false;
        const std::lock_guard lock(mutex_);
        const Entry entry = *std::exchange(p.entry, std::nullopt);
        ::hv_vcpu_set_sys_reg(p.id, HV_SYS_REG_SCTLR_EL1, p.control);
        ::hv_vcpu_set_reg(p.id, HV_REG_CPSR, kStartingState);
        if (entry.stack) ::hv_vcpu_set_sys_reg(p.id, HV_SYS_REG_SP_EL1, *entry.stack);
        ::hv_vcpu_set_reg(p.id, HV_REG_PC, entry.pc);
        Held held{p.id};
        held.set_x(0, entry.x0);
        held.set_x(1, entry.x1);
        psci_->started(index);
        return true;
    }

    // An `hvc` of processor `index`; false where it turned the processor off or ended the machine.
    bool call(std::uint32_t index, Held& held) {
        arm64::Psci::Outcome outcome;
        {
            const std::lock_guard lock(mutex_);
            outcome = psci_->call(index, held.x(0), held.x(1), held.x(2), held.x(3));
            if (outcome.action == arm64::Psci::Action::start)
                all_[outcome.processor].entry = Entry{.pc = outcome.entry, .x0 = outcome.context};
        }
        switch (outcome.action) {
            case arm64::Psci::Action::off:       return false;
            case arm64::Psci::Action::power_off: processors_.end(End::power_off, ""); return false;
            case arm64::Psci::Action::reset:     processors_.end(End::reboot, ""); return false;
            case arm64::Psci::Action::start:     processors_.wake(); break;
            case arm64::Psci::Action::none:      break;
        }
        held.set_x(0, outcome.result);
        return true;
    }

    // A `wfi` that leaves the guest waits until a line of the machine is raised, and at most a millisecond:
    // the framework's controller does not say when it has an interrupt for a processor, and a `wfi` may end
    // for no reason.
    void idle(std::uint32_t index, Held& held, const Wait& wait) {
        held.advance();
        if (wait.event) return;
        const auto seen = raised_.load();
        processors_.wait(index, [this, seen] { return raised_.load() != seen; },
                         std::chrono::steady_clock::now() + std::chrono::milliseconds(1));
    }

    void device(std::uint32_t index, std::uint64_t address, std::uint32_t size, bool write, std::uint64_t& value) {
        if (registers_.answer(address, size, write, value)) return;
        const auto answered = processors_.ask(index, {.space = Space::memory, .address = address, .size = size, .write = write, .value = value});
        if (!write) value = answered;
    }

    // One exception of the guest's; false where the processor does not go on.
    bool exception(std::uint32_t index, const hv_vcpu_exit_exception_t& exception) {
        Held held{all_[index].id};
        const auto asked = trapped(exception.syndrome, exception.physical_address);
        if (const auto* data = std::get_if<DataAccess>(&asked)) {
            carry(held, *data, [this, index](std::uint64_t at, std::uint32_t size, bool write, std::uint64_t& value) {
                device(index, at, size, write, value);
            });
        } else if (std::holds_alternative<Hypercall>(asked)) {
            return call(index, held);
        } else if (std::holds_alternative<SecureCall>(asked)) {
            held.set_x(0, ~0ull);    // not supported
            held.advance();
        } else if (const auto* wait = std::get_if<Wait>(&asked)) {
            idle(index, held, *wait);
        } else if (const auto* system = std::get_if<SystemAccess>(&asked)) {
            const auto& r = system->reg;
            if (noted_.first(r))
                std::println(std::cerr, "openhal-cpu: the system register S{}_{}_C{}_C{}_{} is not known and reads as zero",
                             r.op0, r.op1, r.crn, r.crm, r.op2);
            carry(held, *system);
        } else {
            processors_.end(End::fault, std::get<Unanswered>(asked).why);
            return false;
        }
        return true;
    }

    // Runs processor `index` until the guest turns it off or the machine ends.
    void run_until_off(std::uint32_t index) {
        const auto& p = all_[index];
        while (processors_.may_run(index)) {
            if (const auto r = ::hv_vcpu_run(p.id); r != HV_SUCCESS) return processors_.end(End::fault, failed("hv_vcpu_run", r));
            if (p.exit->reason == HV_EXIT_REASON_CANCELED) continue;
            if (p.exit->reason != HV_EXIT_REASON_EXCEPTION)
                return processors_.end(End::fault, std::format("the framework left the guest for reason {}",
                                                               static_cast<std::uint32_t>(p.exit->reason)));
            if (!exception(index, p.exit->exception)) return;
        }
    }

    void execute(std::uint32_t index) {
        while (begin(index)) run_until_off(index);
        all_[index].made = false;
        ::hv_vcpu_destroy(all_[index].id);
    }

    Hello                              hello_;
    std::uint32_t                      address_bits_;
    bool                               made_ { false };
    std::vector<Processor>             all_;
    std::mutex                         mutex_;    // of `psci_` and every processor's `entry`
    std::optional<arm64::Psci>         psci_;
    std::atomic<std::uint64_t>         raised_ { 0 };
    Noted                              noted_;
    provider::Registers                registers_;
    provider::Processors               processors_;
    std::optional<provider::Events>    events_ { std::in_place };
};

std::expected<void, std::vector<std::string>> Hvf::create(const Create& create, std::span<std::byte> memory, provider::Say say) {
    const auto why = [](std::string reason) { return std::unexpected(std::vector<std::string>{std::move(reason)}); };
    processors_.say_to(std::move(say));
    registers_.at(memory.subspan(create.memory_bytes));
    const std::uint64_t low = std::min(create.memory_bytes, kLowMemoryEnd);
    const std::uint64_t top = create.memory_bytes > low ? kHighMemoryStart + create.memory_bytes - low : kDistributor + (1u << 24);
    if (top > 1ull << address_bits_) return why(std::format("this Mac gives a machine addresses of {} bits, and these memories take more", address_bits_));

    if (__builtin_available(macOS 15.0, *)) {
        const auto config = ::hv_gic_config_create();
        ::hv_gic_config_set_distributor_base(config, kDistributor);
        ::hv_gic_config_set_redistributor_base(config, kRedistributors);
        const auto r = ::hv_gic_create(config);
        ::os_release(config);
        if (r != HV_SUCCESS) return why(failed("the machine's GICv3", r));
    }
    const std::array<std::array<std::uint64_t, 3>, 2> regions{{{0, low, 0}, {kHighMemoryStart, create.memory_bytes - low, low}}};
    for (const auto& [guest, bytes, offset] : regions) {
        if (bytes == 0) continue;
        const auto r = ::hv_vm_map(memory.data() + offset, guest, bytes, HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC);
        if (r != HV_SUCCESS) return why(failed("hv_vm_map", r));
    }
    all_ = std::vector<Processor>(create.processors);
    psci_.emplace(create.processors);
    all_[0].entry = Entry{.pc = create.start.instruction, .x0 = create.start.argument0, .x1 = create.start.argument1,
                          .stack = create.start.stack};
    const auto started = processors_.start(
        create.processors, [this](std::uint32_t i) { return prepare(i); }, [this](std::uint32_t i) { execute(i); });
    if (!started) return why(started.error());
    if (const auto confined = confine(); !confined) return why(confined.error());
    made_ = true;
    return {};
}

}  // namespace

std::expected<std::unique_ptr<provider::Host>, std::string> open() {
    if (__builtin_available(macOS 15.0, *)) {
    } else {
        return std::unexpected("this system has no interrupt controller for a virtual machine: macOS 15 or later is needed");
    }
    std::uint32_t bits = 0, processors = 0;
    if (const auto r = ::hv_vm_config_get_max_ipa_size(&bits); r != HV_SUCCESS) return std::unexpected(none(r));
    const auto config = ::hv_vm_config_create();
    ::hv_vm_config_set_ipa_size(config, bits);
    const auto made = ::hv_vm_create(config);
    ::os_release(config);
    if (made == HV_DENIED)
        return std::unexpected(failed("the program is not signed with com.apple.security.hypervisor (tools/sign-macos.sh)", made));
    if (made != HV_SUCCESS) return std::unexpected(none(made));
    if (const auto r = ::hv_vm_get_max_vcpu_count(&processors); r != HV_SUCCESS) return std::unexpected(failed("hv_vm_get_max_vcpu_count", r));
    std::uint64_t memory = 0;
    std::size_t length = sizeof memory;
    if (::sysctlbyname("hw.memsize", &memory, &length, nullptr, 0) != 0) return std::unexpected("this Mac does not say how much memory it has");
    const Hello hello{.backend = "hvf",
                      .processors = std::clamp(processors, 1u, kMostProcessors),
                      .memory_bytes = memory,
                      .modes = {Mode::arm64_el1},
                      .hardware = true};
    return std::make_unique<Hvf>(hello, bits);
}

}  // namespace openhal::cpu::hypervisor
