# Displays and sound

A program that reaches no window system and no sound server, as an ok image or a program in a machine, has displays, input and sound
from a provider: a program of its own at the other end of a connection (openhal §3, §5 to §7). This page states what the two
here do, and what they leave to others.

## Whose is what

| | It decides | It does not |
|---|---|---|
| the program | what is drawn, which window it is, what a key means | where a window lies on a desktop |
| `openhal-display`, `openhal-audio` | which displays and endpoints there are, when a picture is shown, how sound comes to its endpoint | what is in a picture; the rules of a clipboard or of an input method |
| the system beneath | its desktop, its input methods, its sound server | |

A window of this system is a display that is **lent**: the program asks for one, it has a size its person gives it, and it may be
taken away. A monitor is there by itself. Both are one class, and a program that draws upon one draws upon the other.

## `openhal-display`

| | Windows | Monitors (`--monitors`) |
|---|---|---|
| Systems | Linux with Wayland or X11, macOS, Windows, by SDL | Linux, by DRM and evdev; a machine's, which nobody else drives |
| A picture is shown | by the window system, at its pace | at the next picture of the monitor's mode |
| Input | of the window that has it, with the text an input method gives | every device that is there, as it reports |
| Beside pictures | clipboard, what is dropped, the file chooser, menus, the pointer's shape | the pointer's shape |

- **A picture is read by the system itself where it can be**, in its program's memory, and nobody here copies it: an X server of this machine
  takes the memory's file by MIT-SHM, and a compositor of Wayland by `wl_shm`. The memory is the program's again as soon as the system says that
  it has read it, and only then is the picture said to be seen. A compositor may keep what it shows until the next picture comes; one that has
  not given it back within two pictures of the monitor's is given a copy, for as long as it does so: the first picture of a window waits
  that long there, 17 ms at 120 Hz, and none after it. `SDL_RENDER_DRIVER` names a renderer of
  SDL's instead.
- **One program has one provider.** Nothing of one program's is seen by another's.
- **What is not given is not there**: `--parts=display,hosted` is a provider without a clipboard and without files.
- **Displays in memory may be many programs' in one.** Their memories are read there and not mapped: a file its owner makes shorter
  under a mapping ends the program that reads it, and a read tells of it. `most_pixels` bounds the memory of one user's displays.
- **What is saved over keeps what it held** until the program writes, which then gives the file its length. A program that ends before has
  lost nobody anything.
- **What a display means goes past the pictures.** For a person who has the system read the screen, `provider.cppm` keeps which display speaks
  which protocol (`Subjects`) and makes a connection for each as long as somebody reads. The displays in memory have this part. The
  system's windows do not state it yet: what is said there has to be put in the words of AT-SPI, UI Automation and NSAccessibility first.
- **A device is read for somebody.** The conversation keeps which kinds of input its user listens to, and says nothing of the others. A gamepad
  nobody listens to is known and not open: SDL looks at an open one a thousand times a second, and what tells of gamepads begins a second after
  the first window, which it would delay. A user that wants them says `listens`.
- **A window is its program's** where the system asks a window for that, as X11 and Wayland do: `program` names it. macOS and Windows know a
  program by how it was started, and the part is not stated there.
- A key is told by its place on the keyboard (evdev's numbers), and what it writes is told apart from that as text.

## `openhal-audio`

| System | Sound is |
|---|---|
| Linux with a sound server | the server's, by PulseAudio's native protocol, version 14, at `PULSE_SERVER` or in the user's run-time directory. PipeWire answers it as well. No library is asked for, so a program that was built elsewhere has it too |
| Linux without one, as a machine | the kernel's devices, `/dev/snd`, whose streams are mixed here: such a device is one program's at a time |
| macOS, Windows | Core Audio and WASAPI, by SDL |

- A stream has the form its program gives it. Where its endpoint has another, the server, SDL or `openhal.audio.mix` converts it.
- A stream on the default endpoint moves with it. One on an endpoint that is taken away is closed, with its reason.
- `delay` is told a few times a second, so that pictures can be shown when their sound is heard.
- **How soon it is heard is the program's to say** (`latency`, openhal §5.8): for how long what it has given may lie at the provider, beside
  the ring. It may say it again while it plays, and nothing is left out for it. A program that says nothing lets a quarter of its ring's room lie
  there, and no more than 40 ms; of what is recorded, 10 ms.

  | Sound is | Where as little as can be is asked for | Where much is allowed |
  |---|---|---|
  | a sound server's | 2.5 ms at the server, and what its endpoint makes ahead: 5 to 8 ms in all | up to half a second, as far as the program has written it |
  | the kernel's devices | two periods of the device, which are of 2.5 to 10 ms, by what its first stream asked for | the same |
  | by SDL | a period of the device, by what its first stream asked for: 10 ms on a Mac. It stays so while the device is open, and `delay` says what it is | 20 ms, for the device takes that much at once whether it is there or not |
  | another computer's | what is said for there is said here. The way comes to it, and is in `delay` | the same, and as much goes ahead, so that a way that stands still for a while is not heard |

- **Much allowed is few wakes**: a second of sound takes 3 where 400 ms may lie, and 400 where as little as can be.
- **What an endpoint needs is found out once.** Where a sound server or a device had nothing to play in time, twice as much lies there from then on, up
  to 40 ms. That is kept in the user's run-time directory (`openhal-audio/`, a number for each endpoint) for the next stream, of any program; and a
  stream that played for a minute without a gap lets the next try a quarter less.
- What a system itself takes is not in anybody's hands: Windows shares its devices in pieces of about 10 ms.

## Tests

The conversations are checked by openhal's own checks (`openhal.conformance`) over displays and sound in memory, over SDL's pretended
systems, and in the CI over real ones: an X server and a Wayland compositor without a monitor, a sound server with an endpoint nobody
hears, and the desktops of macOS and Windows. A machine's monitors, input devices and sound devices are checked in a machine, by
[mvm](https://github.com/luban-os/mvm)'s tests.

## Limits

- On Linux SDL takes Wayland where the compositor has the protocol `fifo-v1` (GNOME 48, KDE Plasma 6.4) or no X server answers, and X11
  otherwise. `SDL_VIDEO_DRIVER=wayland` or `x11` decides it.
- Wayland tells no window where it lies, so `room_*` of a display has no size there; it gives the clipboard to a program that somebody
  has pressed a button or a key for, and to no other. The border of a window on GNOME is drawn by libdecor, and without that
  library there is none.
- `openhal-display --monitors` draws by copying into memory of the card's, not by the card. It takes one card's monitors.
- A window that draws its own frame has no snap menu of Windows over its button for the whole screen.
