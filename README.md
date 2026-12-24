# ohal

The implementations of [openhal](https://github.com/openlifa/openhal): the devices a program of
[Luban OS](https://github.com/luban-os/luban) and [xdesk](https://github.com/luban-os/xdesk) uses, and what a
virtual machine is made of. `open*` is a standard, the short name its implementation. C++23 modules, for
Linux, macOS and Windows.

| `modules/` | What |
|---|---|
| `host` | `openhal.host`: this machine's devices by kind, a virtual display and clipboard; one binding per system |
| `emu` | `openhal.emu`: a machine's emulated display and input; a window's events as an input device's reports |
| `virtio` | `openhal.virtio`: a machine's devices as virtio over mmio: console, random source, control channel, shared directory, disk, network card, keyboard, pointer, touch screen, display, sound ([what each is given](docs/devices.md)) |
| `disk` | `openhal.disk`: a file as a disk, or one that is only read under a second that keeps what is written |
| `net` | `openhal.net`: a network for a guest without any right on the host, whose owner is asked for each name and connection ([when](docs/net.md)) |
| `cpu-kvm`, `cpu-whp`, `cpu-hvf` | the processors of a machine, each a library and a provider: a program that holds the hypervisor and gives up what else it can. Linux on x86_64 and arm64, Windows on x86_64, macOS 15 on Apple silicon ([providers](docs/processors.md)) |
| `cpu` | `openhal.cpu`: what the providers share, and the I/O APIC, 8254 and PSCI some hypervisors lack |
| `terminal` | `openhal.terminal`: terminals that are left and joined again; `openhal-terminal` gives one on openbus ([how](docs/terminal.md)) |
| `cpu-harness`, `virtio-harness` | the machine and the guest, for the tests |

The provider for macOS has never started a machine, as hosted Macs give none; `tools/try-on-a-mac.sh` is for a
person with one. The specification is openlifa's; what two or more repositories share comes from
[base](https://github.com/luban-os/base).

## Build and test

```bash
xlings install              # mcpp and mtest, as .xlings.json pins them
mcpp build --workspace
mtest run --set full
```

## License

Apache-2.0.
