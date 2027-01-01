// openhal.disk.raw: the file is the disk.
export module openhal.disk.raw;

import std;
export import openhal.disk.format;

export namespace openhal::disk { const Format& raw(); }

module :private;

namespace openhal::disk {

namespace {

class RawDisk final : public Open {
public:
    RawDisk(std::shared_ptr<Place> file, bool writes) : file_{std::move(file)}, size_{file_->size()}, writes_{writes} {}

    std::uint64_t size() const override { return size_; }
    bool read(std::uint64_t at, MutableBytes into) override { return within(at, into.size()) && file_->read(at, into); }
    bool write(std::uint64_t at, Bytes from) override { return writes_ && within(at, from.size()) && file_->write(at, from); }
    bool flush() override { return !writes_ || file_->flush(); }
    // Nothing is let go: a file has no call for that here, and a block device promises nothing by it.
    bool discard(std::uint64_t at, std::uint64_t length) override { return within(at, length); }
    Traits traits() const override { return {.read_only = !writes_, .apart = kApart}; }
    Result<std::vector<Extent>> extents() const override { return std::vector<Extent>{{0, size_}}; }

    // A file says nothing of itself: its size, its beginning, where partitions and file systems have their own names and the
    // time they were last written, and one place in each of sixty-four parts.
    Result<Identity> identity() const override {
        std::array<std::uint64_t, 2> sum{0xcbf29ce484222325, 0x84222325cbf29ce4};
        const auto add = [&](Bytes bytes) {
            for (const auto b : bytes) {
                sum[0] = (sum[0] ^ std::to_integer<std::uint64_t>(b)) * 0x100000001b3;
                sum[1] = (sum[1] ^ std::to_integer<std::uint64_t>(b)) * 0x10000000233;
            }
        };
        const auto size = size_;
        add(std::as_bytes(std::span(&size, 1)));
        std::vector<std::byte> piece(1u << 20);
        for (std::uint64_t part = 0; part < 65; ++part) {
            const auto at    = part == 0 ? 0 : size_ / 64 * (part - 1) / 512 * 512;
            const auto bytes = std::span(piece).first(static_cast<std::size_t>(std::min<std::uint64_t>(part == 0 ? piece.size() : 4096, size_ - at)));
            if (!file_->read(at, bytes)) return std::unexpected("the disk cannot be read");
            add(bytes);
        }
        return std::bit_cast<Identity>(sum);
    }

private:
    bool within(std::uint64_t at, std::uint64_t length) const { return at <= size_ && length <= size_ - at; }

    std::shared_ptr<Place> file_;
    std::uint64_t          size_;
    bool                   writes_;
};

class Raw final : public Format {
public:
    std::string_view name() const override { return "raw"; }
    bool derives() const override { return false; }
    Opened make(File file, std::uint64_t size) const override {
        if (size == 0 || size % 512 != 0) return std::unexpected("a disk is as large as some sectors of 512 bytes");
        if (!file->hold(true)) return std::unexpected("another program has the disk open");
        if (!file->resize(0) || !file->resize(size)) return std::unexpected("the file cannot be as large as the disk");
        return std::make_shared<RawDisk>(std::move(file), true);
    }
    Opened open(File file, bool writes, std::shared_ptr<Open> beneath) const override {
        if (beneath) return std::unexpected("a raw disk lies upon no other");
        if (file->size() == 0 || file->size() % 512 != 0) return std::unexpected("the file is not as large as some sectors of 512 bytes");
        if (!file->hold(writes)) return std::unexpected("another program has the disk open");
        return std::make_shared<RawDisk>(std::move(file), writes);
    }
    Opened derive(std::shared_ptr<Open>, File) const override { return std::unexpected("a raw disk lies upon no other: derive one that is qcow2"); }
    Result<void> detach(Open&) const override { return {}; }
    Result<std::vector<std::string>> check(File file) const override {
        std::vector<std::string> wrong;
        if (file->size() == 0 || file->size() % 512 != 0) wrong.emplace_back("the file is not as large as some sectors of 512 bytes");
        return wrong;
    }
};

}  // namespace

const Format& raw() {
    static const Raw one;
    return one;
}

}  // namespace openhal::disk
