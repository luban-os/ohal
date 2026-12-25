# openhal.emu

A display and its input that nobody holds: what tests, agents and a desktop without a monitor run on, and what shows the
screen of a virtual machine in a window.

```cpp
import openhal.emu;

openhal::emu::VirtualDisplay display{{.width = 1280, .height = 720}};
send(display.hello());                       // to a program that draws, by opensal's wire
send(display.feed(received));                // its frames in; what goes back out
std::string picture = display.capture();     // PNG
```

| Module | What it holds |
|---|---|
| `openhal.emu` | `VirtualDisplay`: its picture, mode, clipboard and input; steps of input written as JSON; PNG |
| `openhal.emu.evdev` | a window's events as the reports a machine's keyboard, pointer or touch screen gives |

- It opens nothing: the bytes come and go by whatever carries them.
- It draws nothing itself, and its PNG is stored, not compressed.

Its cases are in the repository's `tests/unit`. More:
[openhal, chapter 6](https://github.com/openlifa/openhal) and [a machine's devices](../../docs/devices.md).
