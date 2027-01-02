# The network of a guest: `openhal.net.user`

The guest's frames are answered in the process that holds the network, which needs no right on the host: ARP,
IPv4, ICMP echo of the gateway, DHCP, DNS, UDP, and TCP, whose bytes go on ordinary connections of openkal's.
The guest is 10.0.2.15, its gateway 10.0.2.2, its name server 10.0.2.3. `from_guest` takes a frame, the
function given to the constructor takes the frames for the guest, and `room` says that the guest has room again
(as `openhal.virtio.net` does).

## What the owner is asked

`Options::may(host, address, port)` decides everything that leaves. It is asked:

| When | `host` | `address` | `port` |
|---|---|---|---|
| the guest looks up a name | the name | empty | 0 |
| the guest opens a connection or sends the first datagram of a flow | a name the address was resolved from, for each such name until one is allowed; the address where there is none | the address the host system is given, in text | the port |

- A name is letters, digits, `-`, `_` and `.`, in lower case, at most 253 bytes. What is not one is answered as
  a name that does not exist, and nobody is asked.
- A name the owner gives (`Options::names`) is answered without asking for the look-up.
- The host's own loopback is reached only with `Options::loopback`, as the gateway's address. The owner is
  then asked with the address 127.0.0.1, whatever name led there.
- A name may resolve to this computer's own addresses or to a private network's. An owner that rules by name
  and does not mean these reads `address` too.
- Nothing is asked, and nothing reached, for the guest's own network, 0.0.0.0/8, 127.0.0.0/8 and multicast.

## An owner that connects

`Options::connect(host, port)`, where given, opens every connection itself and gives it, or says that it does
not. It may wait and is called on the threads that connect. It alone decides:

- `may` is not asked for connections, and no resolver is asked: each name the guest looks up is given an
  address of its own out of 198.18.0.0/15, the same for as long as the network is, so that a connection to that
  address is a connection to that name and to nothing else. A name the owner gives (`Options::names`) keeps its
  address.
- A connection to any other address is asked for with that address as text; the gateway's, with
  `Options::loopback`, as 127.0.0.1.
- Datagrams other than those to the name server are refused, or, with `Options::datagram(from_port, address,
  port, payload)`, are the owner's too: also those to all, 255.255.255.255 and 10.0.2.255.

## Who comes to the guest

Nothing listens on the host for a guest. Its owner brings it what is to come:

| Function | What the guest sees |
|---|---|
| `open(from, port, connection, took)` | a connection from the address `from` to its `port`. The guest is asked as a host asks, at most five times a second apart; `took` says whether it took the connection, which is closed where it did not |
| `datagram(from, from_port, port, payload)` | a datagram from that address and port |

`from` is any address: a guest's own network need not hold it, and its answer goes to the gateway, which is this
network. Guests are thereby on one network with each other where their owner opens to one what another's
`connect` asks for, and gives each the datagrams another sends to all; no frame of one is ever seen by another.

## What a guest loses

A card takes every frame the guest has room for. The guest may still drop one, as where it has no memory for it, and tells nobody. What
of a connection it does not acknowledge within a second is sent again, then after twice as long each time and every 30 seconds at the
rarest. What was lost together follows at each acknowledgement, without a wait of its own. Where the guest has closed its window, it is
asked in the same way how much room it has. No connection ends by this: a machine that is held still answers when it goes on. What is
acknowledged costs nothing while it is quiet.

## Bounds

256 connections, of which 64 being opened, and as many waiting for the guest to take them; 65535 bytes held for the host on each, and as many
that the guest has not acknowledged; 64 flows of datagrams, the one used longest ago giving its place; 16 names looked up at a time; 4096 names given an address, and as many
addresses remembered for their names; 1024 frames waiting from the guest and 1024 for it; a frame from the
guest as long as the MTU and 18 bytes. What is past a bound is refused or dropped, as a network does.
