// The Windows Hypervisor Platform: a machine's processors on an x86_64 Windows, with what a PC has and the platform does
// not (`openhal.cpu.whp.pc`), and the rights that are given up for them.
//
// The calling process gives up what this system lets a running program give up. Once `open` has returned it can start no
// program: it is in a job of its own that holds one. Once `create` has, it writes no file of the user's and no setting:
// its integrity is lowered to the low level, and no extension or remote image is loaded into it. What this system cannot
// take from a running program it keeps: it can read what the user can read, and reach the network. (The memory file
// arrives before the integrity is lowered, because a program of low integrity takes no handle from the one that started
// it.)
//
// The two libraries are loaded when the provider starts, so that where they are missing it says so
// instead of not starting. An event is a pipe's end (openhal.cpu.provider's `Events`), which openkal-windows
// takes as a stream.
module;

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
// The C++ library's part of what windows.h includes, read first: read inside it, it is read as C.
#include <cstdlib>
#include <windows.h>

#include <winhvplatform.h>
#include <winhvemulation.h>

module openhal.cpu.hypervisor;

import std;
import openhal.cpu;
import openhal.cpu.ioapic;
import openhal.cpu.provider;
import openhal.cpu.whp.pc;

namespace openhal::cpu::hypervisor {

using namespace whp;

namespace {

std::string failed(std::string_view what, HRESULT result) {
    return std::format("{}: 0x{:08x}", what, static_cast<std::uint32_t>(result));
}
std::string failed_call(std::string_view what) { return std::format("{}: error {}", what, ::GetLastError()); }

constexpr std::string_view kHowToSwitchOn =
    "switch the feature HypervisorPlatform on (as an administrator: "
    "DISM /Online /Enable-Feature /FeatureName:HypervisorPlatform /All) and restart";

// ── the platform's functions ────────────────────────────────────────

struct Api {
    decltype(&::WHvGetCapability)                 get_capability;
    decltype(&::WHvCreatePartition)               create_partition;
    decltype(&::WHvSetupPartition)                setup_partition;
    decltype(&::WHvDeletePartition)               delete_partition;
    decltype(&::WHvSetPartitionProperty)          set_property;
    decltype(&::WHvMapGpaRange)                   map_range;
    decltype(&::WHvUnmapGpaRange)                 unmap_range;
    decltype(&::WHvTranslateGva)                  translate;
    decltype(&::WHvCreateVirtualProcessor)        create_processor;
    decltype(&::WHvDeleteVirtualProcessor)        delete_processor;
    decltype(&::WHvRunVirtualProcessor)           run;
    decltype(&::WHvCancelRunVirtualProcessor)     cancel;
    decltype(&::WHvGetVirtualProcessorRegisters)  get_registers;
    decltype(&::WHvSetVirtualProcessorRegisters)  set_registers;
    decltype(&::WHvRequestInterrupt)              request_interrupt;
    decltype(&::WHvEmulatorCreateEmulator)        create_emulator;
    decltype(&::WHvEmulatorDestroyEmulator)       destroy_emulator;
    decltype(&::WHvEmulatorTryIoEmulation)        emulate_port;
    decltype(&::WHvEmulatorTryMmioEmulation)      emulate_memory;
};

template <class F>
bool found(HMODULE library, const char* name, F& into) {
    into = reinterpret_cast<F>(reinterpret_cast<void*>(::GetProcAddress(library, name)));
    return into != nullptr;
}

std::optional<Api> load() {
    const HMODULE platform = ::LoadLibraryExW(L"WinHvPlatform.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const HMODULE emulation = ::LoadLibraryExW(L"WinHvEmulation.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!platform || !emulation) return std::nullopt;
    Api a{};
    const bool all = found(platform, "WHvGetCapability", a.get_capability)
                     && found(platform, "WHvCreatePartition", a.create_partition)
                     && found(platform, "WHvSetupPartition", a.setup_partition)
                     && found(platform, "WHvDeletePartition", a.delete_partition)
                     && found(platform, "WHvSetPartitionProperty", a.set_property)
                     && found(platform, "WHvMapGpaRange", a.map_range)
                     && found(platform, "WHvUnmapGpaRange", a.unmap_range)
                     && found(platform, "WHvTranslateGva", a.translate)
                     && found(platform, "WHvCreateVirtualProcessor", a.create_processor)
                     && found(platform, "WHvDeleteVirtualProcessor", a.delete_processor)
                     && found(platform, "WHvRunVirtualProcessor", a.run)
                     && found(platform, "WHvCancelRunVirtualProcessor", a.cancel)
                     && found(platform, "WHvGetVirtualProcessorRegisters", a.get_registers)
                     && found(platform, "WHvSetVirtualProcessorRegisters", a.set_registers)
                     && found(platform, "WHvRequestInterrupt", a.request_interrupt)
                     && found(emulation, "WHvEmulatorCreateEmulator", a.create_emulator)
                     && found(emulation, "WHvEmulatorDestroyEmulator", a.destroy_emulator)
                     && found(emulation, "WHvEmulatorTryIoEmulation", a.emulate_port)
                     && found(emulation, "WHvEmulatorTryMmioEmulation", a.emulate_memory);
    if (!all) return std::nullopt;
    return a;
}

// How often a second this processor's time stamp counter counts, which a guest's does too: the partition's is
// not scaled. The platform says it; where it does not, the counter is measured against the performance counter.
std::uint64_t counter_hz(const Api& api) {
    WHV_CAPABILITY capability{};
    UINT32 written = 0;
    const HRESULT asked = api.get_capability(WHvCapabilityCodeProcessorClockFrequency, &capability, sizeof capability, &written);
    if (SUCCEEDED(asked) && capability.ProcessorClockFrequency != 0) return capability.ProcessorClockFrequency;
    LARGE_INTEGER per_second{}, from{}, to{};
    if (!::QueryPerformanceFrequency(&per_second) || !::QueryPerformanceCounter(&from)) return 0;
    const std::uint64_t first = ReadTimeStampCounter();
    ::Sleep(20);
    const std::uint64_t counted = ReadTimeStampCounter() - first;
    if (!::QueryPerformanceCounter(&to) || to.QuadPart <= from.QuadPart) return 0;
    return counted * static_cast<std::uint64_t>(per_second.QuadPart) / static_cast<std::uint64_t>(to.QuadPart - from.QuadPart);
}

// ── giving up rights ────────────────────────────────────────────────

// A job of this program's own that holds one program: it can start none.
bool give_up_children() {
    const HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
    if (!job) return false;
    JOBOBJECT_BASIC_LIMIT_INFORMATION limit{};
    limit.LimitFlags = JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limit.ActiveProcessLimit = 1;
    return ::SetInformationJobObject(job, JobObjectBasicLimitInformation, &limit, sizeof limit)
           && ::AssignProcessToJobObject(job, ::GetCurrentProcess());    // the handle is held to the end
}

// Low integrity, and nothing loaded into this program that it did not ask for.
bool give_up_writing() {
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extensions{};
    extensions.DisableExtensionPoints = 1;
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images{};
    images.NoRemoteImages = images.NoLowMandatoryLabelImages = images.PreferSystem32Images = 1;
    if (!::SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &extensions, sizeof extensions)
        || !::SetProcessMitigationPolicy(ProcessImageLoadPolicy, &images, sizeof images))
        return false;
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_DEFAULT | TOKEN_QUERY, &token)) return false;
    alignas(SID) std::array<std::byte, SECURITY_MAX_SID_SIZE> room{};
    DWORD size = static_cast<DWORD>(room.size());
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Sid = room.data();
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    const bool held = ::CreateWellKnownSid(WinLowLabelSid, nullptr, label.Label.Sid, &size)
                      && ::SetTokenInformation(token, TokenIntegrityLevel, &label, static_cast<DWORD>(sizeof label) + size);
    ::CloseHandle(token);
    return held;
}

