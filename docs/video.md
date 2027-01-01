# Video to another computer

A display that is lent to another computer shows there what a program draws here (`openhal.far`). What changes little is sent as it
is, whole and without a loss. What changes as a whole again and again, as a film or a game does, goes as video. This page states when
that is, who encodes and decodes it, and how long a picture takes.

```text
 program ─ picture ─ openhal.far.displays ─ film? ─ no ── what is other than before ──────┐
                                │ yes                                                    │ stream
                                └─ openhal-codec, encodes ── bits ───────────────────────┤
                                                                                         ▼
 screen ─ openhal-display ─ openhal.far.lends ── whole part, or bits ─ openhal-codec, decodes
```

## When a part is a film

- The same place changed again and again at a length worth it: three pictures of 96 KiB and more within 0.7 seconds; or two within three
  seconds that are longer than 1 MiB, or on the way for 0.1 seconds. And both sides have a codec for one form and that size.
- Where no hardware encodes, VP9 by a program does: pictures up to 1280 by 720, and larger ones where they are longer on the way as they are
  than a program takes for them, 20 nanoseconds a pixel. Over 14 Mbit/s one of 1920 by 1080 has 1.6 MB as it is, and 16 KB as
  video. A program decodes any size.
- What changes at once and would be on its way for more than 0.15 seconds goes as a film from its first picture on. How long that is, is told from
  a sixteenth of its rows, made short as the stream does, and from what the network was seen to carry; 100 Mbit/s where nothing was seen yet.
- The picture before the first of the film has arrived: what is sent raw may be four megabytes, and a film behind it would wait.
- One picture in sixty is compared, one row in sixteen, to see whether it still is a film. Afterwards the place is sent once more, whole and
  without a loss, as it is where nothing changed for 0.15 seconds.

## A large picture on a slow network

A window of 3840 by 2160 that opens has nine megabytes as it is, two to five seconds on a Wi-Fi. Nothing waits for them:

1. The size of the picture goes first, in one colour: 130 KB.
2. The picture goes as the first of a film, where somebody here encodes one.
3. It is made exact part by part, each no longer on its way than 0.04 seconds. What the program changes meanwhile goes before the next part.

From the end of drawing until the picture is seen, 3840 by 2160, H.265 by a GeForce RTX 4080; both ends on one computer but in the last line (2027-01):

| Network | As one whole | So |
|---|---|---|
| 1 Gbit/s, 0.5 ms | 0.17 to 0.20 s | 0.15 s |
| 50 Mbit/s, 30 ms | 0.90 s | 0.18 to 0.20 s |
| 22 Mbit/s, which stands still four times a second | 1.8 s | 0.20 s |
| two computers over the Wi-Fi below | 1.6 to 3.6 s, and once 5.4 s | 0.29 to 0.50 s |

## Pictures a second

- **The program has one beat**, that of the display it draws upon, however long the encoder takes. It is told that a picture is shown
  once the encoder looks at the one before no more, so the next comes to the encoder while the one before is still in it.
- A picture the network or the other side has no room for is left out. A program that draws after that one is not kept waiting.

## Bits a second

- As many as arrive without waiting. How long the quickest of a few late pictures was under way, held against the quickest of the last
  two seconds, says whether they wait for each other; the time a decoder takes is in both and does not count.
- They grow quickly to where it was too much the last time and slowly from there, and are lowered to what did arrive.
- A picture that was lost or left out is told to the encoder, whose next one refers to none that the other side does not have.

## How long a picture takes

Measured from the end of drawing until it is shown, 3840 by 2160 at 120 a second, 500 pictures, both ends on one computer with a
network between them of a given width and length (2027-01):

| Encodes and decodes | Network | Pictures a second | Half of them within | 99 of 100 within |
|---|---|---|---|---|
| GeForce RTX 4080, H.265 | 1 Gbit/s, 0.5 ms | 120 | 13.9 ms | 26.4 ms |
| the same | 50 Mbit/s, 30 ms | 120 | 36.2 ms | 45.9 ms |
| Apple M1 Pro, H.265 | 1 Gbit/s, 0.5 ms | 89 | 46.0 ms | 56.2 ms |
| the same | 50 Mbit/s, 30 ms | 86 | 62.1 ms | 87.2 ms |

The M1 Pro's encoder alone makes 89 such pictures a second, which is the limit there. Cards other than NVIDIA's and Windows have not been
measured.

