# openhal.gpu

The system's graphics cards, given over a connection to a program that cannot load their driver: an ok image, or one that is
kept from the system. The program writes Vulkan's commands into memory it shares, and `openhal-gpu` carries them out.

```bash
VK_DRIVER_FILES=<a driver's manifest> OPENHAL_GPU=<path of openhal-gpu> cards    # any program over mvulkan
```

| In `src/` | What it holds |
|---|---|
| `provider.cppm` | `serve`, the conversation of openhal §11; `program`, what `openhal-gpu` is |
| `ring.cppm` | a ring of commands as its reader has it: a thread, how far it has come, and waiting |
| `timeline.cppm` | a queue whose user asks when it has done what it was given |
| `renderer.cppm` | the commands: most by the driver's function of their name; rings, devices and memory by code of their own |
| `objects.cppm` | the program's objects by the numbers it gave them, and what it is shown of a card's memory |
| `memory.cppm` | the files a program shares, each mapped once |
| `drivers.cppm` | which drivers are for cards a computer does not have, and are not loaded |
| `loader.cppm`, `native/` | Vulkan's loader: the index's `compat.vulkan`, or none on Linux on arm64, where the index lacks a part of it |
| `main.cpp` | the program `openhal-gpu`, one for each program that uses a card |

- **It is the same source for every system.** Vulkan's loader finds the drivers there are.
- **Commands** are those of [mvulkan](https://github.com/luban-os/mvulkan)'s `luban.venus`, in the format of Mesa's Venus.
- **Memory a program maps is its own file**, which the driver takes (`VK_EXT_external_memory_host`). A card whose driver
  cannot is not shown.
- It draws nothing by itself and shows no window: pictures come back in shared memory.

`mcpp test -p gpu` runs its cases; without a card, `VK_DRIVER_FILES` names a software driver (`xlings install
mesa-lavapipe`), and on macOS MoltenVK (`moltenvk`). More: [graphics cards](../../docs/graphics.md).