// ── the machine ─────────────────────────────────────────────────────

struct Segment {
    std::uint16_t selector, attributes;    // type, S, DPL, P, AVL, L, D/B, G as the register holds them
};
constexpr std::uint16_t kCode64 = 0xa09b, kCode32 = 0xc09b, kData = 0xc093;

constexpr auto kAll = static_cast<WHV_MAP_GPA_RANGE_FLAGS>(WHvMapGpaRangeFlagRead | WHvMapGpaRangeFlagWrite | WHvMapGpaRangeFlagExecute);

WHV_REGISTER_VALUE number(std::uint64_t value) {
    WHV_REGISTER_VALUE v{};
    v.Reg64 = value;
    return v;
}
WHV_REGISTER_VALUE segment(Segment s) {
    WHV_REGISTER_VALUE v{};
    v.Segment.Limit = 0xffffffff;
    v.Segment.Selector = s.selector;
    v.Segment.Attributes = s.attributes;
    return v;
}

constexpr auto kInternalActivity = static_cast<WHV_REGISTER_NAME>(0x80000005);    // WHvRegisterInternalActivityState

std::uint64_t now() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

class Whp;
// What the emulator's callbacks are given: the machine and the processor whose instruction is carried out.
struct Carried {
    Whp*          machine;
    std::uint32_t processor;
};

