# ohal

The implementations of [openhal](https://github.com/openlifa/openhal) (`open*` is a standard, the short
name its implementation; this repository was `luban-os/hal`): the devices a program of
[Luban OS](https://github.com/luban-os/luban) and [xdesk](https://github.com/luban-os/xdesk) uses.
C++23 modules, Linux, macOS and Windows.

| Package | What |
|---|---|
| `openhal-host/` | `openhal.host`: this machine's devices by kind, a virtual display and clipboard; one binding per system (`src/native`) |
| `openhal-emu/` | `openhal.emu`: a machine's emulated devices (a display whose frames are shared, input) |
| `openhal-cpu-kvm/` | the processors of a machine on an x86_64 Linux: a library and a provider program that holds `/dev/kvm` and nothing else (openhal §9) |
| `openhal-virtio/` | `openhal.virtio`: a machine's devices as virtio over mmio: console, random source, control channel, shared directory (to a file service it is given) |
| `openhal-terminal/` | virtual terminals that are left and joined again (openhal §10): a pseudo-terminal on Linux and macOS, a pseudo console on Windows (1809 and later); the library `openhal.terminal.pty`, and a program that gives one terminal on openbus |

The specification is openlifa's (`openlifa.openhal`); what two or more repositories share comes from
[base](https://github.com/luban-os/base) (`opensal`, `luban.testkit`).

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
mtest run --set full        # tests/unit
```

## License

Apache-2.0.
