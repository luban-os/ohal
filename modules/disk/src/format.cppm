// openhal.disk.format: what a way for a disk to lie in a file has to be, and what is done with disks whichever way that is
// (openhal §9.15).
export module openhal.disk.format;

import std;
export import openhal.disk;
export import openhal.disk.place;

export namespace openhal::disk {

// Tells a disk from every other, and from what it was before it was last written.
using Identity = std::array<std::byte, 16>;

// One that is open. From any thread.
class Open {
public:
    virtual ~Open() = default;
    virtual std::uint64_t size() const = 0;
    virtual bool read(std::uint64_t at, MutableBytes into) = 0;
    virtual bool write(std::uint64_t at, Bytes from) = 0;
    virtual bool flush() = 0;
    virtual bool discard(std::uint64_t at, std::uint64_t length) = 0;
    virtual Traits traits() const = 0;
    virtual Result<std::vector<Extent>> extents() const = 0;    // its own, not the one beneath's
    virtual std::shared_ptr<Open> beneath() const { return nullptr; }
    virtual Result<Identity> identity() const = 0;
};
using Opened = Result<std::shared_ptr<Open>>;

// Where a disk lies in a file, what keeps the file writes pieces of so many bytes at the least, whatever it says its sectors are.
inline constexpr std::uint64_t kApart = 4096;

// A way for a disk to lie in a file: openhal's `Store`.
class Format {
public:
    using File = std::shared_ptr<Place>;
    using Disk = Open;
    virtual ~Format() = default;
    virtual std::string_view name() const = 0;
    virtual bool derives() const = 0;
    virtual Opened make(File file, std::uint64_t size) const = 0;
    virtual Opened open(File file, bool writes, std::shared_ptr<Open> beneath) const = 0;
    virtual Opened derive(std::shared_ptr<Open> beneath, File file) const = 0;
    virtual Result<void> detach(Open& disk) const = 0;
    virtual Result<std::vector<std::string>> check(File file) const = 0;
    // What is in use of `disk`, whichever way that lies, and nothing else, in a new one of this way.
    Result<void> compact(Open& disk, File file) const;
};

// The ranges a disk may hold something other than zeroes in, with those of all beneath it.
Result<std::vector<Extent>> held(const Open& disk);
// What `from` holds is written into `into`, which holds zeroes and is no smaller.
Result<void> copy(Open& from, Open& into);

}  // namespace openhal::disk

module :private;

namespace openhal::disk {

namespace {

constexpr std::size_t kPiece = 1u << 20;

bool nothing(Bytes bytes) {
    static const std::vector<std::byte> kZeroes(kPiece);
    return std::memcmp(bytes.data(), kZeroes.data(), bytes.size()) == 0;
}

}  // namespace

Result<std::vector<Extent>> held(const Open& disk) {
    auto all = disk.extents();
    if (!all) return all;
    if (const auto beneath = disk.beneath()) {
        auto below = held(*beneath);
        if (!below) return below;
        all->append_range(*below);
    }
    std::ranges::sort(*all, {}, &Extent::offset);
    std::vector<Extent> out;
    for (const auto& e : *all) {
        const auto end = std::min(e.offset + e.length, disk.size());
        if (e.offset >= end) continue;
        if (!out.empty() && e.offset <= out.back().offset + out.back().length) out.back().length = std::max(out.back().offset + out.back().length, end) - out.back().offset;
        else out.push_back({e.offset, end - e.offset});
    }
    return out;
}

Result<void> copy(Open& from, Open& into) {
    if (into.size() < from.size()) return std::unexpected("the other disk is smaller");
    const auto ranges = held(from);
    if (!ranges) return std::unexpected(ranges.error());
    // Zeroes within a range are left out, in pieces of what the other takes room in.
    const auto unit = std::clamp<std::uint64_t>(into.traits().unit, 4096, kPiece);
    std::vector<std::byte> piece(kPiece);
    for (const auto& [offset, length] : *ranges)
        for (auto at = offset / unit * unit; at < offset + length;) {
            const auto part = std::span(piece).first(static_cast<std::size_t>(std::min<std::uint64_t>(kPiece - at % kPiece, from.size() - at)));
            if (!from.read(at, part)) return std::unexpected(std::format("the disk cannot be read at {}", at));
            for (std::size_t i = 0; i < part.size(); i += unit) {
                const auto one = part.subspan(i, std::min<std::size_t>(unit, part.size() - i));
                if (!nothing(one) && !into.write(at + i, one)) return std::unexpected("the other disk cannot be written");
            }
            at += part.size();
        }
    if (!into.flush()) return std::unexpected("the other disk cannot be made durable");
    return {};
}

Result<void> Format::compact(Open& disk, File file) const {
    auto made = make(std::move(file), disk.size());
    if (!made) return std::unexpected(made.error());
    return copy(disk, **made);
}

}  // namespace openhal::disk
