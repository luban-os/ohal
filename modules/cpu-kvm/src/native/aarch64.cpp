// KVM's machine on arm64 (openhal §8.4): a GICv3 in the kernel with its distributor at 0xff000000 and its
// redistributors from 0xfd000000, the architected timer, PSCI in the kernel, and the first processor at EL1.
module;

#include <cstddef>
#include <errno.h>
// As linux.cpp: the C library's signal structures, not the kernel's copy of them.
#include <signal.h>
#define __ASM_SIGCONTEXT_H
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

constexpr std::uint64_t kDistributor = 0xff000000, kRedistributors = 0xfd000000;
constexpr std::uint32_t kLines = 64;    // shared peripheral interrupts 0 to 63

bool set_attribute(int device, std::uint32_t group, std::uint64_t attribute, const void* value) {
    kvm_device_attr attr{};
    attr.group = group;
    attr.attr = attribute;
    attr.addr = reinterpret_cast<std::uint64_t>(value);
    return ::ioctl(device, KVM_SET_DEVICE_ATTR, &attr) == 0;
}

// A 64-bit register of a processor's `kvm_regs`, by its place there.
bool set_register(int processor, std::size_t offset, std::uint64_t value) {
    kvm_one_reg reg{};
    reg.id = KVM_REG_ARM64 | KVM_REG_SIZE_U64 | KVM_REG_ARM_CORE | offset / sizeof(std::uint32_t);
    reg.addr = reinterpret_cast<std::uint64_t>(&value);
    return ::ioctl(processor, KVM_SET_ONE_REG, &reg) == 0;
}

// The first processor's: EL1 with its own stack pointer, interrupts masked and the MMU off are what KVM
// resets to.
std::expected<void, std::string> start_state(int processor, const Start& start) {
    constexpr std::size_t x0 = offsetof(kvm_regs, regs) + offsetof(user_pt_regs, regs);
    const bool set = set_register(processor, x0, start.argument0) && set_register(processor, x0 + 8, start.argument1)
                     && set_register(processor, offsetof(kvm_regs, sp_el1), start.stack)
                     && set_register(processor, offsetof(kvm_regs, regs) + offsetof(user_pt_regs, pc), start.instruction);
    if (!set) return std::unexpected(failed("KVM_SET_ONE_REG"));
    return {};
}

}  // namespace

Machine machine() {
    return {.audit = AUDIT_ARCH_AARCH64, .lines = kLines, .most_processors = 128, .modes = {Mode::arm64_el1},
            .capabilities = {{KVM_CAP_DEVICE_CTRL, "device control"}, {KVM_CAP_ARM_PSCI_0_2, "PSCI"}, {KVM_CAP_ONE_REG, "one register"}}};
}

std::expected<int, std::string> make_controllers(int vm, std::uint32_t) {
    kvm_create_device gic{};
    gic.type = KVM_DEV_TYPE_ARM_VGIC_V3;
    if (::ioctl(vm, KVM_CREATE_DEVICE, &gic) != 0) return std::unexpected(failed("the machine's GICv3 (the host's may be another)"));
    const int device = static_cast<int>(gic.fd);
    const std::uint32_t interrupts = 32 + kLines;
    if (!set_attribute(device, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_DIST, &kDistributor)
        || !set_attribute(device, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_REDIST, &kRedistributors)
        || !set_attribute(device, KVM_DEV_ARM_VGIC_GRP_NR_IRQS, 0, &interrupts))
        return std::unexpected(failed("the GICv3's places"));
    return device;
}

std::expected<void, std::string> make_processor(int, int vm, int processor, std::uint32_t index, const Start& start) {
    kvm_vcpu_init init{};
    if (::ioctl(vm, KVM_ARM_PREFERRED_TARGET, &init) != 0) return std::unexpected(failed("KVM_ARM_PREFERRED_TARGET"));
    init.features[0] |= 1u << KVM_ARM_VCPU_PSCI_0_2;
    if (index != 0) init.features[0] |= 1u << KVM_ARM_VCPU_POWER_OFF;    // until the guest's CPU_ON
    if (::ioctl(processor, KVM_ARM_VCPU_INIT, &init) != 0) return std::unexpected(failed("KVM_ARM_VCPU_INIT"));
    if (index != 0) return {};
    return start_state(processor, start);
}

std::expected<void, std::string> finish(int controllers) {
    if (!set_attribute(controllers, KVM_DEV_ARM_VGIC_GRP_CTRL, KVM_DEV_ARM_VGIC_CTRL_INIT, nullptr))
        return std::unexpected(failed("the GICv3 cannot be made ready"));
    return {};
}

}  // namespace openhal::cpu::kvm::native::arch
