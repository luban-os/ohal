// KVM: a machine's processors on Linux, and the rights that are given up for them. What one architecture makes of a
// machine is `openhal.cpu.kvm.arch`'s.
//
// Once `open` has returned, the calling thread and those it starts have no descriptor but the three streams and the
// hypervisor's, can open no file, start no program and, from Linux 6.7, open no TCP connection. Once `create` has, no
// thread of the process can make a system call but those that run processors and carry messages: no socket, and no
// signal to another process.
//
// The provider is a program for one system and relies on its openkal implementation, openkal-linux,
// where openkal has no word: an event is an eventfd, handed on as an openkal stream because a stream
// handle there is the descriptor (src/serve.cpp), and the calls the filter allows are those that
// implementation and the C library make.
module;

#include <cstddef>
#include <errno.h>
#include <fcntl.h>
// The C library's signal header first, and the kernel's copy of the same structures left out: on arm64
// linux/kvm.h reaches asm/sigcontext.h, which declares what signal.h declared.
#include <signal.h>
#ifdef __aarch64__
#define __ASM_SIGCONTEXT_H
#endif
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/kvm.h>
#include <linux/seccomp.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

module openhal.cpu.hypervisor;

import std;
import openhal.cpu;
import openhal.cpu.kvm.arch;
import openhal.cpu.provider;

namespace openhal::cpu::hypervisor {

namespace arch = kvm::arch;

namespace {

std::string failed(std::string_view what) { return std::format("{}: {}", what, ::strerror(errno)); }

// ── giving up rights ────────────────────────────────────────────────

// Calls newer than some C libraries' headers, whose numbers every architecture here shares (Linux 5.9 and
// 5.13).
constexpr long kCloseRange = 436, kLandlockCreateRuleset = 444, kLandlockRestrictSelf = 446;
constexpr unsigned kLandlockAbiVersion = 1;    // the flag that asks the version

// No new privileges, no capability, no file and no TCP port: before the first message is read.
bool give_up_files() {
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct none[2]{};
    ::syscall(SYS_capset, &header, none);
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return false;
    const long abi = ::syscall(kLandlockCreateRuleset, nullptr, 0, kLandlockAbiVersion);
    if (abi < 1) return false;
    // Every access right of the version there is, and no rule that grants one.
    constexpr std::array<std::uint64_t, 5> by_version{(1ull << 13) - 1, (1ull << 14) - 1, (1ull << 15) - 1,
                                                      (1ull << 15) - 1, (1ull << 16) - 1};
    const struct { std::uint64_t files, net; } handled{by_version[static_cast<std::size_t>(std::min(abi, 5l) - 1)], 3};
    const long ruleset = ::syscall(kLandlockCreateRuleset, &handled, abi >= 4 ? sizeof handled : sizeof handled.files, 0);
    if (ruleset < 0) return false;
    const bool held = ::syscall(kLandlockRestrictSelf, ruleset, 0) == 0;
    ::close(static_cast<int>(ruleset));
    return held;
}

// Only what running the processors and carrying messages takes; of the device controls, KVM's alone, and
// of signals, those to this process's own threads. Everything else answers "not permitted". For every thread.
bool give_up_calls(std::uint32_t audit) {
    static constexpr std::array kAllowed{
        SYS_read, SYS_write, SYS_readv, SYS_writev, SYS_close, SYS_sendmsg, SYS_recvmsg, SYS_mmap, SYS_munmap, SYS_fstat,
        SYS_mprotect, SYS_mremap, SYS_madvise, SYS_brk, SYS_futex, SYS_rt_sigreturn, SYS_rt_sigprocmask,
        SYS_rt_sigaction, SYS_gettid, SYS_getpid, SYS_exit, SYS_exit_group, SYS_eventfd2,
        SYS_sched_yield, SYS_clock_gettime, SYS_clock_nanosleep, SYS_nanosleep, SYS_restart_syscall, SYS_getsockopt};
    std::vector<sock_filter> program{
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, audit, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        // ioctl: the type byte of the request is KVM's.
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_ioctl, 0, 5),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[1])),
        BPF_STMT(BPF_ALU | BPF_AND | BPF_K, 0xff00),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, KVMIO << 8, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
        // tgkill: the process named is this one.
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_tgkill, 0, 4),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0])),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<std::uint32_t>(::getpid()), 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM)};
    for (const auto number : kAllowed) {
        program.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<std::uint32_t>(number), 0, 1));
        program.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    }
    program.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM));
    const sock_fprog filter{static_cast<unsigned short>(program.size()), program.data()};
    return ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &filter) == 0;
}

