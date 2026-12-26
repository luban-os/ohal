# A machine's devices

Each is virtio over mmio (openhal §9.11 to §9.20). What a guest writes is not trusted: a queue is followed only as
far as it lies in the guest's memory, and what does not fit is refused or dropped.

| Module | Device | Its owner gives it |
|---|---|---|
| `openhal.virtio` | a console, a random source, a control channel, a shared directory | where the bytes go and come from; a file service |
| `openhal.virtio.block` | a disk | a disk (`openhal.disk`, or one's own), or a function that moves sectors and says when it has |
| `openhal.virtio.net` | a network card | a function that takes each frame; frames for the guest by `receive`, which says whether there was room |
| `openhal.virtio.input` | a keyboard, a pointer or a touch screen | events, by the report |
| `openhal.virtio.gpu` | a display of one screen | functions that are given the screen, what of it changed, and the pointer |
| `openhal.virtio.render` | a graphics card without a screen | what a provider of cards says of itself, a conversation with one for each program of the guest, and memory ([graphics](graphics.md#a-machines-card)) |
| `openhal.virtio.sound` | one stereo output and one input, signed 16-bit samples at 48000 frames a second | what plays and records, at the pace of its own clock |

`openhal.net.user` stands behind a network card: `send` goes to its `from_guest`, `room` to its `room`, and its
frames to the card's `receive`. The events openhal's displays report (openhal §7) are evdev's, as an input device's are: what a person does
at a window goes to a machine as it is.
