# openhal.net.user

A network for the guest of a virtual machine that needs no right on the host. It answers the guest's frames itself and
opens ordinary connections, each of which its owner is asked about first.

```cpp
import openhal.net.user;

namespace user = openhal::net::user;
user::Network network{{.may = [](std::string_view host, std::string_view, std::uint16_t port) {
                           return host == "example.org" && port == 443;
                       }},
                      [&](auto frame) { return card.receive(frame); }};    // card: openhal::virtio::Net
network.from_guest(frame);
```

| Module | What it holds |
|---|---|
| `openhal.net.user` | the network: ARP, ICMP echo of the gateway, DHCP, DNS, UDP and TCP; `May`, `Connect` and `SendDatagram`, by which the owner decides |
| `openhal.net.packet` | the frames, read from bytes nobody trusts and made |
| `src/native/` | the resolver of the system, one unit for POSIX and one for Windows |

- Without `may` and without `connect` nothing is reached.
- IPv4 only, and nobody comes to the guest but whom the owner brings (`open`, `datagram`).

`mcpp test -p net` runs a guest's side against it, with random input among the cases. More:
[a guest's network](../../docs/net.md).