class Whp final : public provider::Host {
public:
    Whp(const Api& api, Hello hello)
        : api_(api), hello_(std::move(hello)),
          processors_({[this](std::uint32_t i) { api_.cancel(partition_, i, 0); }, {}}),    // held until the next run
          pc_([this](const IoApic::Delivery& d) { deliver(d); }, [this] { arm(); }) {}

    ~Whp() override {
        stop();
        {
            const std::lock_guard lock(timer_mutex_);
            quit_ = true;
        }
        timer_changed_.notify_all();
        if (timer_.joinable()) timer_.join();
        events_.reset();    // no line is raised from here on
        for (std::uint32_t i = 0; i < emulators_.size(); ++i) {
            if (emulators_[i]) api_.destroy_emulator(emulators_[i]);
            api_.delete_processor(partition_, i);
        }
        if (partition_) api_.delete_partition(partition_);
    }

    Hello describe() const override { return hello_; }

    std::expected<void, std::vector<std::string>> create(const Create& create, std::span<std::byte> memory, provider::Say say) override;

    std::expected<std::uintptr_t, std::string> notify(const Notify& notify) override {
        const bool sized = notify.size == 1 || notify.size == 2 || notify.size == 4 || notify.size == 8;
        if (!sized || memory_.empty()) return std::unexpected("no event for a notify address: a machine, and a size of 1, 2, 4 or 8");
        const auto made = events_->notifier();
        if (!made) return std::unexpected(made.error());
        registers_.notify(notify.address, notify.size, made->signal);
        return made->stream;
    }

    std::expected<std::uintptr_t, std::string> interrupt(const Interrupt& interrupt) override {
        if (interrupt.line >= IoApic::kPins || memory_.empty())
            return std::unexpected("no event for an interrupt: a machine, and a line below 24");
        return events_->interrupt([this, line = interrupt.line] { pc_.line(line); });
    }

    std::expected<void, std::string> share(const Register& shared) override {
        if (memory_.empty() || processors_.ran()) return std::unexpected("a shared register is named after a machine and before it runs");
        return registers_.share(shared);
    }

