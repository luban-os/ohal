// openhal-cpu-kvm's binding: KVM's calls, and the rights the provider gives up. x86_64.
// The provider is a program for one system and relies on its openkal implementation, openkal-linux,
// where openkal has no word: an event is an eventfd, handed on as an openkal stream because a stream
// handle there is the descriptor (src/serve.cpp), and the calls the filter allows are those that
// implementation and the C library make.
module;

#include <cstddef>
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/kvm.h>
#include <linux/landlock.h>
#include <linux/seccomp.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

module openhal.cpu.kvm;

import std;
import openhal.cpu;
import openhal.cpu.provider;

namespace openhal::cpu::kvm::native {

namespace {

std::string failed(std::string_view what) { return std::format("{}: {}", what, ::strerror(errno)); }

// ── giving up rights ────────────────────────────────────────────────

// No new privileges, no capability, no file and no TCP port: before the first message is read.
bool give_up_files() {
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct none[2]{};
    ::syscall(SYS_capset, &header, none);
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return false;
    const long abi = ::syscall(SYS_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi < 1) return false;
    // Every access right of the version there is, and no rule that grants one.
    constexpr std::array<std::uint64_t, 5> by_version{(1ull << 13) - 1, (1ull << 14) - 1, (1ull << 15) - 1,
                                                      (1ull << 15) - 1, (1ull << 16) - 1};
    const struct { std::uint64_t files, net; } handled{by_version[static_cast<std::size_t>(std::min(abi, 5l) - 1)], 3};
    const long ruleset = ::syscall(SYS_landlock_create_ruleset, &handled, abi >= 4 ? sizeof handled : sizeof handled.files, 0);
    if (ruleset < 0) return false;
    const bool held = ::syscall(SYS_landlock_restrict_self, ruleset, 0) == 0;
    ::close(static_cast<int>(ruleset));
    return held;
}

// Only what running the processors and carrying messages takes; of the device controls, KVM's alone.
// Everything else answers "not permitted". For every thread.
bool give_up_calls() {
    static constexpr std::array kAllowed{
        SYS_read, SYS_write, SYS_readv, SYS_writev, SYS_close, SYS_sendmsg, SYS_recvmsg, SYS_mmap, SYS_munmap,
        SYS_mprotect, SYS_mremap, SYS_madvise, SYS_brk, SYS_futex, SYS_rt_sigreturn, SYS_rt_sigprocmask,
        SYS_rt_sigaction, SYS_tgkill, SYS_gettid, SYS_getpid, SYS_exit, SYS_exit_group, SYS_eventfd2,
        SYS_sched_yield, SYS_clock_gettime, SYS_clock_nanosleep, SYS_nanosleep, SYS_restart_syscall, SYS_getsockopt};
    std::vector<sock_filter> program{
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        // ioctl: the type byte of the request is KVM's.
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_ioctl, 0, 5),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[1])),
        BPF_STMT(BPF_ALU | BPF_AND | BPF_K, 0xff00),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, KVMIO << 8, 0, 1),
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
    int       fd { -1 };
    kvm_run*  run { nullptr };
    pthread_t thread {};
};

