# Graphics cards

A card's driver is a library of the system, made for one kernel and one C library. A program that loads no library of the
system uses the card through a process that does: `openhal-gpu` (openhal §11).

```text
 program ── Vulkan ── mvulkan ─┐                         ┌─ openhal-gpu ── Vulkan's loader ── the system's driver ── card
                               │  rings: commands        │
                               ├─ shared memory: what is mapped ─┤
                               └─ connection: a few words ┘
```

## How it goes

1. The program starts `openhal-gpu` with one end of a connection as its input. It says `hello`, or `refused` and why.
2. The program makes memory, gives it a number and sends the file. Commands name it by that number.
3. It makes a ring there. A thread of the provider reads the ring: it copies the bytes out, reads the command, looks its
   objects up by their numbers, and calls the driver's function.
4. A command that answers has its reply written to memory the ring's writer named. The ring's head says how far it has come.
5. When the ring has been empty for as long as its writer said, the provider says so in the ring's status and sleeps; the
   writer wakes it by a message. While both are busy nothing crosses the connection.

## Memory

| Of the driver's types | the program is shown |
|---|---|
| not visible to the host | the type |
| visible, and the driver takes a program's memory for it | the type; and where it is the card's own memory, also one that is not visible |
| visible, and it does not | the type without the visibility, or nothing where there is one like it |

So what a program maps is always its own file. Images a driver lays out as it likes are never put there.

## What is not trusted

- Bytes are copied out of shared memory before anything in them is looked at, since the program may change them meanwhile.
- A length, a count or a chain of structs beyond what was written is no command, and what a command may ask of memory to be
  read is bounded.
- A number that names nothing, or an object of another kind, ends the conversation with its reason.
- A wrong use of Vulkan itself is what it is with the driver in one's own process: undefined, and here the loss of this
  process alone, which serves one program and ends with it.

## What it costs

On a Linux with an RTX 4080, a frame of 256 x 256 pixels, recorded, submitted and waited for (`tools/measure` of mvulkan):

| Draws | Directly | By a provider |
|---|---|---|
| 1 | 0.045 ms | 0.050 ms |
| 1,000 | 0.108 ms | 0.206 ms |
| 10,000 | 0.447 ms | 1.391 ms |

## What it does not do yet

- Linux on arm64: the package index lacks a part of Vulkan's loader for it, so the provider there says that it has none.
- macOS has Vulkan as a library over Metal (MoltenVK). What it leaves out of Vulkan it says by `VK_KHR_portability_subset`, which
  Mesa's format has no name for: a program is not told, and draws with what is there.
- The provider keeps the rights of its user; which it can give up without a driver failing is not settled.
- A window: a program shows a picture itself, from the memory it mapped.
