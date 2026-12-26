# openhal.disk

The disks a machine's block device is given, whichever way they lie in a file (openhal §9.15): as they are, or in the room of what
was written to them, with others beneath.

```cpp
import openhal.disk.formats;
import openhal.virtio.block;

namespace disk = openhal::disk;
auto base = disk::qcow2().open(*disk::place_at("base.qcow2", false), false, nullptr);
auto mine = disk::qcow2().derive(*base, *disk::place_at("mine.qcow2", true, true));    // what is written goes there
openhal::virtio::Block device{**mine, false};
```

| Module | What it holds |
|---|---|
| `openhal.disk.format` | `Format`, a way to lie in a file, and `Open`, a disk that is open; `held`, `copy` and `compact`, the same for all |
| `openhal.disk.raw` | the file is the disk |
| `openhal.disk.qcow2` | a strict part of qcow2 version 3, which other tools read ([the format](../../docs/disk-format.md)) |
| `openhal.disk.place` | where a disk lies: openkal's files, or a test's that lose their power |
| `openhal.disk.formats` | all there are; a new one is a module and a line here |

- **What `flush` answered with success is durable**, and an end midway loses only what was not flushed.
- **A disk knows the one beneath it by its identity**, which is another once that was written: it is refused then, and is no other
  disk in silence.
- **A file somebody else made is not believed**: what leads outside of it, or to itself, is refused.

`mcpp test -p disk` runs its cases. More: [a machine's devices](../../docs/devices.md).