Between two computers, a Linux without hardware that encodes (an i9-13900K, VP9 by a program) and a MacBook with an M1 Pro, over a 2.4 GHz
Wi-Fi that carried 14 Mbit/s; the whole picture changes, the display has 60 a second, and the Mac wrote down when each picture was there (the clocks are
known to 2 ms):

| Picture | Drawn a second | There a second | Half of them within | 99 of 100 within |
|---|---|---|---|---|
| 1280 by 720 | 60 | 44 | 32 ms | 384 ms |
| 1920 by 1080 | 57 to 60 | 43 to 45 | 43 to 72 ms | 183 to 214 ms |
| 2560 by 1600 | 49 | 43 | 96 ms | 254 ms |

As they are, without video, 3 to 9 of these arrived in a second. The slowest hundredth is the Wi-Fi's: an answer of the router itself took up to 160 ms.

The same two with hardware at both, a GeForce RTX 4080 that encodes and the M1 Pro that decodes, H.265, on a day when the Wi-Fi carried 9 Mbit/s:

| Picture | Drawn a second | There a second | Quickest | Half of them within | 99 of 100 within |
|---|---|---|---|---|---|
| 1280 by 720 | 60 | 41 to 43 | 13 ms | 30 to 33 ms | 155 to 166 ms |
| 1920 by 1080 | 46 to 54 | 35 to 41 | 14 ms | 40 to 67 ms | 168 to 336 ms |
| 2560 by 1600 | 55 | 41 | | 48 ms | 190 ms |
| 3840 by 2160 | 47 to 49 | 36 to 37 | 21 ms | 52 to 58 ms | 246 to 419 ms |

The network is the limit here and not the size of the picture. Messages of 16 KB by themselves, 60 a second, were half of them 45 ms later than the
quickest and one in a hundred 228 ms; messages of 1500 bytes paused for up to 190 ms.

Where that comes from was looked for with the same two, by `CodecHardware.AFilmBetweenTwoComputers`, which needs nothing but this repository and one
TCP connection. Pictures of 3840 by 2160, by turns with the first as one whole and as above, four times at 60 a second and three at 120:

| Display | The first picture | It is seen after | Drawn a second | Seen a second | Half of them within | 99 of 100 within |
|---|---|---|---|---|---|---|
| 60 a second | as one whole | 1.6 to 2.8 s | 51 to 58 | 33 to 36 | 43 to 52 ms | 219 to 312 ms |
| | as above | 0.33 to 0.50 s | 49 to 58 | 31 to 36 | 43 to 58 ms | 227 to 264 ms |
| 120 a second | as one whole | 2.0 to 3.6 s | 77 to 85 | 59 to 66 | 63 to 69 ms | 224 to 327 ms |
| | as above | 0.29 to 0.42 s | 70 to 91 | 55 to 69 | 51 to 60 ms | 186 to 240 ms |

Three to four times a second nothing arrives for more than 60 ms, a third of the time together, and of what arrives at once only the last is seen.
The pauses are one computer's: an echo on the same Wi-Fi came later than 30 ms to it in 15 to 30 % and to the other in 1 to 2 %. No program of the
other computer changes that. More under way at a time had 120 drawn and 86 seen, each 25 ms later: what was drawn while nothing arrives is old when it
is there. Datagrams of the same size at the same beat, without an answer, arrived 102 to 114 a second and as late; with a sixth or a third more of
them to repair from it was the same, for what is lost there is lost for a tenth of a second together.

## The hardware

- **NVIDIA**: encoded by the driver's own interface, which reads the picture where it lies in the program's memory; decoded by Vulkan. By
  Vulkan the same encoder takes three times as long for a picture of 3840 by 2160.
- **Others, Linux and Windows**: both by Vulkan's video extensions, H.265.
- **macOS**: VideoToolbox. An encoder that is told a quality ignores every limit of bits, so with a limit it is told an average, a most in
  a tenth of a second, and the coarsest picture it may make. Its low-latency way makes half as many pictures of this size and is not used.

## What is not trusted

Bits come from another computer. They are copied before they are read; what a decoder by hardware needs to know of a sequence is read
here, and a number out of its range ends the sequence with a reason. A driver that fails all the same takes `openhal-codec` with it,
which serves one program: the film goes on as whole pictures.
