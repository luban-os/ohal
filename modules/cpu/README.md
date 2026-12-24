# openhal.cpu

The processors of a virtual machine, given over a connection to whoever runs the machine. One package for every system:
the abstraction and what hypervisors lack are portable, and a hypervisor is one unit beneath `src/native/`.

```cpp
import openhal.cpu.provider;
import openhal.cpu.hypervisor;

// What the program `openhal-cpu` is: the conversation, with the hypervisor of this system behind it.
return openhal::cpu::provider::program("openhal-cpu", openhal::cpu::hypervisor::open);
```

| In `src/` | What it holds |
|---|---|
| `provider.cppm` | `Host`, what a hypervisor has to answer; `serve`, the conversation; what the processors' threads share |
| `hypervisor.cppm` | `open()`: the hypervisor of this system as a `Host`, or why there is none |
| `native/kvm/` | KVM on Linux, with a unit for what x86_64 and one for what arm64 makes of a machine |
| `native/whp/` | the Windows Hypervisor Platform, on x86_64 |
| `native/hvf/` | Hypervisor.framework, on Apple silicon |
| `native/none.cpp` | a system without any of them, which is said |
| `ioapic.cppm`, `pit.cppm`, `whp_pc.cppm` | what a PC has and a hypervisor may not give |
| `arm64.cppm`, `hvf_guest.cppm` | what a trap on arm64 asks, and power calls (PSCI) |
| `main.cpp` | the program `openhal-cpu` |

`mcpp.toml` chooses the unit by the target; no source asks which system it is on. Another hypervisor is a directory
beneath `src/native/` that answers `provider::Host`.

It emulates no processor, and it is no machine: memory, devices and the kernel are the caller's
([mvm](https://github.com/luban-os/mvm)).

`mcpp test -p cpu` runs what is portable everywhere, and guests where the hypervisor can be used; `tests/support/` holds
the small machine they run in. More: [the processors and their providers](../../docs/processors.md).