// ── KVM ─────────────────────────────────────────────────────────────

struct Vcpu {
    int      fd { -1 };
    kvm_run* run { nullptr };
    pid_t    thread { 0 };
};

class Kvm final : public provider::Host {
public:
    Kvm(int kvm, Hello hello, int run_bytes, arch::Machine architecture)
        : kvm_(kvm), hello_(std::move(hello)), run_bytes_(run_bytes), architecture_(std::move(architecture)),
          // A processor in KVM_RUN is brought out of it by a signal, and one that is about to enter it by
          // `immediate_exit`. The signal is sent by the call the filter knows: a C library's pthread_kill
          // is not the same call everywhere.
          processors_({[this](std::uint32_t i) {
                           vcpus_[i].run->immediate_exit = 1;
                           ::syscall(SYS_tgkill, ::getpid(), vcpus_[i].thread, SIGUSR1);
                       },
                       [this](std::uint32_t i) { vcpus_[i].run->immediate_exit = 0; }}) {}
    ~Kvm() override { stop(); }

    Hello describe() const override { return hello_; }

    std::expected<void, std::vector<std::string>> create(const Create& create, std::span<std::byte> memory, provider::Say say) override;

    std::expected<std::uintptr_t, std::string> notify(const Notify& notify) override {
        const bool sized = notify.size == 1 || notify.size == 2 || notify.size == 4 || notify.size == 8;
        const int event = sized && vm_ >= 0 ? ::eventfd(0, EFD_CLOEXEC) : -1;
        if (event < 0) return std::unexpected("no event for a notify address: a machine, and a size of 1, 2, 4 or 8");
        kvm_ioeventfd at{};
        at.addr = notify.address;
        at.len = notify.size;
        at.fd = event;
        if (::ioctl(vm_, KVM_IOEVENTFD, &at) != 0) {
            const auto why = failed("KVM_IOEVENTFD");
            ::close(event);
            return std::unexpected(why);
        }
        return static_cast<std::uintptr_t>(event);    // openkal-linux's stream is the descriptor
    }

    std::expected<std::uintptr_t, std::string> interrupt(const Interrupt& interrupt) override {
        const int event = interrupt.line < architecture_.lines && vm_ >= 0 ? ::eventfd(0, EFD_CLOEXEC) : -1;
        if (event < 0)
            return std::unexpected(std::format("no event for an interrupt: a machine, and a line below {}", architecture_.lines));
        kvm_irqfd line{};
        line.fd = static_cast<std::uint32_t>(event);
        line.gsi = interrupt.line;
        if (::ioctl(vm_, KVM_IRQFD, &line) != 0) {
            const auto why = failed("KVM_IRQFD");
            ::close(event);
            return std::unexpected(why);
        }
        return static_cast<std::uintptr_t>(event);
    }

    std::expected<void, std::string> share(const Register& shared) override {
        if (vm_ < 0 || processors_.ran()) return std::unexpected("a shared register is named after a machine and before it runs");
        return registers_.share(shared);
    }

    std::expected<void, std::string> place(std::uint64_t address, std::span<std::byte> memory) override {
        std::uint32_t slot = kFirstPlaced;
        while (std::ranges::contains(placed_ | std::views::values, slot)) ++slot;
        if (const auto r = region(slot, address, memory, memory.size()); !r) return r;
        placed_.emplace(address, slot);
        return {};
    }
    std::expected<void, std::string> withdraw(std::uint64_t address, std::span<std::byte> memory) override {
        const auto gone = region(placed_.at(address), address, memory, 0);
        if (gone) placed_.erase(address);
        return gone;
    }