    std::expected<void, std::string> place(std::uint64_t address, std::span<std::byte> memory) override {
        if (const HRESULT r = api_.map_range(partition_, memory.data(), address, memory.size(), kAll); FAILED(r)) return std::unexpected(failed("WHvMapGpaRange", r));
        return {};
    }
    std::expected<void, std::string> withdraw(std::uint64_t address, std::span<std::byte> memory) override {
        if (const HRESULT r = api_.unmap_range(partition_, address, memory.size()); FAILED(r)) return std::unexpected(failed("WHvUnmapGpaRange", r));
        return {};
    }

    void run() override { processors_.run(); }
    void pause() override { processors_.pause(); }
    void answer(const Answer& answer) override { processors_.answer(answer); }
    bool stop() override { return processors_.stop(); }

private:
    void deliver(const IoApic::Delivery& d) {
        if (d.mode != 0 && d.mode != 1 && d.mode != 4 && d.mode != 5) return;    // SMI and ExtINT come from nothing here
        WHV_INTERRUPT_CONTROL control{};
        control.Type = d.mode;    // fixed, lowest priority, NMI, INIT: the platform's numbers are the entry's
        control.DestinationMode = d.logical ? WHvX64InterruptDestinationModeLogical : WHvX64InterruptDestinationModePhysical;
        control.TriggerMode = d.level ? WHvX64InterruptTriggerModeLevel : WHvX64InterruptTriggerModeEdge;
        control.Destination = d.destination;
        control.Vector = d.vector;
        api_.request_interrupt(partition_, &control, sizeof control);    // a vector the APIC refuses is lost, as on the chip
    }

    // ── the timer ───────────────────────────────────────────────────

    void arm() {
        {
            const std::lock_guard lock(timer_mutex_);
            armed_ = true;
        }
        timer_changed_.notify_all();
    }

    // Raises the 8254's line when its channel 0 rises; asleep while it does not count.
    void keep_time() {
        std::unique_lock lock(timer_mutex_);
        while (!quit_) {
            armed_ = false;
            lock.unlock();
            const auto next = pc_.tick(now());
            lock.lock();
            const auto woken = [this] { return quit_ || armed_; };
            if (!next) timer_changed_.wait(lock, woken);
            else timer_changed_.wait_until(lock, std::chrono::steady_clock::time_point(std::chrono::nanoseconds(*next)), woken);
        }
    }

    // ── accesses ────────────────────────────────────────────────────

    // A port access of `size` bytes: the PC's ports answer a byte at a time, every other is asked about.
    std::uint64_t port(std::uint32_t index, std::uint16_t address, std::uint32_t size, bool write, std::uint64_t value) {
        auto byte = static_cast<std::uint8_t>(value);
        if (size == 1 && pc_.port(address, write, byte, now())) return byte;
        return processors_.ask(index, {.space = Space::port, .address = address, .size = size, .write = write, .value = value});
    }

    // An access to what is not mapped memory: the I/O APIC, a shared register, a notify address, or the machine's.
    void device(std::uint32_t index, std::uint64_t address, std::uint32_t size, bool write, std::uint64_t& value) {
        if (pc_.memory(address, size, write, value) || registers_.answer(address, size, write, value)) return;
        const auto answered = processors_.ask(index, {.space = Space::memory, .address = address, .size = size, .write = write, .value = value});
        if (!write) value = answered;
    }

    std::optional<std::span<std::byte>> ram(std::uint64_t address, std::uint64_t length) const {
        const std::uint64_t bytes = memory_.size() - kRegisterBytes, low = std::min(bytes, kLowMemoryEnd);
        if (address < low && length <= low - address) return memory_.subspan(address, length);
        if (address >= kHighMemoryStart && address - kHighMemoryStart < bytes - low && length <= bytes - low - (address - kHighMemoryStart))
            return memory_.subspan(low + address - kHighMemoryStart, length);
        return std::nullopt;
    }

    static HRESULT CALLBACK on_port(VOID* context, WHV_EMULATOR_IO_ACCESS_INFO* access) {
        const auto& c = *static_cast<Carried*>(context);
        const bool write = access->Direction != 0;
        const auto value = c.machine->port(c.processor, access->Port, access->AccessSize, write, write ? access->Data : 0);
        if (!write) access->Data = static_cast<UINT32>(value);
        return S_OK;
    }

