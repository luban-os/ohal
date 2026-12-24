// KVM's machine on x86_64 (openhal §8.4): the kernel's local APICs, I/O APIC, 8259s and 8254 with port 0x61,
// a processor's CPUID and what firmware would have set, and the first processor's initial state.
module;

#include <cstddef>
#include <errno.h>
#include <linux/audit.h>
#include <linux/kvm.h>
#include <string.h>
#include <sys/ioctl.h>

module openhal.cpu.kvm;

import std;
import openhal.cpu;

namespace openhal::cpu::kvm::native::arch {

namespace {

std::string failed(std::string_view what) { return std::format("{}: {}", what, ::strerror(errno)); }

// The processor KVM offers, with this processor's number.
std::expected<void, std::string> identify(int kvm, int fd, std::uint32_t index) {
    constexpr std::uint32_t kEntries = 256;
    std::vector<std::byte> room(sizeof(kvm_cpuid2) + kEntries * sizeof(kvm_cpuid_entry2));
    auto* cpuid = reinterpret_cast<kvm_cpuid2*>(room.data());
    cpuid->nent = kEntries;
    if (::ioctl(kvm, KVM_GET_SUPPORTED_CPUID, cpuid) != 0) return std::unexpected(failed("KVM_GET_SUPPORTED_CPUID"));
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
    if (::ioctl(kvm, KVM_GET_MSRS, &host) == 1) set.entries[1].data = host.entry.data;
    else set.head.nmsrs = 1;    // not told here
    if (::ioctl(fd, KVM_SET_MSRS, &set) != static_cast<int>(set.head.nmsrs)) return std::unexpected(failed("KVM_SET_MSRS"));
    return {};
}

std::expected<void, std::string> start_state(int fd, const Start& start) {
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

}  // namespace

Machine machine() {
    return {.audit = AUDIT_ARCH_X86_64, .lines = 24, .most_processors = 255,
            .modes = {Mode::x86_64_long, Mode::x86_32_protected}, .capabilities = {}};
}

std::expected<int, std::string> make_controllers(int vm, std::uint32_t) {
    kvm_pit_config timer{};
    timer.flags = KVM_PIT_SPEAKER_DUMMY;
    if (::ioctl(vm, KVM_SET_TSS_ADDR, 0xfffbd000ul) != 0 || ::ioctl(vm, KVM_CREATE_IRQCHIP, 0) != 0
        || ::ioctl(vm, KVM_CREATE_PIT2, &timer) != 0)
        return std::unexpected(failed("the machine's interrupt controller and timer"));
    return -1;
}

std::expected<void, std::string> make_processor(int kvm, int, int processor, std::uint32_t index, const Start& start) {
    if (auto made = identify(kvm, processor, index); !made) return made;
    if (index != 0) return {};    // the others wait for their INIT and start-up
    return start_state(processor, start);
}

std::expected<void, std::string> finish(int) { return {}; }

}  // namespace openhal::cpu::kvm::native::arch
