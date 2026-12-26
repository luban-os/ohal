# openhal.virtio

The devices of a virtual machine, as its kernel drives them: virtio over mmio. The standard library is all it needs:
where bytes come from and go to is given by whoever puts the machine together.

```cpp
import openhal.virtio;

openhal::virtio::Console console{[](std::span<const std::byte> written) { show(written); }};
console.input(typed);                        // how many bytes it took
```

| Module | Devices |
|---|---|
| `openhal.virtio` | `Mmio`, which every device is; `Console`, `Random`, `Control`, `Share` (a directory a file service answers for) |
| `openhal.virtio.block` | `Block`, over any disk |
| `openhal.virtio.net` | `Net`, over any function that takes frames |
| `openhal.virtio.input` | `Input`: a keyboard, a pointer or a touch screen |
| `openhal.virtio.gpu` | `Gpu`: one screen in two dimensions |
| `openhal.virtio.render` | `Render`: a graphics card without a screen; a guest's program has a provider of cards of its own |
| `openhal.virtio.sound` | `Sound`: one output and one input |

- Everything the guest writes is untrusted: a queue that does not lie in its memory stops the device until the guest
  resets it.
- A disk's or a file service's request is a copy, answered from any thread; who answers never touches the guest's memory.
- No legacy virtio and no PCI. Vulkan's commands of a guest are carried, not looked at: `modules/gpu` does what they say.

`mcpp test -p virtio` drives them as a kernel does (`tests/support/`), with random input among the cases. More:
[a machine's devices](../../docs/devices.md).