    // The emulator reads and writes an instruction's other operand here too: that is memory.
    static HRESULT CALLBACK on_memory(VOID* context, WHV_EMULATOR_MEMORY_ACCESS_INFO* access) {
        const auto& c = *static_cast<Carried*>(context);
        const bool write = access->Direction != 0;
        const std::uint32_t size = std::min<std::uint32_t>(access->AccessSize, 8);
        if (const auto at = c.machine->ram(access->GpaAddress, size)) {
            if (write) std::memcpy(at->data(), access->Data, size);
            else std::memcpy(access->Data, at->data(), size);
            return S_OK;
        }
        std::uint64_t value = 0;
        if (write) std::memcpy(&value, access->Data, size);
        c.machine->device(c.processor, access->GpaAddress, size, write, value);
        if (!write) std::memcpy(access->Data, &value, size);
        return S_OK;
    }

    static HRESULT CALLBACK on_get_registers(VOID* context, const WHV_REGISTER_NAME* names, UINT32 count, WHV_REGISTER_VALUE* values) {
        const auto& c = *static_cast<Carried*>(context);
        return c.machine->api_.get_registers(c.machine->partition_, c.processor, names, count, values);
    }
    static HRESULT CALLBACK on_set_registers(VOID* context, const WHV_REGISTER_NAME* names, UINT32 count, const WHV_REGISTER_VALUE* values) {
        const auto& c = *static_cast<Carried*>(context);
        return c.machine->api_.set_registers(c.machine->partition_, c.processor, names, count, values);
    }
    static HRESULT CALLBACK on_translate(VOID* context, WHV_GUEST_VIRTUAL_ADDRESS address, WHV_TRANSLATE_GVA_FLAGS flags,
                                         WHV_TRANSLATE_GVA_RESULT_CODE* code, WHV_GUEST_PHYSICAL_ADDRESS* physical) {
        const auto& c = *static_cast<Carried*>(context);
        WHV_TRANSLATE_GVA_RESULT result{};
        const HRESULT done = c.machine->api_.translate(c.machine->partition_, c.processor, address, flags, &result, physical);
        *code = result.ResultCode;
        return done;
    }

    // An access the exit says too little of: the emulator reads the instruction and carries it out.
    bool emulate(std::uint32_t index, const WHV_RUN_VP_EXIT_CONTEXT& exit) {
        Carried carried{this, index};
        WHV_EMULATOR_STATUS status{};
        const HRESULT done = exit.ExitReason == WHvRunVpExitReasonMemoryAccess
            ? api_.emulate_memory(emulators_[index], &carried, &exit.VpContext, &exit.MemoryAccess, &status)
            : api_.emulate_port(emulators_[index], &carried, &exit.VpContext, &exit.IoPortAccess, &status);
        return SUCCEEDED(done) && status.EmulationSuccessful;
    }

    bool set(std::uint32_t index, std::span<const WHV_REGISTER_NAME> names, std::span<const WHV_REGISTER_VALUE> values) {
        return SUCCEEDED(api_.set_registers(partition_, index, names.data(), static_cast<UINT32>(names.size()), values.data()));
    }

    bool port_access(std::uint32_t index, const WHV_RUN_VP_EXIT_CONTEXT& exit) {
        const auto& io = exit.IoPortAccess;
        if (io.AccessInfo.StringOp || io.AccessInfo.RepPrefix) return emulate(index, exit);
        const std::uint32_t size = io.AccessInfo.AccessSize;
        const bool write = io.AccessInfo.IsWrite;
        const std::uint64_t mask = size >= 4 ? 0xffffffffu : (1u << 8 * size) - 1;
        const auto value = port(index, io.PortNumber, size, write, write ? io.Rax & mask : 0);
        const std::array names{WHvX64RegisterRip, WHvX64RegisterRax};
        // A read of one or two bytes keeps the rest of the register; one of four clears the upper half.
        const std::array values{number(exit.VpContext.Rip + exit.VpContext.InstructionLength),
                                number(write ? io.Rax : size >= 4 ? value & mask : (io.Rax & ~mask) | (value & mask))};
        return set(index, names, values);
    }

