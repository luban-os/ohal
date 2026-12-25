# openhal.disk

The disks a machine's block device is given: a file as it is, or a file that is only read under a second one that keeps
what is written, so that many machines start from one image.

```cpp
import openhal.disk;
import openhal.virtio.block;

auto disk = openhal::disk::Overlay::over(image, changes);    // two files of openkal's, which stay the caller's
if (!disk) return report(disk.error());
openhal::virtio::Block device{**disk, false};
```

| Type | What it is |
|---|---|
| `Raw` | the file itself |
| `Overlay` | the first file under the second, which holds a table and the clusters of 64 KiB that were written |
| `Changes` | how an overlay reaches its second file; `Changes::of` for a file of openkal's |

- What `flush` answered with true is durable. Data is durable before the table names it, so that an end midway loses
  only what was not flushed.
- The overlay's format is its own. It reads no qcow2 and takes no snapshots.

The package is apart from `virtio`, which reaches no file: any type that meets `openhal::device::Disk` can stand in its
place. `mcpp test -p disk` runs its cases. More: [a machine's devices](../../docs/devices.md).
