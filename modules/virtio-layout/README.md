# openhal.virtio.layout

What a driver and a device of virtio 1.2 say to each other over mmio, as numbers and as structures in memory. One file, without the
standard library, without allocation and without an interface of openhal: for the devices of [`openhal.virtio`](../virtio), and for
a kernel that drives such.

```cpp
import openhal.virtio.layout;

namespace v = openhal::virtio::layout;
static_assert(sizeof(v::Descriptor) == 16 && v::reg::queue_descriptors == 0x080);
```

| Of the standard | Here |
|---|---|
| registers, status, why a device interrupts | `reg`, `status`, `why` |
| features every device has, and the numbers of the devices | `feature`, `device` |
| a split queue | `Descriptor`, `Available`, `Used`, `UsedOne` |
| requests and configurations of a class | a namespace of each: block, net, console, input, gpu, sound, files |

- Every number is little-endian, as every processor this is for is.
- **Nothing here looks at what the other side wrote**, which is untrusted. Whoever reads a structure copies it out first.

`mcpp test -p virtio-layout` holds each size and place against the standard's text.
