# openhal.far

The devices of another computer, over a stream (openhal §3.13 to §3.17): displays, input and sound that are lent there and used here as
devices of this computer are. What carries the stream is its owner's to choose, as is who is let. Over openkal alone, so also part of an
image.

```cpp
import openhal.far.lends;       // where the devices are
auto lent = openhal::far::lend_displays(way, displays, {.at = "the desk", .window = "From the laptop"});
if (lent) (*lent)->run();

import openhal.far.displays;    // where they are used: a backend of openhal.display's provider
```

| In `src/` | What it holds |
|---|---|
| `lends.cppm` | `lend_displays`, `lend_sound`: a user of the devices' provider here, a provider to whoever has the other end |
| `displays.cppm`, `sounds.cppm` | displays and input, and sound, as a backend of a provider here |
| `picture.cppm` | what of a picture is other than in the one before, and what only moved |
| `film.cppm` | a part that changes as a whole again and again goes as video |
| `pace.cppm` | how much may be under way, so that no picture waits behind another |
| `line.cppm`, `meets.cppm`, `bell.cppm` | messages upon a stream, each way by a thread of its own; the first word |

- **Neither side believes the other.** A message that is none of its class ends the stream; a picture is checked before it is shown.
- **When the stream ends**, the devices are unplugged, which a program sees as with any device.
- A picture is whole when it arrives, without a loss where it is no film. A film is video as soon as both sides have a codec.

`mcpp test -p far` runs its cases over a stream in memory; those over hardware and a network of a given length are in
[`codec-hardware`](../codec-hardware). More: [video to another computer](../../docs/video.md).
