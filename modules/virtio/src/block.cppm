// openhal.virtio.block: a disk as virtio-blk (virtio 1.2 §5.2; openhal 0.6 §9.15). A request is checked
// against the disk's size and whether it is read-only before the disk hears of it, and its bytes are the
// device's own while the disk has them.
export module openhal.virtio.block;

import std;
import openhal.disk;
import openhal.machine;
import openhal.virtio;

export namespace openhal::virtio {

class Block final : public Submitting {
public:
    // A disk of `bytes` bytes (its whole sectors), asked through `move`; the guest reads `name`, at most
    // 20 bytes, as its identity.
    Block(std::uint64_t bytes, bool read_only, machine::Move move, std::string_view name = "ohal");
    // A disk that answers where it is asked.
    template <disk::Disk D>
    Block(D& disk, bool read_only, std::string_view name = "ohal") : Block(disk.size(), read_only, asking(disk), name) {}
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

constexpr std::uint64_t kSector = 512;
// Requests: their types and the status each ends with.
constexpr std::uint32_t kIn = 0, kOut = 1, kFlush = 4, kGetId = 8, kDiscard = 11, kWriteZeroes = 13;
constexpr std::uint8_t  kOk = 0, kIoError = 1, kUnsupported = 2;
// Features: segments at most, geometry, read-only, block size, flush, discard, write zeroes.
constexpr std::uint64_t kSegMax = 1ull << 2, kGeometry = 1ull << 4, kReadOnly = 1ull << 5, kBlockSize = 1ull << 6,
                        kFlushes = 1ull << 9, kDiscards = 1ull << 13, kZeroes = 1ull << 14;
constexpr std::size_t   kLargest = 16u << 20;    // the bytes one request moves at most
constexpr std::uint32_t kMostZeroes = kLargest / kSector, kMostDiscard = 1u << 22;

std::uint64_t little(std::span<const std::byte> bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = bytes.size(); i > 0; --i) value = value << 8 | std::to_integer<std::uint64_t>(bytes[i - 1]);
    return value;
}

void store(std::span<std::byte> into, std::uint64_t value) {
    for (std::size_t i = 0; i < into.size(); ++i) into[i] = static_cast<std::byte>(value >> (8 * i));
}

std::uint64_t features(bool read_only) {
    return kSegMax | kGeometry | kBlockSize | kFlushes | (read_only ? kReadOnly : kDiscards | kZeroes);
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
        const std::array<std::byte, 1> status{static_cast<std::byte>(ok ? kOk : kIoError)};
        scatter(chain, room, status);
        return static_cast<std::uint32_t>(written + 1);
    }

    std::vector<std::byte> data;

private:
    machine::Move           move_;
    machine::Transfer::Kind kind_;
    std::uint64_t          offset_, length_;
};

Block::Block(std::uint64_t bytes, bool read_only, machine::Move move, std::string_view name)
    : Submitting("block", 2, 1, features(read_only)), sectors_(bytes / kSector), read_only_(read_only), move_(std::move(move)),
      name_(name.substr(0, 20)) {
    config_.resize(60);
    const auto put_at = [this](std::size_t at, std::size_t size, std::uint64_t value) { store(std::span(config_).subspan(at, size), value); };
    put_at(0, 8, sectors_);
    put_at(12, 4, kQueueSize - 2);    // the segments of a request
    put_at(16, 2, std::min<std::uint64_t>(sectors_ / (16 * 63), 65535));    // cylinders, heads, sectors
    put_at(18, 1, 16);
    put_at(19, 1, 63);
    put_at(20, 4, kSector);
    put_at(36, 4, kMostDiscard);
    put_at(40, 4, 1);    // segments of a discard
    put_at(44, 4, 1);    // a discard's alignment, in sectors
    put_at(48, 4, kMostZeroes);
    put_at(52, 4, 1);
}

void Block::answer(std::uint32_t queue, const Chain& chain, std::uint8_t status, std::uint32_t before) {
    const std::size_t room = length(chain.writable);
    if (room == 0) return finish(queue, chain, 0);
    const std::array<std::byte, 1> byte{static_cast<std::byte>(status)};
    scatter(chain, room - 1, byte);
    finish(queue, chain, before + 1);
}

std::shared_ptr<Block::Request> Block::prepare(std::uint32_t queue, const Chain& chain) {
    std::array<std::byte, 16> header{};
    const std::size_t readable = length(chain.readable), writable = length(chain.writable);
    if (writable == 0 || gather(chain, 0, header) != header.size()) {
        answer(queue, chain, kIoError);
        return nullptr;
    }
    const auto type = static_cast<std::uint32_t>(little(std::span(header).first(4)));
    const std::uint64_t sector = little(std::span(header).subspan(8, 8));
    using Kind = machine::Transfer::Kind;

    // Whether `count` sectors from `from` lie in the disk.
    const auto inside = [this](std::uint64_t from, std::uint64_t count) { return from <= sectors_ && count <= sectors_ - from; };
    const auto transfer = [&](Kind kind, std::uint64_t from, std::uint64_t count, std::size_t held) {
        return std::make_shared<Sectors>(move_, kind, from * kSector, count * kSector, held);
    };
    const auto io_error = [&] {
        answer(queue, chain, kIoError);
        return nullptr;
    };

    switch (type) {
        case kIn: {
            const std::size_t bytes = writable - 1;
            if (bytes % kSector || bytes > kLargest || !inside(sector, bytes / kSector)) return io_error();
            return transfer(Kind::read, sector, bytes / kSector, bytes);
        }
        case kOut: {
            const std::size_t bytes = readable - header.size();
            if (read_only_ || bytes % kSector || bytes > kLargest || !inside(sector, bytes / kSector)) return io_error();
            auto request = transfer(Kind::write, sector, bytes / kSector, bytes);
            gather(chain, header.size(), request->data);
            return request;
        }
        case kFlush: return transfer(Kind::flush, 0, 0, 0);
        case kGetId: {
            std::array<std::byte, 20> identity{};
            std::ranges::copy(std::as_bytes(std::span(name_)), identity.begin());
            const auto n = scatter(chain, 0, std::span(identity).first(std::min<std::size_t>(identity.size(), writable - 1)));
            answer(queue, chain, kOk, static_cast<std::uint32_t>(n));
            return nullptr;
        }
        case kDiscard:
        case kWriteZeroes: {
            if (read_only_) return io_error();
            std::array<std::byte, 16> segment{};
            const bool one = readable == header.size() + segment.size() && gather(chain, header.size(), segment) == segment.size();
            const std::uint64_t from = little(std::span(segment).first(8)), count = little(std::span(segment).subspan(8, 4));
            const std::uint64_t flags = little(std::span(segment).subspan(12, 4));
            // Only writing zeroes may ask that the sectors be let go (flag 1), which this device does not.
            if (!one || flags & ~std::uint64_t{type == kWriteZeroes}) {
                answer(queue, chain, kUnsupported);
                return nullptr;
            }
            if (count > (type == kDiscard ? kMostDiscard : kMostZeroes) || !inside(from, count)) return io_error();
            if (type == kDiscard) return transfer(Kind::discard, from, count, 0);
            return transfer(Kind::write, from, count, static_cast<std::size_t>(count * kSector));
        }
        default:
            answer(queue, chain, kUnsupported);
            return nullptr;
    }
}

}  // namespace openhal::virtio