    bool cpuid(std::uint32_t index, const WHV_RUN_VP_EXIT_CONTEXT& exit) {
        const auto& c = exit.CpuidAccess;
        const auto told = identified(static_cast<std::uint32_t>(c.Rax),
                                     {static_cast<std::uint32_t>(c.DefaultResultRax), static_cast<std::uint32_t>(c.DefaultResultRbx),
                                      static_cast<std::uint32_t>(c.DefaultResultRcx), static_cast<std::uint32_t>(c.DefaultResultRdx)},
                                     index, processors_.size(), invariant_counter_);
        const std::array names{WHvX64RegisterRip, WHvX64RegisterRax, WHvX64RegisterRbx, WHvX64RegisterRcx, WHvX64RegisterRdx};
        const std::array values{number(exit.VpContext.Rip + exit.VpContext.InstructionLength), number(told.eax), number(told.ebx),
                                number(told.ecx), number(told.edx)};
        return set(index, names, values);
    }

    void execute(std::uint32_t index) {
        while (processors_.may_run(index)) {
            WHV_RUN_VP_EXIT_CONTEXT exit{};
            if (const HRESULT ran = api_.run(partition_, index, &exit, sizeof exit); FAILED(ran))
                return processors_.end(End::fault, failed("WHvRunVirtualProcessor", ran));
            bool carried = true;
            switch (exit.ExitReason) {
                case WHvRunVpExitReasonMemoryAccess:      carried = emulate(index, exit); break;
                case WHvRunVpExitReasonX64IoPortAccess:   carried = port_access(index, exit); break;
                case WHvRunVpExitReasonX64Cpuid:          carried = cpuid(index, exit); break;
                case WHvRunVpExitReasonX64ApicEoi:        pc_.end_of_interrupt(static_cast<std::uint8_t>(exit.ApicEoi.InterruptVector)); break;
                case WHvRunVpExitReasonX64Halt:
                case WHvRunVpExitReasonCanceled:          break;
                case WHvRunVpExitReasonUnrecoverableException: return processors_.end(End::crashed, "a triple fault");
                default:
                    return processors_.end(End::fault, std::format("the platform left the guest for reason {:#x}",
                                                                   static_cast<std::uint32_t>(exit.ExitReason)));
            }
            if (!carried) return processors_.end(End::fault, std::format("an access at {:#x} could not be carried out", exit.VpContext.Rip));
        }
    }

