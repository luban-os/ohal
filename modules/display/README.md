# openhal.display

Displays and input, given over a connection to a program that reaches no window system (openhal §6 and §7), and
`openhal-display`, the program that gives them.

```bash
OPENHAL_DISPLAY=<path of openhal-display> some-program    # its displays are windows here
openhal-display --monitors                                # as its provider in a machine: the monitors themselves
```

| In `src/` | What it holds |
|---|---|
| `provider.cppm` | `serve`, the conversation, and `Backend`, what one way to have displays has to answer |
| `headless.cppm` | displays in memory, and a person at them who is a program: for tests, and for a desktop nobody sits at |
| `system.cppm`, `native/` | windows by SDL, for Linux, macOS and Windows; a machine's monitors by DRM and its people's hands by evdev, on Linux |
| `../patches/` | SDL, for this program alone (mcpp applies them): fewer questions to the server as it starts on X11; on Wayland, what changed of a picture, and a border that came before the first one |
| `main.cpp` | the program `openhal-display`, one for each program that has displays |

- **What a user says is checked once**, in the conversation, for every way there is: a picture lies within its memory, a number
  names what is there, and a part that was not given (`--parts=`) is not there.
- **A frame is shown before the next one is taken.** A window nobody sees asks for none.
- **A picture is read where its program keeps it**, by an X server of this machine and by a compositor of Wayland: it is given the
  file of the memory once, and nobody here copies a pixel (`native/x11.cpp`, `native/wayland.cpp`).
- **The system beneath is carried and not interpreted**: its clipboard, input method, file chooser and what is dropped upon a
  window cross as they are.
- `windows` and `monitors` are features. A program that has displays in memory alone takes neither (`default-features = false`).

`OPENHAL_OPEN_AT=x,y` is for what runs beside a person's work, as a check does: a window opens there, in the system's own numbers, and the
person's keys stay where they are.

`mcpp test -p display` runs its cases with a window system that is pretended; `OPENHAL_TEST_WINDOWS=1` takes the
real one, and `nobody` where no person is at it. More:
[displays and sound](../../docs/displays-and-sound.md).
