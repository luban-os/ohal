# ohal

The implementations of [openhal](https://github.com/openlifa/openhal) (`open*` is a standard, the short
name its implementation; this repository was `luban-os/hal`): the devices a program of
[Luban OS](https://github.com/luban-os/luban) and [xdesk](https://github.com/luban-os/xdesk) uses.
C++23 modules, Linux, macOS and Windows.

| Package | What |
|---|---|
| `openhal-host/` | `openhal.host`: this machine's devices by kind, a virtual display and clipboard; one binding per system (`src/native`) |
| `openhal-emu/` | `openhal.emu`: a machine's emulated devices (a display whose frames are shared, input) |

The specification is openlifa's (`openlifa.openhal`); what two or more repositories share comes from
[base](https://github.com/luban-os/base) (`opensal`, `luban.testkit`).

## Build and test

```bash
xlings install              # mcpp and mtest, as .xlings.json pins them
mcpp build --workspace
mtest run --set full        # tests/unit
```

## License

Apache-2.0.
