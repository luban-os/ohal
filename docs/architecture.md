# Architecture

`ohal` implements [openhal](https://github.com/openlifa/openhal): which devices this machine has, for a program that
uses them, and the devices and processors of a virtual machine, for whoever runs one. The one idea is that a device is
seen from two sides, the program that uses it and the kernel that drives it, and that an implementation is handed what
it needs by whoever puts it together: where bytes go, what may be reached, which disk or file service answers.

## The problem

- Each system lists its devices and offers a hypervisor its own way, and "could not read" must never pass for "none".
- A machine's devices follow pointers into memory the guest writes, and a slow disk must not stall the machine.
- A guest's network must need no right on the host, and what leaves by it must be decided.
- Whoever looks at a terminal comes and goes; the program on it must go on.

## The model

| Term | Definition |
|---|---|
| standard | openhal: interfaces, types and conformance checks; it holds no implementation (openhal §2.2) |
| HAL view | a program uses a device through an interface (openhal §1.1) |
| kernel view | a guest's kernel drives a device of a machine, on processors a provider gives |
| machine device | an `openhal::machine::Device`: registers, notifications and an interrupt line over guest memory |
| processors' provider | a program that holds a hypervisor and gives a machine its processors (openhal §9.9) |
| owner | whoever composes a device and hands it its bytes, its disk or its decisions |
| viewer | one who is looking at a terminal: it joins, leaves and joins again |

## Parts

```text
  HAL view                              kernel view
  host · display · audio · power ·      virtio.* · disk · net.user · cpu (and the program openhal-cpu)
  gpu · terminal · client
            └──────────────────────────────────┬──────────────────────────────────┘
                          openhal: the interfaces and their conformance checks
                    openkal  ·  base (opensal, openbus, xbus)  ·  system headers, in src/native/
```

| Module | What it answers | Uses |
|---|---|---|
| `openhal.host` | this machine's devices by kind | `openhal`; one unit per system |
| `openhal.link`, `.link.talk` | a connection with handles and memory both map; what a provider of any class does | `openhal.provider`, openkal |
| `openhal.client.displays`, `.sound`, `.power` | a program's side of a provider | `openhal.link` |
| `openhal.display.provider`, `.headless`, `.system` | displays and input over a connection: in memory, windows, a machine's monitors ([more](displays-and-sound.md)) | `openhal.link`; SDL, DRM and evdev in `src/native/` |
| `openhal.audio.provider`, `.headless`, `.server`, `.mix`, `.system` | sound over a connection: in memory, a sound server's, the kernel's devices, Core Audio and WASAPI ([more](displays-and-sound.md)) | `openhal.link`; SDL and ALSA's calls in `src/native/` |
| `openhal.power.provider`, `.stated`, `.files`, `.system` | what a computer runs by, over a connection: as a program states it, in Linux's files, by the system | `openhal.link`; the kernel's events, IOKit and Windows' settings in `src/native/` |
| `openhal.virtio`, `.block`, `.net`, `.input`, `.gpu`, `.render`, `.sound` | a machine's devices | `openhal.machine` only |
| `openhal.disk.format`, `.raw`, `.qcow2` | a disk in a file, and upon others ([the format](disk-format.md)) | `openhal.disk`, openkal |
| `openhal.net.user` | a guest's network | openkal |
| `openhal.cpu.provider`, `.ioapic`, `.pit`, `.arm64` | what providers share | `openhal.cpu`, openkal |
| `openhal.cpu.hypervisor` | this system's hypervisor as a machine's processors: KVM, WHP or HVF | `.cpu.provider` |
| `openhal.gpu.provider`, `.renderer`, `.ring`, `.objects`, `.memory` | this system's graphics cards over a connection ([graphics](graphics.md)) | `openhal.gpu`, `luban.venus`, Vulkan's loader, openkal |
| `openhal.terminal.pty` | terminals left and joined again | `openhal.terminal`; serving, openbus |

No device module imports another's implementation: `block` asks any disk and `net` hands frames to any function, and
the owner joins them. A machine's screen is shown, and its keyboard typed at, by whoever has both: a display of `client` for a device of
`virtio`. A provider for programs is a conversation and a `Backend`: what a user says is checked in the first, once.
`provider::Host` is what a hypervisor has to answer; `src/native/kvm`, `whp` and `hvf` answer it, one of them in a build.

## How it goes

A machine's processors ([what each provider needs and gives up](processors.md)):

1. The machine starts the program with a connection as its input; `provider::program` adopts it and calls `serve`.
2. `hypervisor::open` (`src/native/`) opens the hypervisor; the provider says `hello`, or `refused`.
3. `create` brings the memory file, and `Host::create` makes the machine. Rights are given up in these two steps.
4. `notify`, `interrupt` and `register` set up events and shared registers; `run` lets the processors in. What
   `Registers` cannot answer goes out as `access` (`Processors::ask`, `modules/cpu/src/provider.cppm`).

A guest's request to a device ([what each is given](devices.md)):

1. The guest writes the notify register, and the machine calls `Device::notify`; `Mmio::serve_all` serves the queues.
2. `Mmio::take` follows the descriptor chain through `Memory::at`; a queue it cannot follow needs a reset.
3. A console or a random source answers there. A disk or a shared directory is `Submitting`: the request is copied,
   submitted with no lock held, and answered from any context.
4. `finish` returns it on the used ring and raises the line; a queue reset meanwhile gets nothing.

A network card's frames go to `net.user`, whose thread asks its owner before a name or a connection ([net](net.md)).

A terminal left and joined again ([the program](terminal.md)):

1. `openhal-terminal` offers the stream and its control on a router, then starts the program on a terminal of its own.
2. What the program writes goes to `Kept::wrote` and to every viewer.
3. A viewer that joins (`join`, `pty.cppm`) is given the modes that hold and the last output (`Kept::given`), then
   what follows. One who leaves, or falls 8 MiB behind, ends only its stream. The provider ends with the program.

## Decisions

| Decision | Because | Instead of |
|---|---|---|
| A provider is a program of its own | it holds the hypervisor alone, and drops rights | in the machine |
| One program, `openhal-cpu`, on every system | whoever starts it looks for one name; a build has one hypervisor | one for each |
| The network answers the guest's frames itself | it needs no right on the host, and asks | a host interface |
| A submitted request is a copy | who answers never touches guest memory (openhal §9.14) | shared buffers |
| An unfollowable queue stops the device | a guest's writes never reach outside (openhal §9.12) | skipping it |
| `ioapic`, `pit`, `whp.pc` are outside bindings | they are tested on every system | `src/native/` |
| Windows' hypervisor libraries load at start | a system without them is told so | linking them |
| A terminal keeps no questions to a terminal | a later viewer would answer into the input | every byte |
| A disk's data is durable before the table that names it | only unflushed writes are lost if it stops midway | any order |
| A disk's format is a part of qcow2 | other tools read it | one of our own |
| A disk knows the one beneath by its identity | a path says nothing about what is there | a path |
| A sound server is spoken to by its protocol | its library may not load into a program built elsewhere | loading it |
| A provider of displays or sound is one program's | it ends with it, and sees nothing of another | a service for all |

## What holds it

| Guarantee | What fails |
|---|---|
| a source says what it cannot read | `OpenHal.ThisMachinesSourceConforms` |
| providers, terminals and disks keep openhal's contracts | `provider_test`, `*.HoldsWhatOpenhalAsks`, `Terminal.ItHoldsOpenhalsCheck`, `Disk.EveryWayHoldsWhatOpenhalAsks` |
| KVM and Windows providers drop rights | `CpuKvm.WhatItGaveUpIsRefused`, `*.ItKeepsOnlyWhatAMachineNeeds` |
| a guest's random input reaches nothing outside | `Virtio.RandomInput*`, `Net.RandomInput*`; nightly at length |
| processors really run | CI jobs `kvm`, `arm64-kvm`, `whp`, which fail on a skip |
| each requirement of `tests/ledgers/` has a passing case | `mtest gate` |
| no xlings, Luban or desktop module; headers in `src/native/` | `tools/lint.sh` |

## Limits

- `virtio.gpu` is a screen in two dimensions, `virtio.render` a card without one.
- The network is IPv4, and a guest is come to only through its owner. A Windows terminal carries the console host's drawing.
- `openhal.host` reads no input devices on macOS, and nothing in an ok image.
- Providers: Linux (x86_64, arm64), Windows (x86_64) and macOS 15 on Apple silicon, where no machine was started
  yet. The Windows one can still read what its user can and reach the network.
