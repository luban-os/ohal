# openhal.codec

Video, encoded and decoded for a program that loads no driver, over a connection (openhal §13): the conversation, and VP9 by a
program, which is there in an ok image and where there is no hardware. The system's hardware is
[`openhal.codec.system`](../codec-hardware).

```cpp
import openhal.codec.vp9;

openhal::codec::serve(connection, openhal::codec::by_program());    // until its user goes
```

| In `src/` | What it holds |
|---|---|
| `provider.cppm` | `serve`, the conversation, and `Backend` and `Coder`, what one way to have video has to answer |
| `colours.cppm` | pixels as video has them, and back: BT.709, the narrow range |
| `vp9.cppm` | `by_program`: libvpx's VP9 |

- **A picture's memory is the user's.** An encoder says when it looks at the picture no more (`read`), which is before its answer.
- **What a user sends is checked once**, in the conversation: a picture lies within its memory, and its bytes are copied before they
  are decoded.
- Bits follow `pace` while it runs. A picture that was lost is told (`lost`), and the next one refers to none before it.
- Without the feature `vp9` the package is the conversation alone.

`mcpp test -p codec` runs its cases and openhal's own. More: [video to another computer](../../docs/video.md).