    // The first processor's initial state; every other waits to be started (INIT, then SIPI).
    std::expected<void, std::string> start_state(const Start& start) {
        const bool long_mode = start.mode == Mode::x86_64_long;
        const std::array cr{WHvX64RegisterCr0, WHvX64RegisterCr4, WHvX64RegisterEfer};
        std::array<WHV_REGISTER_VALUE, 3> held{};
        if (const HRESULT got = api_.get_registers(partition_, 0, cr.data(), static_cast<UINT32>(cr.size()), held.data()); FAILED(got))
            return std::unexpected(failed("WHvGetVirtualProcessorRegisters", got));
        const std::uint64_t cr0 = held[0].Reg64 | 1 | (long_mode ? 0x80000000u : 0);    // protection; paging
        const std::uint64_t cr4 = held[1].Reg64 | (long_mode ? 0x20u : 0);               // physical address extension
        const std::uint64_t efer = held[2].Reg64 | (long_mode ? 0x500u : 0);             // long mode, active

        WHV_REGISTER_VALUE gdt{};
        gdt.Table.Base = start.descriptor_table;
        gdt.Table.Limit = static_cast<UINT16>(start.descriptor_limit);
        const auto code = segment(long_mode ? Segment{0x10, kCode64} : Segment{0x08, kCode32});
        const auto data = segment(long_mode ? Segment{0x18, kData} : Segment{0x10, kData});
        const std::array names{WHvX64RegisterCr0, WHvX64RegisterCr3, WHvX64RegisterCr4, WHvX64RegisterEfer, WHvX64RegisterGdtr,
                               WHvX64RegisterCs, WHvX64RegisterDs, WHvX64RegisterEs, WHvX64RegisterFs, WHvX64RegisterGs,
                               WHvX64RegisterSs, WHvX64RegisterRip, WHvX64RegisterRsp, WHvX64RegisterRflags,
                               long_mode ? WHvX64RegisterRsi : WHvX64RegisterRax, long_mode ? WHvX64RegisterRdi : WHvX64RegisterRbx};
        const std::array values{number(cr0), number(long_mode ? start.page_table : 0), number(cr4), number(efer), gdt,
                                code, data, data, data, data,
                                data, number(start.instruction), number(start.stack), number(2),
                                number(start.argument0), number(start.argument1)};
        static_assert(names.size() == values.size());
        if (!set(0, names, values)) return std::unexpected("the first processor cannot be given its state");
        return {};
    }

    std::expected<void, std::string> prepare(std::uint32_t index, const Start& start) {
        if (const HRESULT made = api_.create_processor(partition_, index, 0); FAILED(made))
            return std::unexpected(failed("WHvCreateVirtualProcessor", made));
        const WHV_EMULATOR_CALLBACKS callbacks{sizeof(WHV_EMULATOR_CALLBACKS), 0, &on_port, &on_memory,
                                               &on_get_registers, &on_set_registers, &on_translate};
        if (const HRESULT made = api_.create_emulator(&callbacks, &emulators_[index]); FAILED(made))
            return std::unexpected(failed("WHvEmulatorCreateEmulator", made));
        if (index == 0) return start_state(start);
        const std::array names{kInternalActivity};
        const std::array values{number(1)};    // startup suspend
        if (!set(index, names, values)) return std::unexpected("a processor cannot be made to wait for its start");
        return {};
    }

    // The partition with its properties, and the memory in it.
    std::expected<void, std::string> make_partition(const Create& create) {
        if (const HRESULT made = api_.create_partition(&partition_); FAILED(made)) return std::unexpected(failed("WHvCreatePartition", made));
        const auto property = [this](WHV_PARTITION_PROPERTY_CODE code, const void* value, std::size_t size) {
            return api_.set_property(partition_, code, value, static_cast<UINT32>(size));
        };
        const UINT32 count = create.processors;
        const auto apic = WHvX64LocalApicEmulationModeXApic;
        WHV_EXTENDED_VM_EXITS exits{};
        exits.X64CpuidExit = 1;
        if (const HRESULT set = property(WHvPartitionPropertyCodeProcessorCount, &count, sizeof count); FAILED(set))
            return std::unexpected(failed("the number of processors", set));
        if (const HRESULT set = property(WHvPartitionPropertyCodeLocalApicEmulationMode, &apic, sizeof apic); FAILED(set))
            return std::unexpected(failed("the local APICs", set));
        if (const HRESULT set = property(WHvPartitionPropertyCodeExtendedVmExits, &exits, sizeof exits); FAILED(set))
            return std::unexpected(failed("the CPUID exits", set));
        if (const HRESULT set = property(WHvPartitionPropertyCodeCpuidExitList, kIdentifiedLeaves.data(), sizeof kIdentifiedLeaves); FAILED(set))
            return std::unexpected(failed("the CPUID leaves", set));
        if (const HRESULT done = api_.setup_partition(partition_); FAILED(done)) return std::unexpected(failed("WHvSetupPartition", done));
        WHV_CAPABILITY host{};
        UINT32 written = 0;
        invariant_counter_ = SUCCEEDED(api_.get_capability(WHvCapabilityCodeProcessorFeaturesBanks, &host, sizeof host, &written))
                             && host.ProcessorFeaturesBanks.Bank1.TscInvariantSupport;
        const std::uint64_t low = std::min(create.memory_bytes, kLowMemoryEnd);
        const std::array<std::array<std::uint64_t, 3>, 2> regions{{{0, low, 0}, {kHighMemoryStart, create.memory_bytes - low, low}}};
        for (const auto& [guest, bytes, offset] : regions) {
            if (bytes == 0) continue;
            if (const HRESULT mapped = api_.map_range(partition_, memory_.data() + offset, guest, bytes, kAll); FAILED(mapped))
                return std::unexpected(failed("WHvMapGpaRange", mapped));
        }
        return {};
    }

