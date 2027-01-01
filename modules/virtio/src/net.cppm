// openhal.virtio.net: a network card as virtio-net (virtio 1.2 §5.1; openhal §9.16): one pair of
// queues, a MAC address, an MTU, no offload. A frame is copied out of the guest's memory before anyone is
// given it, and given with no lock held, so that what answers may give the guest a frame at once.
export module openhal.virtio.net;

import std;
import openhal.machine;
import openhal.virtio;
import openhal.virtio.layout;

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

namespace of = layout::net;
constexpr std::uint32_t kReceive = of::kReceives, kTransmit = of::kSends;
constexpr std::size_t   kHeader = sizeof(of::Header), kEthernet = 14, kTag = 4;

}  // namespace

Net::Net(const Address& address, machine::SendFrame send, std::function<void()> room, std::uint16_t mtu)
    : Mmio("network", layout::device::network, 2, of::feature::mtu | of::feature::address | of::feature::status), send_(std::move(send)), room_(std::move(room)), longest_(mtu + kEthernet + kTag) {
    of::Config is{.address = {}, .status = of::Config::up, .queue_pairs = 0, .mtu = mtu};
    std::ranges::copy(address, is.address);
    config_ = bytes_of(is);
}

bool Net::receive(std::span<const std::byte> frame) {
    if (frame.size() > longest_) return true;
    const std::scoped_lock held{guard_};
    const auto chain = take(kReceive);
    if (!chain) {
        waiting_ = true;
        return false;
    }
    of::Header is{};
    is.buffers = 1;    // that the frame takes
    const auto header = bytes_of(is);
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
