# openhal.codec.system

The video hardware of this system for [`openhal.codec`](../codec), and `openhal-codec`, the program that gives it to one user over
a connection (openhal §13). Where there is no hardware a program encodes and decodes.

```bash
openhal-codec --says                                  # what there is, for a person
OPENHAL_CODEC=<path of openhal-codec> some-program    # its video is coded there
```

| System | Encodes and decodes |
|---|---|
| Linux, Windows, a card of NVIDIA | H.265 by the card's encoder, decoded by Vulkan |
| Linux, Windows, another card | H.265 by Vulkan's video, as far as its driver has it |
| macOS | H.264 and H.265 by VideoToolbox |
| Linux on arm64 | VP9 by a program: the index has no loader of Vulkan there |

- **The driver is loaded by this process alone**, which serves one program and ends with it.
- Pixels go to the card and come back in the card's own layout; colours are converted there.
- A form the hardware does not have at a size is not offered, and nobody has to try it to know.

`mcpp test -p codec-hardware` runs its cases on the hardware there is, and says what it passed over. `OPENHAL_TEST_MEASURE=120`
measures at so many pictures a second. More: [video to another computer](../../docs/video.md).
