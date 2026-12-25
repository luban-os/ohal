# ohal

The implementations of [openhal](https://github.com/openlifa/openhal): the devices a program uses, and those a virtual
machine is made of.

A part of [Luban OS](https://github.com/luban-os/luban), used by [mvm](https://github.com/luban-os/mvm) and
[xdesk](https://github.com/luban-os/xdesk). C++23 modules, for Linux, macOS and Windows.

> **Status: in development.** The provider for macOS has never started a machine, as hosted Macs give none:
> `tools/try-on-a-mac.sh` is for a person with one.

```cpp
import openhal.host;

const openhal::host::Host here;
auto gpus = here.list(openhal::Kind::Gpu);      // or why they could not be read; never an empty list instead
```

| `modules/` | What it holds |
|---|---|
| [`host`](modules/host) | this machine's devices by kind |
| [`emu`](modules/emu) | a virtual display with its clipboard; a machine's screen as one, and a window's events as an input device's reports |
| [`virtio`](modules/virtio) | a machine's devices as virtio over mmio: console, random source, control channel, shared directory, disk, network card, keyboard, pointer, touch screen, display, sound |
| [`disk`](modules/disk), [`net`](modules/net) | a file as a disk, with a second one for what is written; a network for a guest without a right on the host |
| [`cpu`](modules/cpu) | the processors of a machine, and `openhal-cpu`, the program that gives them: KVM, the Windows Hypervisor Platform or Hypervisor.framework, as the system is |
| [`gpu`](modules/gpu) | the system's graphics cards for programs that load no driver, and `openhal-gpu`, the program that gives them |
| [`terminal`](modules/terminal) | terminals that are left and joined again, also as a program on openbus |

## What it is not

- Not the standard: what an interface means is said in openhal, whose checks these pass.
- Not a machine: mvm puts processors, memory and devices together.
- Not an emulator of processors: a provider needs the hypervisor of its system.

## Documents

[Architecture](docs/architecture.md) | [a machine's devices](docs/devices.md) | [the network](docs/net.md) |
[processors](docs/processors.md) | [graphics cards](docs/graphics.md) | [terminals](docs/terminal.md)

## Build and test

```bash
xlings install              # mcpp and mtest, as .xlings.json pins them
mcpp build --workspace
mtest run --set full
```

## License

Apache-2.0.
