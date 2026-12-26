# A disk in a file

`openhal.disk` puts a machine's disk in a file in one of two ways: `raw`, in which the file is the disk, and `qcow2`, in which it
takes the room of what was written and may lie upon another. This page states the second: which part of qcow2 it is, what is
added to it, and what holds after the power was lost.

## Why a part of qcow2

A format of one's own is read by nobody else, and one that takes all of qcow2 takes what no machine here needs: snapshots within
the file, compression, encryption, data elsewhere. The part that is taken is what each tool for virtual machines reads and
writes. Every disk made here is a valid qcow2 disk of version 3, and a disk of another tool is read where it keeps to this part.

| Of qcow2's header | Here |
|---|---|
| version | 3 |
| clusters | 64 KiB |
| counts of use | 16 bits |
| tables | the first of up to 8192 entries, the second of 8192 |
| features one must know | none |
| encryption, snapshots, compressed clusters, data in another file | refused, by name |
| size | whole sectors of 512 bytes, up to 64 TiB |

## What is added

One header extension, of the type `0x4f48414c` (`OHAL`) and 32 bytes long. A tool that does not know it passes over it, as qcow2 says.

| Bytes | What |
|---|---|
| 0 to 15 | the disk's identity: chosen by chance when it is made, and again at the first write after each opening |
| 16 to 31 | the identity of the disk beneath, or zeroes |

**The disk beneath is known by its identity and by no path.** Whoever opens a disk gives it the one beneath, and it is refused where it
is another, or was written since. The name qcow2 has for that disk is `beneath-<identity>`, which no file has: another tool
then asks for it, where it would otherwise read zeroes. `qemu-img rebase -u -b <path> -F <format>` names it for such a tool.

A disk without the extension is opened where it lies upon no other. It has no identity until it is written here.

## What is there after the power was lost

A cluster is written before the table that names it. The tables that change are kept in memory, and a flush writes them in this
order, each step durable before the next:

1. the data, the counts of what came into use, and what was taken from the disk beneath;
2. the second tables;
3. the first table.

Clusters that are no longer used are counted free afterwards, and are given again after a flush only. A loss of power therefore
takes what was not flushed and nothing else; it may leave clusters counted as used that no table names, which `check` tells of and
the next writer takes back.

## What is not believed

A disk may come from anybody. Every place a table names is checked against the file's length and the size of a cluster, a table that
names itself or the header is refused, and what is allocated is bounded by the file and not by what its header says. `check`
reads all of it and lists what does not hold.

## What checks it

| What | By |
|---|---|
| openhal §9.15, for every way there is | `Disk.EveryWayHoldsWhatOpenhalAsks` |
| the same as a disk in memory after 1500 random operations | `Disk.TheWaysHoldTheSame` |
| the power lost at every write | `Disk.ALossOfPowerTakesNoMoreThanWasNotFlushed` |
| headers and tables that lie | `Disk.WhatIsNoDiskOfOursIsRefused` |
| `qemu-img` reads ours, and we what it makes | `Disk.OthersReadOurs`, where it is there |