    void run() override { processors_.run(); }
    void pause() override { processors_.pause(); }
    void answer(const Answer& answer) override { processors_.answer(answer); }
    bool stop() override { return processors_.stop(); }

private:
    // The memory of the slots a machine begins with, and those after them.
    static constexpr std::uint32_t kFirstPlaced = 2;
    std::expected<void, std::string> region(std::uint32_t slot, std::uint64_t address, std::span<std::byte> memory, std::uint64_t bytes) const {
        kvm_userspace_memory_region r{slot, 0, address, bytes, reinterpret_cast<std::uint64_t>(memory.data())};
        if (::ioctl(vm_, KVM_SET_USER_MEMORY_REGION, &r) != 0) return std::unexpected(failed("KVM_SET_USER_MEMORY_REGION"));
        return {};
    }

    void port_access(std::uint32_t index, kvm_run& run) {
        auto* data = reinterpret_cast<std::uint8_t*>(&run) + run.io.data_offset;
        const bool write = run.io.direction == KVM_EXIT_IO_OUT;
        for (std::uint32_t i = 0; i < run.io.count; ++i, data += run.io.size) {
            std::uint64_t value = 0;
            if (write) std::memcpy(&value, data, run.io.size);
            value = processors_.ask(index, {.space = Space::port, .address = run.io.port, .size = run.io.size, .write = write, .value = value});
            if (!write) std::memcpy(data, &value, run.io.size);
        }
    }

    void memory_access(std::uint32_t index, kvm_run& run) {
        const std::uint32_t size = std::min<std::uint32_t>(run.mmio.len, 8);
        const bool write = run.mmio.is_write != 0;
        std::uint64_t value = 0;
        if (write) std::memcpy(&value, run.mmio.data, size);
        if (registers_.answer(run.mmio.phys_addr, size, write, value)) {
            if (!write) std::memcpy(run.mmio.data, &value, size);
            return;
        }
        value = processors_.ask(index, {.space = Space::memory, .address = run.mmio.phys_addr, .size = size, .write = write, .value = value});
        if (!write) std::memcpy(run.mmio.data, &value, size);
    }

    void execute(std::uint32_t index) {
        const auto& p = vcpus_[index];
        while (processors_.may_run(index)) {
            if (::ioctl(p.fd, KVM_RUN, 0) != 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                return processors_.end(End::fault, failed("KVM_RUN"));
            }
            switch (p.run->exit_reason) {
                case KVM_EXIT_IO:       port_access(index, *p.run); break;
                case KVM_EXIT_MMIO:     memory_access(index, *p.run); break;
                case KVM_EXIT_INTR:     break;
                case KVM_EXIT_SHUTDOWN: return processors_.end(End::crashed, "a triple fault");
                case KVM_EXIT_SYSTEM_EVENT: return system_event(p.run->system_event.type);
                default: return processors_.end(End::fault, std::format("KVM left the guest for reason {}", p.run->exit_reason));
            }
        }
    }

    void system_event(std::uint32_t type) {
        if (type == KVM_SYSTEM_EVENT_SHUTDOWN) return processors_.end(End::power_off, "");
        if (type == KVM_SYSTEM_EVENT_RESET) return processors_.end(End::reboot, "");
        processors_.end(End::crashed, "the guest said so");
    }

    int                    kvm_;
    int                    vm_ { -1 };
    Hello                  hello_;
    int                    run_bytes_;
    arch::Machine          architecture_;
    provider::Registers    registers_;
    std::map<std::uint64_t, std::uint32_t> placed_;    // the slot of what lies at an address
    std::vector<Vcpu>      vcpus_;          // made before their threads are
    provider::Processors   processors_;
};

