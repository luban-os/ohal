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