    Api                                         api_;
    Hello                                       hello_;
    WHV_PARTITION_HANDLE                        partition_ { nullptr };
    std::span<std::byte>                        memory_;
    std::vector<WHV_EMULATOR_HANDLE>            emulators_;
    provider::Registers                         registers_;
    provider::Processors                        processors_;
    Pc                                          pc_;
    std::optional<provider::Events>             events_ { std::in_place };
    bool                                        invariant_counter_ { false };
    std::mutex                                  timer_mutex_;
    std::condition_variable                     timer_changed_;
    std::thread                                 timer_;
    bool                                        armed_ { false };
    bool                                        quit_ { false };
};

std::expected<void, std::vector<std::string>> Whp::create(const Create& create, std::span<std::byte> memory, provider::Say say) {
    const auto why = [](std::string reason) { return std::unexpected(std::vector<std::string>{std::move(reason)}); };
    if (partition_) return why("this provider already made a partition");
    processors_.say_to(std::move(say));
    memory_ = memory;
    registers_.at(memory.subspan(create.memory_bytes));
    if (auto made = make_partition(create); !made) return why(made.error());
    emulators_.resize(create.processors);
    const auto started = processors_.start(
        create.processors, [this, start = create.start](std::uint32_t i) { return prepare(i, start); },
        [this](std::uint32_t i) { execute(i); });
    if (!started) return why(started.error());
    timer_ = std::thread([this] { keep_time(); });
    if (!give_up_writing()) return why(failed_call("the right to write could not be given up"));
    return {};
}

}  // namespace

std::expected<std::unique_ptr<provider::Host>, std::string> open() {
    const auto api = load();
    if (!api) return std::unexpected(std::format("this Windows has no Windows Hypervisor Platform to load: {}", kHowToSwitchOn));
    WHV_CAPABILITY capability{};
    UINT32 written = 0;
    const HRESULT asked = api->get_capability(WHvCapabilityCodeHypervisorPresent, &capability, sizeof capability, &written);
    if (FAILED(asked) || !capability.HypervisorPresent)
        return std::unexpected(std::format("no hypervisor answers the Windows Hypervisor Platform: {}", kHowToSwitchOn));
    MEMORYSTATUSEX system{};
    system.dwLength = sizeof system;
    if (!::GlobalMemoryStatusEx(&system)) return std::unexpected(failed_call("GlobalMemoryStatusEx"));
    const Hello hello{.backend = "whp",
                      .processors = 64,    // every version of the platform makes this many
                      .memory_bytes = system.ullTotalPhys,
                      .modes = {Mode::x86_64_long, Mode::x86_32_protected},
                      .hardware = true,
                      .counter_hz = counter_hz(*api)};
    if (!give_up_children()) return std::unexpected(failed_call("the right to start programs could not be given up"));
    return std::make_unique<Whp>(*api, hello);
}

}  // namespace openhal::cpu::hypervisor
