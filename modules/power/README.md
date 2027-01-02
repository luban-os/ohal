# openhal.power

What a computer runs by, told to a program over a connection (openhal §14): whether it is plugged in, whether it was asked to save, and
each battery there is. `openhal-power` is the program that does it with the system's word.

```bash
OPENHAL_POWER=<path of openhal-power> some-program    # it knows when to do less
```

```cpp
import openhal.client.power;

auto power = openhal::client::Power::open([] { look_again(); });
if (const auto supply = (*power)->supply(); supply && supply->saves == openhal::Known::yes) draw_less();
```

| In `src/` | What it holds |
|---|---|
| `provider.cppm` | `serve`, the conversation: what is worth a message, and which battery has which number; `Backend`, what one way to know it has to answer |
| `stated.cppm` | `Stated`, which a program fills itself: one that heard it elsewhere, as an application of Android, or a test |
| `files.cppm` | what the kernel of Linux says in files, beneath any directory |
| `system.cppm`, `native/` | this system's: those files and the kernel's events, IOKit's power sources, Windows' sum of its batteries |
| `main.cpp` | the program `openhal-power`, one for each program that asks |

- **Two parts.** `--parts=supply` says what the computer runs by and whether it saves, and nothing of any battery, by which one computer could be told from another.
- **What a system does not say is not known**, and not no.
- **Nothing is asked again and again where the system tells of a change**, as macOS and Windows do. On Linux it is looked at every half minute
  besides: many a battery does not say that it is a hundredth emptier, and of a mode that saves the kernel says nothing.

`mcpp test -p power` runs the cases: by what a test states, by a tree of files, and by what this computer says.
