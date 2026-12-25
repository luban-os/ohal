# openhal.client

A program's side of the providers of openhal: displays with their pictures, and sound that is written and read as files are. It
is over openkal alone, so it is part of a program of any system, and of an ok image.

```cpp
import openhal.client.sound;

auto sound = openhal::client::Sound::open();                       // OPENHAL_AUDIO, or `openhal-audio`
if (!sound) return report(sound.error());
auto stream = (*sound)->stream({.format = {48000, 2}});
(*stream)->start();
while ((*stream)->wait(480, 1s)) (*stream)->put(next(480));        // 10 ms at a time
```

| Module | What it holds |
|---|---|
| `openhal.client.displays` | `Displays`, the conversation of openhal §6; `Pictures`, which take turns and say what of them is stale |
| `openhal.client.sound` | `Sound`, the endpoints there are; `Stream`, a ring that is waited for, its delay and its volume |
| `openhal.client.user` | what both are made of: the first words, the parts that were given, and `Memory` the provider knows by a number |

- Any thread says; one hears. `woken` is called when something has come, so that a program waits for all it waits for at once.
- Cards have their client elsewhere: [mvulkan](https://github.com/luban-os/mvulkan), which is a driver of Vulkan.

The cases are those of [`display`](../display) and [`audio`](../audio), which talk to it.
