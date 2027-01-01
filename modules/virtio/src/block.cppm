// openhal.virtio.block: a disk as virtio-blk (virtio 1.2 §5.2; openhal §9.15). A request is checked
// against the disk's size and whether it is read-only before the disk hears of it, and its bytes are the
// device's own while the disk has them.
export module openhal.virtio.block;

import std;
import openhal.disk.sectors;
import openhal.machine;
import openhal.virtio;
import openhal.virtio.layout;

export namespace openhal::virtio {

class Block final : public Submitting {
public:
    // A disk of `bytes` bytes (its whole sectors), asked through `move`; the guest reads `name`, at most
    // 20 bytes, as its identity. `apart`: the size a write harms nothing beside it at (openhal's `Traits`), which its file systems keep to.
    Block(std::uint64_t bytes, bool read_only, machine::Move move, std::string_view name = "ohal", std::uint64_t apart = 512);
    // A disk that answers where it is asked.
    template <disk::Disk D>
    Block(D& disk, bool read_only, std::string_view name = "ohal") : Block(disk.size(), read_only, asking(disk), name, apart_of(disk)) {}
    ~Block() override { abandon(); }

    // A disk that answers where it is asked, as a `Move`: for an owner that asks it on a context of its own.
    template <disk::Disk D>
    static machine::Move asking(D& disk) {
        return [&disk](const machine::Transfer& t, machine::Moved moved) {
            using Kind = machine::Transfer::Kind;
            switch (t.kind) {
                case Kind::read:    return moved(disk.read(t.offset, t.data));
                case Kind::write:   return moved(disk.write(t.offset, t.data));
                case Kind::flush:   return moved(disk.flush());
                case Kind::discard: return moved(disk.discard(t.offset, t.length));
            }
        };
    }

private:
    class Sectors;
    template <disk::Disk D>
    static std::uint64_t apart_of(const D& disk) {
        if constexpr (requires { { disk.traits() } -> std::same_as<disk::Traits>; }) return disk.traits().apart;
        else return 512;
    }

    std::shared_ptr<Request> prepare(std::uint32_t queue, const Chain& chain) override;
    // Answers a request the disk is not asked about: its status at the end of its writable part, after `before`
    // bytes of it were filled.
    void answer(std::uint32_t queue, const Chain& chain, std::uint8_t status, std::uint32_t before = 0);

    std::uint64_t sectors_;
    bool          read_only_;
    machine::Move  move_;
    std::string   name_;
};

}  // namespace openhal::virtio

module :private;

namespace openhal::virtio {

namespace {

namespace of = layout::block;
constexpr std::uint64_t kSector = of::kSector;
constexpr std::size_t   kLargest = 16u << 20;    // the bytes one request moves at most
constexpr std::uint32_t kMostZeroes = kLargest / kSector, kMostDiscard = 1u << 22;

std::uint64_t features(bool read_only) {
    namespace does = of::feature;
    return does::segments_most | does::geometry | does::block_size | does::topology | does::flush | (read_only ? does::read_only : does::discard | does::write_zeroes);
}

}  // namespace

// A transfer the disk has, with the bytes of it.
class Block::Sectors final : public Block::Request {
public:
    Sectors(machine::Move move, machine::Transfer::Kind kind, std::uint64_t offset, std::uint64_t length, std::size_t held)
        : data(held), move_(std::move(move)), kind_(kind), offset_(offset), length_(length) {}
    std::size_t bytes() const override { return data.size(); }
    void submit(std::function<void(std::size_t)> done) override {
        const bool moves = kind_ == machine::Transfer::Kind::read || kind_ == machine::Transfer::Kind::write;
        move_({kind_, offset_, length_, moves ? std::span(data) : std::span<std::byte>{}},
              [done = std::move(done)](bool ok) { done(ok); });
    }
    std::uint32_t deliver(const Chain& chain, std::size_t ok) override {
        const std::size_t room = length(chain.writable) - 1;    // the status is the last byte
        std::size_t written = 0;
        if (ok && kind_ == machine::Transfer::Kind::read) written = scatter(chain, 0, std::span(data).first(std::min(room, data.size())));
        const std::array<std::byte, 1> status{static_cast<std::byte>(ok ? of::went::well : of::went::error)};
        scatter(chain, room, status);
        return static_cast<std::uint32_t>(written + 1);
    }

