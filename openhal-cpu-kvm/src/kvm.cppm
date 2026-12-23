// openhal.cpu.kvm: a machine's processors from KVM, given over a connection (openhal 0.6 §9).
//
// `serve` is the whole provider: it says what can be given, takes the memory the machine made, runs the
// processors, turns written addresses into events and events into interrupts, and asks about every other
// access. One provider holds one machine.
export module openhal.cpu.kvm;

import std;
import openhal.cpu;

export namespace openhal::cpu::kvm {

// Serves one machine over the message connection `connection` (openkal.conn's handle) until the machine
// has ended and the connection is closed. The provider program's exit status.
//
// The calling process keeps only what the machine needs: after the hypervisor is opened it can open no
// file and reach no network, and after the processors are made it can make no other system call of weight.
int serve(std::uintptr_t connection);

}  // namespace openhal::cpu::kvm

// What one system's unit (src/native/) provides.
namespace openhal::cpu::kvm::native {

// How the processor threads speak: may be called from any of them.
using Say = std::function<void(const Message&)>;

class Host {
public:
    virtual ~Host() = default;
    virtual Hello describe() const = 0;
    // `memory` is the machine's memory file, mapped: the guest's memory, then the shared registers.
    virtual std::expected<void, std::vector<std::string>> create(const Create& create, std::span<std::byte> memory, Say say) = 0;
    // The openkal stream of a new event.
    virtual std::expected<std::uintptr_t, std::string> notify(const Notify& notify) = 0;
    virtual std::expected<std::uintptr_t, std::string> interrupt(const Interrupt& interrupt) = 0;
    virtual std::expected<void, std::string> share(const Register& shared) = 0;
    virtual void run() = 0;
    virtual void pause() = 0;                       // returns when no processor runs guest code
    virtual void answer(const Answer& answer) = 0;
    // Ends the processors; true when the machine had not ended by itself.
    virtual bool stop() = 0;
};

// Opens the hypervisor and gives up every other right.
std::expected<std::unique_ptr<Host>, std::string> open_host();

}  // namespace openhal::cpu::kvm::native
