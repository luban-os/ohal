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

1. The program starts `openhal-gpu` with one end of a connection as its input. It says `hello`, or `refused` and why, and loads
   the card's driver while the program goes on. The first instance waits for what is left of that.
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

Which types a driver takes a program's memory for is a question to a device. The first device the program makes answers it; a
program that asks for the memory before it has one waits for a device made for the question, which has no queue where the driver
allows that (`VK_KHR_maintenance9`).

Memory of a type visible to the host for which a program sends no file the provider makes itself, and gives the file when it
is asked for (`lend`). That is what a machine needs, whose program cannot say beforehand where such memory is to lie.

## A machine's card

```text
 program ── Vulkan ── Mesa's venus ── the guest's kernel │ virtio-gpu: openhal.virtio.render ─── openhal-gpu, one for each program
                            └─ rings and mapped memory ──┼── the same memory, placed among the guest's addresses ──┘
```

`openhal.virtio.render` is the device of openhal §9.20: virtio-gpu with contexts of Venus and no screen, which Linux has had the
driver of since 5.16 and Mesa the Vulkan. It carries the format and does not look into it. Each context is a conversation of
its own. Memory shows up in a range of addresses beside the guest's memory, where the processors' provider places its file while
the machine runs (`place`, §9.10). The device does one command after another; none waits for work of the card, which is what
fences are for.

Mesa's client counts on more than openhal's own does, and the provider keeps to it: rings that say they are there (`ALIVE`), a
ring that is woken looks for its whole time again, fences and semaphores that change hands by a file of a fence that has been
waited for, and no extension listed whose commands it does not know.

## Which drivers are loaded

Vulkan's loader loads every driver that is installed, and a distribution of Linux installs Mesa's for every card there is. The
program `openhal-gpu` has the loader pass over the drivers it knows to be for cards this computer does not have, and those that
draw by the processor where it has a card. Where no card answers then, every driver is loaded after all. Variables of the loader
(`VK_DRIVER_FILES` and the like) go before.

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

A program's start on the same computer, which has drivers for eight kinds of cards installed, from its first call to the end of
`vkCreateDevice`; medians of nine:

| | Time | Memory of the driver's process |
|---|---|---|
| Directly | 114 ms | 137 MiB |
| By a provider | 120 ms | 80 MiB |
| By a provider that was begun 70 ms before (`prepare` of mvulkan) | 55 ms | 80 MiB |
| Until 2027-01 | 250 ms | 162 MiB |

A program that asks for a card's memory before it has a device waits 48 ms more there.

## What it does not do yet

- Linux on arm64: the package index lacks a part of Vulkan's loader for it, so the provider there says that it has none.
- macOS has Vulkan as a library over Metal (MoltenVK). What it leaves out of Vulkan it says by `VK_KHR_portability_subset`, which
  Mesa's format has no name for: a program is not told, and draws with what is there.
- The provider keeps the rights of its user; which it can give up without a driver failing is not settled.
- A window: a program shows a picture itself, from the memory it mapped.
- In a machine: no memory or fence leaves it for another program of the system, a submission that lies outside of a ring and is
  longer than a message (4 KiB) is refused, and a system whose pages are larger than the guest's cannot place its memory.
- A program of a guest whose ring waits in the driver holds the next command of the device, and so its neighbours in the same
  machine; no other machine and nothing of the system.