std::expected<void, std::vector<std::string>> Kvm::create(const Create& create, std::span<std::byte> memory, provider::Say say) {
    const auto why = [](std::string reason) { return std::unexpected(std::vector<std::string>{std::move(reason)}); };
    processors_.say_to(std::move(say));
    registers_.at(memory.subspan(create.memory_bytes));
    const int vm = static_cast<int>(::ioctl(kvm_, KVM_CREATE_VM, 0));
    if (vm < 0) return why(failed("KVM_CREATE_VM"));
    vm_ = vm;
    const auto controllers = arch::make_controllers(vm, create.processors);
    if (!controllers) return why(controllers.error());
    const std::uint64_t low = std::min(create.memory_bytes, kLowMemoryEnd);
    const std::array<std::array<std::uint64_t, 3>, 2> regions{{{0, low, 0}, {kHighMemoryStart, create.memory_bytes - low, low}}};
    for (std::uint32_t slot = 0; slot < regions.size(); ++slot) {
        const auto [guest, bytes, offset] = regions[slot];
        if (bytes == 0) continue;
        if (const auto r = region(slot, guest, memory.subspan(offset), bytes); !r) return why(r.error());
    }
    for (std::uint32_t i = 0; i < create.processors; ++i) {
        Vcpu p;
        p.fd = static_cast<int>(::ioctl(vm, KVM_CREATE_VCPU, i));
        if (p.fd < 0) return why(failed("KVM_CREATE_VCPU"));
        void* run = ::mmap(nullptr, static_cast<std::size_t>(run_bytes_), PROT_READ | PROT_WRITE, MAP_SHARED, p.fd, 0);
        if (run == MAP_FAILED) return why(failed("a processor's state"));
        p.run = static_cast<kvm_run*>(run);
        if (auto made = arch::make_processor(kvm_, vm, p.fd, i, create.start); !made) return why(made.error());
        vcpus_.push_back(p);
    }
    if (auto made = arch::finish(*controllers); !made) return why(made.error());
    // Every thread is running before the filter holds: one still setting itself up would be held to it.
    const auto started = processors_.start(
        create.processors,
        [this](std::uint32_t i) -> std::expected<void, std::string> {
            vcpus_[i].thread = static_cast<pid_t>(::syscall(SYS_gettid));
            return {};
        },
        [this](std::uint32_t i) { execute(i); });
    if (!started) return why(started.error());
    if (!give_up_calls(architecture_.audit)) return why(failed("the system calls could not be given up"));
    return {};
}

}  // namespace

std::expected<std::unique_ptr<provider::Host>, std::string> open() {
    ::syscall(kCloseRange, 3u, ~0u, 0);    // nothing inherited beyond the three streams
    const int kvm = ::open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm < 0) return std::unexpected(failed("/dev/kvm"));
    if (::ioctl(kvm, KVM_GET_API_VERSION, 0) != KVM_API_VERSION) return std::unexpected("this KVM speaks another version");
    const auto architecture = arch::machine();
    std::vector<std::pair<int, std::string_view>> needed{{KVM_CAP_USER_MEMORY, "user memory"}, {KVM_CAP_IRQCHIP, "an interrupt controller"},
                                                         {KVM_CAP_IOEVENTFD, "ioeventfd"}, {KVM_CAP_IRQFD, "irqfd"},
                                                         {KVM_CAP_IMMEDIATE_EXIT, "immediate exit"}};
    needed.append_range(architecture.capabilities);
    for (const auto [extension, name] : needed)
        if (::ioctl(kvm, KVM_CHECK_EXTENSION, extension) <= 0) return std::unexpected(std::format("this KVM has no {}", name));
    const int most = static_cast<int>(::ioctl(kvm, KVM_CHECK_EXTENSION, KVM_CAP_MAX_VCPUS));
    const int run_bytes = static_cast<int>(::ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0));
    if (run_bytes <= 0) return std::unexpected(failed("KVM_GET_VCPU_MMAP_SIZE"));
    const Hello hello{.backend = "kvm",
                      .processors = static_cast<std::uint32_t>(std::clamp(most, 1, static_cast<int>(architecture.most_processors))),
                      .memory_bytes = static_cast<std::uint64_t>(::sysconf(_SC_PHYS_PAGES)) * static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE)),
                      .modes = architecture.modes,
                      .hardware = true};
    // A signal that only ends KVM_RUN.
    struct sigaction kick{};
    kick.sa_handler = [](int) {};
    ::sigaction(SIGUSR1, &kick, nullptr);
    if (!give_up_files()) return std::unexpected(failed("the right to open files could not be given up"));
    return std::make_unique<Kvm>(kvm, hello, run_bytes, architecture);
}

}  // namespace openhal::cpu::hypervisor
