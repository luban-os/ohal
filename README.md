# ohal

The implementations of [openhal](https://github.com/openlifa/openhal) (`open*` is a standard, the short
name its implementation; this repository was `luban-os/hal`): the devices a program of
[Luban OS](https://github.com/luban-os/luban) and [xdesk](https://github.com/luban-os/xdesk) uses.
C++23 modules, Linux, macOS and Windows.

| `modules/` | What |
|---|---|
| `host` | `openhal.host`: this machine's devices by kind, a virtual display and clipboard; one binding per system (`src/native`) |
| `emu` | `openhal.emu`: a machine's emulated devices (a display whose frames are shared, which also shows a virtual machine's screen; input); `openhal.emu.evdev`: a window's input events as an input device's reports |
| `virtio` | `openhal.virtio`: a machine's devices as virtio over mmio: console, random source, control channel, shared directory (to a file service it is given); `openhal.virtio.block`: a disk (to a disk it is given); `openhal.virtio.net`: a network card (frames to a function it is given); `openhal.virtio.input`: a keyboard, a pointer or a touch screen (events given to it by the report); `openhal.virtio.gpu`: a display of one screen (the screen, what of it changed and the pointer to functions it is given); `openhal.virtio.sound`: one stereo output and one input of signed 16-bit samples at 48000 frames a second (frames played and recorded at the pace of its owner's clock) |
| `virtio-harness` | a guest, for the tests of devices |
| `disk` | `openhal.disk`: a disk over a file as it is, and over a read-only one with a second file that keeps what is written |
| `net` | `openhal.net.user`: a network for a guest without any right on the host (ARP, DHCP, DNS, ping of the gateway, UDP, TCP over openkal's connections); every name, and every connection with its name, address and port, is first put to a function its owner gives ([what is asked when](docs/net.md)), and the host's loopback is reached only where that is said. It pairs with `openhal.virtio.net`: `send` to `from_guest`, `room` to `room`, and its frames to `receive` |
| `cpu` | `openhal.cpu.provider`: what every processors' provider of a machine shares (openhal §9): the conversation, the processors' threads, the shared registers, events as pipes; `openhal.cpu.{ioapic,pit,arm64}`: what some hypervisors lack |
| `cpu-harness` | the machine's side of a provider, for the tests of providers |
| `cpu-kvm` | the processors of a machine on a Linux with KVM, x86_64 or arm64 (openhal §9): a library, and `openhal-cpu-kvm`, a provider that holds `/dev/kvm` and nothing else |
| `cpu-whp` | the processors of a machine on an x86_64 Windows with the Windows Hypervisor Platform: a library, and `openhal-cpu-whp`, which starts no program and writes no file of the user's |
| `cpu-hvf` | the processors of a machine on a Mac with Apple silicon, macOS 15 or later, from Hypervisor.framework: a library, and `openhal-cpu-hvf`, which is signed for it (`tools/sign-macos.sh`) and enters a sandbox that allows nothing. An idle processor looks again each millisecond, since the framework's controller does not tell of an interrupt that waits; never tried on a Mac, as the hosted runners give no virtual machine |
| `terminal` | terminals that are left and joined again (openhal §10): a pseudo-terminal on Linux and macOS, a pseudo console on Windows (1809 and later); the library `openhal.terminal.pty`, and `openhal-terminal`, a program that gives one on openbus |

The specification is openlifa's (`openlifa.openhal`); what two or more repositories share comes from
[base](https://github.com/luban-os/base) (`opensal`, `luban.testkit`).

## Processors

A provider is a program a machine starts with one end of a connection as its input (openhal §9.9).
`openhal-cpu-whp` needs the Windows feature HypervisorPlatform (as an administrator:
`DISM /Online /Enable-Feature /FeatureName:HypervisorPlatform /All`, then restart); without it it says
`refused`. It can take from itself only what Windows lets a running program give up: it can still read
what its user can read and reach the network.

`openhal-cpu-hvf` needs the entitlement `com.apple.security.hypervisor`: `tools/sign-macos.sh <program>`
signs it ad hoc; without it the provider says `refused`. A Mac that is itself a virtual machine gives no
virtual machine (GitHub's do not), so openhal's checks of it are run by a person: `tools/try-on-a-mac.sh`
builds, signs and runs them, and prints what passed.

The cases of `openhal-cpu-kvm` for arm64 run on an emulated arm64 machine with KVM:
`tools/ci/arm64-kvm.sh`, with `qemu-system-aarch64` (or `QEMU`), `cpio` and `curl`; it fetches Alpine's
kernel and root files, whose digests it holds.

## A program on a terminal

```
openhal-terminal --bus <router> --as <path> --size <cols>x<rows> [--cwd <directory>] -- <program> [arguments]
openhal-terminal --check
```

It says `ready` once the terminal is offered at `<path>` (the bytes) and `<path>/control` (`describe`,
`resize`, `close`; the end as an event) and the program runs, and ends with the program's status
(openhal §10.7). Before `ready` its status is its own: 2 arguments, 69 no terminal here, 73 path refused,
75 no router, 127 the program cannot be started. On Windows the console host draws the program's screen and
that drawing is what is written; the console is in UTF-8, and an end by Ctrl-C is told as signal 2, by
`close` as signal 1.

## Build and test

```bash
xlings install              # mcpp and mtest, as .xlings.json pins them
mcpp build --workspace
mtest run --set full
```

## License

Apache-2.0.
