# openhal.link

The connection between a provider of devices and its user (openhal §3): messages with handles, and memory both of them map.
Both sides of every class are written over it, and it is over openkal alone.

```cpp
import openhal.link;

auto provider = openhal::link::reach("OPENHAL_AUDIO", "openhal-audio");    // started, or met where it listens
if (!provider) return report(provider.error());
provider->end->send(bytes, std::span(&memory->file(), 1));
```

| Module | What it holds |
|---|---|
| `openhal.link` | `End`, one end of a connection; `Inbox`, which gathers what it says; `Shared`, memory both map; `reach` and `meet`, how a user comes to a provider; `dial`, a connection of bytes to a name |
| `openhal.link.talk` | what a provider of any class does: its `hello`, the `Parts` that were given, the `Memories` its user shares, and `Misfit`, which ends the conversation with a reason |

- **Neither side believes the other.** A message that is too long, a handle of another kind and a file shorter than was said are
  answers and no faults. An inbox nobody empties is read no further.
- **A provider that was started ends with whoever holds it.**

`mcpp test -p link` runs its cases.
