// openhal.virtio.net: a network card as virtio-net (virtio 1.2 §5.1; openhal 0.6 §9.16): one pair of
// queues, a MAC address, an MTU, no offload. A frame is copied out of the guest's memory before anyone is
// given it, and given with no lock held, so that what answers may give the guest a frame at once.
export module openhal.virtio.net;

import std;
import openhal.machine;
import openhal.virtio;

export namespace openhal::virtio {

class Net final : public Mmio {
public:
    using Address = std::array<std::uint8_t, 6>;

    // `send` takes each frame the guest sends; `room` is called when a guest that had no room for a frame
    // gives some.
    Net(const Address& address, machine::SendFrame send, std::function<void()> room = {}, std::uint16_t mtu = 1500);

    // Gives the guest a frame; false when it has no room for one now. One longer than it can be is dropped.
    bool receive(std::span<const std::byte> frame);

private:
    void serve(std::uint32_t queue) override;
    void after() override;

    machine::SendFrame                   send_;
    std::function<void()>               room_;
    std::size_t                         longest_;    // of a frame: the MTU, its header and a VLAN tag
    std::vector<std::vector<std::byte>> sent_;       // taken from the guest and not yet given
    bool                                waiting_ { false }, given_room_ { false };    // a frame for room; room for it
};

}  // namespace openhal::virtio

module :private;

namespace openhal::virtio {

namespace {

constexpr std::uint32_t kReceive = 0, kTransmit = 1;
constexpr std::size_t   kHeader = 12, kEthernet = 14, kTag = 4;    // virtio_net_hdr of version 1
// Features: the MTU, the address and the link's status are in the configuration.
constexpr std::uint64_t kMtu = 1ull << 3, kMac = 1ull << 5, kStatus = 1ull << 16;

}  // namespace

Net::Net(const Address& address, machine::SendFrame send, std::function<void()> room, std::uint16_t mtu)
    : Mmio("network", 1, 2, kMtu | kMac | kStatus), send_(std::move(send)), room_(std::move(room)), longest_(mtu + kEthernet + kTag) {
    config_.resize(12);
    std::ranges::transform(address, config_.begin(), [](std::uint8_t b) { return static_cast<std::byte>(b); });
    config_[6] = std::byte{1};    // the link is up
    config_[10] = static_cast<std::byte>(mtu);
    config_[11] = static_cast<std::byte>(mtu >> 8);
}

bool Net::receive(std::span<const std::byte> frame) {
    if (frame.size() > longest_) return true;
    const std::scoped_lock held{guard_};
    const auto chain = take(kReceive);
    if (!chain) {
        waiting_ = true;
        return false;
    }
    std::array<std::byte, kHeader> header{};
    header[10] = std::byte{1};    // the buffers the frame takes
    std::size_t written = 0;
    if (length(chain->writable) >= header.size() + frame.size())
        written = scatter(*chain, 0, header) + scatter(*chain, header.size(), frame);
    finish(kReceive, *chain, static_cast<std::uint32_t>(written));    // a buffer too small takes nothing
    return true;
}

void Net::serve(std::uint32_t queue) {
    if (queue == kReceive) {
        if (waiting_ && offers(queue)) waiting_ = false, given_room_ = true;
        return;
    }
    for (std::uint32_t served = 0; served < kQueueSize && sent_.size() < kQueueSize; ++served) {
        const auto chain = take(queue);
        if (!chain) return;
        const std::size_t whole = length(chain->readable);
        if (whole >= kHeader + kEthernet && whole <= kHeader + longest_) {
            std::vector<std::byte> frame(whole - kHeader);
            gather(*chain, kHeader, frame);
            sent_.push_back(std::move(frame));
        }
        finish(queue, *chain, 0);
    }
}

void Net::after() {
    std::vector<std::vector<std::byte>> sent;
    bool room = false;
    {
        const std::scoped_lock held{guard_};
        sent.swap(sent_);
        room = std::exchange(given_room_, false);
    }
    for (const auto& frame : sent) send_(frame);
    if (room && room_) room_();
}

}  // namespace openhal::virtio
