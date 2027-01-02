# ohal

The implementations of [openhal](https://github.com/openlifa/openhal): the devices a program uses, and those a virtual
machine is made of.

A part of [Luban OS](https://github.com/luban-os/luban), whose runs have their graphics cards and terminals from it, as the
machines of [mvm](https://github.com/luban-os/mvm) have their devices. C++23 modules, for Linux, macOS and Windows.

> **Status: in development.** The provider for macOS has never started a machine: `tools/try-on-a-mac.sh` is for who has a Mac.

```cpp
import openhal.host;

const openhal::host::Host here;
auto gpus = here.list(openhal::Kind::Gpu);      // or why they could not be read; never an empty list instead
```

| `modules/` | What it holds |
|---|---|
| [`host`](modules/host) | this system's devices by kind |
| [`display`](modules/display), [`audio`](modules/audio), [`gpu`](modules/gpu), [`power`](modules/power) | displays and input, sound, graphics cards, and what the computer runs by, for programs that reach none; `openhal-display`, `openhal-audio`, `openhal-gpu` and `openhal-power` give them |
| [`terminal`](modules/terminal) | terminals that are left and joined again, also as a program on openbus |
| [`far`](modules/far), [`codec`](modules/codec), [`codec-hardware`](modules/codec-hardware) | displays, input and sound of another computer over a stream; video, and `openhal-codec`, which gives this system's hardware for it |
| [`client`](modules/client), [`link`](modules/link) | a program's side of those providers; the connection between the two |
| [`cpu`](modules/cpu) | the processors of a machine, and `openhal-cpu`, which gives them: KVM, the Windows Hypervisor Platform or Hypervisor.framework |
| [`virtio`](modules/virtio), [`virtio-layout`](modules/virtio-layout) | a machine's devices as virtio over mmio: console, control channel, shared directory, disk, network card, input, display, graphics card, sound; what both sides have of it in memory |
| [`disk`](modules/disk), [`net`](modules/net) | a machine's disk in a file, raw or qcow2, upon others; a network for a guest without a right on the host |

## What it is not

- Not the standard: what an interface means is said in openhal, whose checks these pass.
- Not a machine: mvm puts processors, memory and devices together.

## Documents

[Architecture](docs/architecture.md) | [displays and sound](docs/displays-and-sound.md) | [video](docs/video.md) | [graphics cards](docs/graphics.md) |
[terminals](docs/terminal.md) | [a machine's devices](docs/devices.md) | [disks](docs/disk-format.md) | [the network](docs/net.md) |
[processors](docs/processors.md)

## Build and test

```bash
xlings install              # mcpp and mtest, as xlings.toml pins them
mcpp build --workspace
mtest run --set full
```

## License

Apache-2.0.
