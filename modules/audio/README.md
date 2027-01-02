# openhal.audio

Sound, played and recorded for a program over a connection (openhal §5), and `openhal-audio`, the program that does it with the
system's own.

```bash
OPENHAL_AUDIO=<path of openhal-audio> some-program    # what it plays is heard here
```

| In `src/` | What it holds |
|---|---|
| `provider.cppm` | `serve`, the conversation and the rings; `Backend`, what one way to have sound has to answer |
| `needs.cppm` | how much has to lie at an endpoint for it to play without a break: found out by playing, and kept for the next stream |
| `server.cppm` | a sound server's: PulseAudio's protocol, which PipeWire speaks too, over a connection at a name and by no library |
| `mix.cppm` | many streams of any form on an endpoint of one: rates by a windowed sinc, channels, and their sum |
| `headless.cppm` | sound nobody hears, at the pace it would be, for tests and for a program that has no ears near it |
| `system.cppm`, `native/` | Core Audio and WASAPI by SDL; the kernel's own devices on Linux, where nobody serves them |
| `main.cpp` | the program `openhal-audio`, one for each program that has sound |

- **No message crosses for sound that flows.** It lies in a ring both sides map, and a program sleeps until it has room.
- **How soon it is heard is the program's to say**, at any time (`latency`): little for an instrument, much for a record, which wakes the computer seldom.
- **Recording is a part of its own** (`--parts=play`): one that was not given it hears nothing.
- `program` and `sdl` are features. `openhal-audio` for macOS or Windows is built with `--features sdl`; on Linux it needs no library. A
  program that talks to another's sound takes neither (`default-features = false`).

`mcpp test -p audio` runs its cases with endpoints that are pretended. `OPENHAL_TEST_SOUND=system` takes the system's, and
`devices` the kernel's: silence is played there, and what is recorded is looked at by nobody. More:
[displays and sound](../../docs/displays-and-sound.md).