class Kvm final : public provider::Host {
public:
    Kvm(int kvm, Hello hello, int run_bytes)
        : kvm_(kvm), hello_(std::move(hello)), run_bytes_(run_bytes),
          // A processor in KVM_RUN is brought out of it by a signal, and one that is about to enter it by
          // `immediate_exit`.
          processors_({[this](std::uint32_t i) {
                           vcpus_[i].run->immediate_exit = 1;
                           ::pthread_kill(vcpus_[i].thread, SIGUSR1);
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
        const int event = interrupt.line < 24 && vm_ >= 0 ? ::eventfd(0, EFD_CLOEXEC) : -1;
        if (event < 0) return std::unexpected("no event for an interrupt: a machine, and a line below 24");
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

    void run() override { processors_.run(); }
    void pause() override { processors_.pause(); }
    void answer(const Answer& answer) override { processors_.answer(answer); }
    bool stop() override { return processors_.stop(); }

private:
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

    std::expected<void, std::string> start_state(int fd, const Start& start);
    std::expected<void, std::string> identify(int fd, std::uint32_t index);

    int                    kvm_;
    int                    vm_ { -1 };
    Hello                  hello_;
    int                    run_bytes_;
    provider::Registers    registers_;
    std::vector<Vcpu>      vcpus_;          // made before their threads are
    provider::Processors   processors_;
};

// The processor KVM offers, with this processor's number.
std::expected<void, std::string> Kvm::identify(int fd, std::uint32_t index) {
    constexpr std::uint32_t kEntries = 256;
    std::vector<std::byte> room(sizeof(kvm_cpuid2) + kEntries * sizeof(kvm_cpuid_entry2));
    auto* cpuid = reinterpret_cast<kvm_cpuid2*>(room.data());
    cpuid->nent = kEntries;
    if (::ioctl(kvm_, KVM_GET_SUPPORTED_CPUID, cpuid) != 0) return std::unexpected(failed("KVM_GET_SUPPORTED_CPUID"));
    for (std::uint32_t i = 0; i < cpuid->nent; ++i) {
        auto& e = cpuid->entries[i];
        if (e.function == 1) {
            e.ebx = (e.ebx & 0xffffff) | index << 24;
            e.ecx |= 1u << 31 | 1u << 24 | 1u << 21;    // a hypervisor, the TSC deadline, x2APIC
        }
        if (e.function == 0xb || e.function == 0x1f) e.edx = index;
    }
    if (::ioctl(fd, KVM_SET_CPUID2, cpuid) != 0) return std::unexpected(failed("KVM_SET_CPUID2"));
    // What a processor's firmware sets before a kernel sees it, and KVM does not: fast string operations,
    // without which a kernel copies and clears memory the slow way; and this processor's microcode
    // revision, by which a kernel judges whether it may use what the processor offers (PCID).
    constexpr std::uint32_t kMiscEnable = 0x1a0, kFastStrings = 1, kMicrocodeRevision = 0x8b;
    struct { kvm_msrs head; kvm_msr_entry entries[2]; } set{{2, 0}, {{kMiscEnable, 0, kFastStrings}, {kMicrocodeRevision, 0, 0}}};
    struct { kvm_msrs head; kvm_msr_entry entry; } host{{1, 0}, {kMicrocodeRevision, 0, 0}};
    if (::ioctl(kvm_, KVM_GET_MSRS, &host) == 1) set.entries[1].data = host.entry.data;
    else set.head.nmsrs = 1;    // not told here
    if (::ioctl(fd, KVM_SET_MSRS, &set) != static_cast<int>(set.head.nmsrs)) return std::unexpected(failed("KVM_SET_MSRS"));
    return {};
}

std::expected<void, std::string> Kvm::start_state(int fd, const Start& start) {
    kvm_sregs s{};
    if (::ioctl(fd, KVM_GET_SREGS, &s) != 0) return std::unexpected(failed("KVM_GET_SREGS"));
    const bool long_mode = start.mode == Mode::x86_64_long;
    kvm_segment code{};
    code.limit = ~0u;
    code.selector = long_mode ? 0x10 : 0x08;
    code.type = 11;
    code.present = code.s = code.g = 1;
    code.l = long_mode;
    code.db = !long_mode;
    kvm_segment data = code;
    data.selector = long_mode ? 0x18 : 0x10;
    data.type = 3;
    data.l = 0;
    data.db = 1;
    s.cs = code;
    s.ds = s.es = s.fs = s.gs = s.ss = data;
    s.gdt.base = start.descriptor_table;
    s.gdt.limit = static_cast<std::uint16_t>(start.descriptor_limit);
    s.cr0 |= 1;
    if (long_mode) {
        s.cr0 |= 0x80000000u;    // paging
        s.cr3 = start.page_table;
        s.cr4 |= 0x20;           // physical address extension
        s.efer |= 0x500;         // long mode, active
    }
    if (::ioctl(fd, KVM_SET_SREGS, &s) != 0) return std::unexpected(failed("KVM_SET_SREGS"));
    kvm_regs r{};
    r.rip = start.instruction;
    r.rsp = start.stack;
    r.rflags = 2;
    if (long_mode) { r.rsi = start.argument0; r.rdi = start.argument1; }
    else { r.rax = start.argument0; r.rbx = start.argument1; }
    if (::ioctl(fd, KVM_SET_REGS, &r) != 0) return std::unexpected(failed("KVM_SET_REGS"));
    return {};
}

std::expected<void, std::vector<std::string>> Kvm::create(const Create& create, std::span<std::byte> memory, provider::Say say) {
    const auto why = [](std::string reason) { return std::unexpected(std::vector<std::string>{std::move(reason)}); };
    processors_.say_to(std::move(say));
    registers_.at(memory.subspan(create.memory_bytes));
    const int vm = static_cast<int>(::ioctl(kvm_, KVM_CREATE_VM, 0));
    if (vm < 0) return why(failed("KVM_CREATE_VM"));
    vm_ = vm;
    kvm_pit_config timer{};
    timer.flags = KVM_PIT_SPEAKER_DUMMY;
    if (::ioctl(vm, KVM_SET_TSS_ADDR, 0xfffbd000ul) != 0 || ::ioctl(vm, KVM_CREATE_IRQCHIP, 0) != 0
        || ::ioctl(vm, KVM_CREATE_PIT2, &timer) != 0)
        return why(failed("the machine's interrupt controller and timer"));
    const std::uint64_t low = std::min(create.memory_bytes, kLowMemoryEnd);
    const std::array<std::array<std::uint64_t, 3>, 2> regions{{{0, low, 0}, {kHighMemoryStart, create.memory_bytes - low, low}}};
    for (std::uint32_t slot = 0; slot < regions.size(); ++slot) {
        const auto [guest, bytes, offset] = regions[slot];
        if (bytes == 0) continue;
        kvm_userspace_memory_region region{slot, 0, guest, bytes, reinterpret_cast<std::uint64_t>(memory.data() + offset)};
        if (::ioctl(vm, KVM_SET_USER_MEMORY_REGION, &region) != 0) return why(failed("KVM_SET_USER_MEMORY_REGION"));
    }
    for (std::uint32_t i = 0; i < create.processors; ++i) {
        Vcpu p;
        p.fd = static_cast<int>(::ioctl(vm, KVM_CREATE_VCPU, i));
        if (p.fd < 0) return why(failed("KVM_CREATE_VCPU"));
        void* run = ::mmap(nullptr, static_cast<std::size_t>(run_bytes_), PROT_READ | PROT_WRITE, MAP_SHARED, p.fd, 0);
        if (run == MAP_FAILED) return why(failed("a processor's state"));
        p.run = static_cast<kvm_run*>(run);
        if (auto made = identify(p.fd, i); !made) return why(made.error());
        if (i == 0)
            if (auto made = start_state(p.fd, create.start); !made) return why(made.error());
        vcpus_.push_back(p);
    }
    // Every thread is running before the filter holds: one still setting itself up would be held to it.
    const auto started = processors_.start(
        create.processors,
        [this](std::uint32_t i) -> std::expected<void, std::string> {
            vcpus_[i].thread = ::pthread_self();
            return {};
        },
        [this](std::uint32_t i) { execute(i); });
    if (!started) return why(started.error());
    if (!give_up_calls()) return why(failed("the system calls could not be given up"));
    return {};
}

}  // namespace

std::expected<std::unique_ptr<provider::Host>, std::string> open_host() {
    ::syscall(SYS_close_range, 3u, ~0u, 0);    // nothing inherited beyond the three streams
    const int kvm = ::open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm < 0) return std::unexpected(failed("/dev/kvm"));
    if (::ioctl(kvm, KVM_GET_API_VERSION, 0) != KVM_API_VERSION) return std::unexpected("this KVM speaks another version");
    for (const auto [extension, name] : {std::pair{KVM_CAP_USER_MEMORY, "user memory"}, std::pair{KVM_CAP_IRQCHIP, "an interrupt controller"},
                                         std::pair{KVM_CAP_IOEVENTFD, "ioeventfd"}, std::pair{KVM_CAP_IRQFD, "irqfd"},
                                         std::pair{KVM_CAP_IMMEDIATE_EXIT, "immediate exit"}})
        if (::ioctl(kvm, KVM_CHECK_EXTENSION, extension) <= 0) return std::unexpected(std::format("this KVM has no {}", name));
    const int most = static_cast<int>(::ioctl(kvm, KVM_CHECK_EXTENSION, KVM_CAP_MAX_VCPUS));
    const int run_bytes = static_cast<int>(::ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0));
    if (run_bytes <= 0) return std::unexpected(failed("KVM_GET_VCPU_MMAP_SIZE"));
    const Hello hello{.backend = "kvm",
                      .processors = static_cast<std::uint32_t>(std::clamp(most, 1, 255)),
                      .memory_bytes = static_cast<std::uint64_t>(::sysconf(_SC_PHYS_PAGES)) * static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE)),
                      .modes = {Mode::x86_64_long, Mode::x86_32_protected},
                      .hardware = true};
    // A signal that only ends KVM_RUN.
    struct sigaction kick{};
    kick.sa_handler = [](int) {};
    ::sigaction(SIGUSR1, &kick, nullptr);
    if (!give_up_files()) return std::unexpected(failed("the right to open files could not be given up"));
    return std::make_unique<Kvm>(kvm, hello, run_bytes);
}

}  // namespace openhal::cpu::kvm::native