    std::vector<std::byte> data;

private:
    machine::Move           move_;
    machine::Transfer::Kind kind_;
    std::uint64_t          offset_, length_;
};

Block::Block(std::uint64_t bytes, bool read_only, machine::Move move, std::string_view name, std::uint64_t apart)
    : Submitting("block", layout::device::block, 1, features(read_only)), sectors_(bytes / kSector), read_only_(read_only), move_(std::move(move)),
      name_(name.substr(0, of::kIdentity)) {
    of::Config is{};
    is.sectors = sectors_, is.block_size = of::kSector;
    is.segments_most = kQueueSize - 2;    // of a request
    is.cylinders = static_cast<std::uint16_t>(std::min<std::uint64_t>(sectors_ / (16 * 63), 65535)), is.heads = 16, is.track_sectors = 63;
    is.physical_exponent = static_cast<std::uint8_t>(std::countr_zero(std::max<std::uint64_t>(apart / kSector, 1)));
    is.discard_sectors = kMostDiscard, is.discard_ranges = is.discard_alignment = 1;
    is.zeroes_sectors = kMostZeroes, is.zeroes_ranges = 1;
    config_ = bytes_of(is);
}

void Block::answer(std::uint32_t queue, const Chain& chain, std::uint8_t status, std::uint32_t before) {
    const std::size_t room = length(chain.writable);
    if (room == 0) return finish(queue, chain, 0);
    const std::array<std::byte, 1> byte{static_cast<std::byte>(status)};
    scatter(chain, room - 1, byte);
    finish(queue, chain, before + 1);
}

std::shared_ptr<Block::Request> Block::prepare(std::uint32_t queue, const Chain& chain) {
    std::array<std::byte, sizeof(of::Request)> header{};
    const std::size_t readable = length(chain.readable), writable = length(chain.writable);
    if (writable == 0 || gather(chain, 0, header) != header.size()) {
        answer(queue, chain, of::went::error);
        return nullptr;
    }
    const auto [type, reserved, sector] = std::bit_cast<of::Request>(header);
    using Kind = machine::Transfer::Kind;

    // Whether `count` sectors from `from` lie in the disk.
    const auto inside = [this](std::uint64_t from, std::uint64_t count) { return from <= sectors_ && count <= sectors_ - from; };
    const auto transfer = [&](Kind kind, std::uint64_t from, std::uint64_t count, std::size_t held) {
        return std::make_shared<Sectors>(move_, kind, from * kSector, count * kSector, held);
    };
    const auto io_error = [&] {
        answer(queue, chain, of::went::error);
        return nullptr;
    };

    switch (type) {
        case of::type::read: {
            const std::size_t bytes = writable - 1;
            if (bytes % kSector || bytes > kLargest || !inside(sector, bytes / kSector)) return io_error();
            return transfer(Kind::read, sector, bytes / kSector, bytes);
        }
        case of::type::write: {
            const std::size_t bytes = readable - header.size();
            if (read_only_ || bytes % kSector || bytes > kLargest || !inside(sector, bytes / kSector)) return io_error();
            auto request = transfer(Kind::write, sector, bytes / kSector, bytes);
            gather(chain, header.size(), request->data);
            return request;
        }
        case of::type::flush: return transfer(Kind::flush, 0, 0, 0);
        case of::type::identity: {
            std::array<std::byte, of::kIdentity> identity{};
            std::ranges::copy(std::as_bytes(std::span(name_)), identity.begin());
            const auto n = scatter(chain, 0, std::span(identity).first(std::min<std::size_t>(identity.size(), writable - 1)));
            answer(queue, chain, of::went::well, static_cast<std::uint32_t>(n));
            return nullptr;
        }
        case of::type::discard:
        case of::type::write_zeroes: {
            if (read_only_) return io_error();
            std::array<std::byte, sizeof(of::Range)> segment{};
            const bool one = readable == header.size() + segment.size() && gather(chain, header.size(), segment) == segment.size();
            const auto [from, count, flags] = std::bit_cast<of::Range>(segment);
            // Only writing zeroes may ask that the sectors be let go, which this device does not.
            if (!one || flags & ~(type == of::type::write_zeroes ? of::Range::unmap : 0u)) {
                answer(queue, chain, of::went::unsupported);
                return nullptr;
            }
            if (count > (type == of::type::discard ? kMostDiscard : kMostZeroes) || !inside(from, count)) return io_error();
            if (type == of::type::discard) return transfer(Kind::discard, from, count, 0);
            return transfer(Kind::write, from, count, std::size_t{count} * kSector);
        }
        default:
            answer(queue, chain, of::went::unsupported);
            return nullptr;
    }
}

}  // namespace openhal::virtio
