// openhal.disk.place: where a disk lies. A file of openkal's, as a rule; a test has one that forgets what a loss of power would.
export module openhal.disk.place;

import std;

export namespace openhal::disk {

using Bytes = std::span<const std::byte>;
using MutableBytes = std::span<std::byte>;

// From any thread.
class Place {
public:
    virtual ~Place() = default;
    virtual std::uint64_t size() = 0;
    virtual bool read(std::uint64_t at, MutableBytes into) = 0;    // all of it; what lies beyond the end is zero
    virtual bool write(std::uint64_t at, Bytes from) = 0;
    virtual bool flush() = 0;                                      // what was written before is durable
    virtual bool resize(std::uint64_t size) = 0;
    // Held for as long as this is there, by one that writes or by any number that read; false when another holds it.
    virtual bool hold(bool alone) = 0;
};

// A file open for reading, and writing where that is meant; it is this one's from now on, by openkal's number of it.
std::shared_ptr<Place> place_of(std::uintptr_t file);
// The file at a path; `make`: a new one, which must not be there. The error names it.
std::expected<std::shared_ptr<Place>, std::string> place_at(const std::filesystem::path& path, bool writes, bool make = false);

}  // namespace openhal::disk

module :private;

import openkal.fs;
import openkal.stream;
import openkal.types;

namespace openhal::disk {

namespace {

class File final : public Place {
public:
    explicit File(kal_file file) : file_{file} {}
    ~File() override { kal_close(kal_handle{kal::kind::file, file_.h}); }

    std::uint64_t size() override {
        kal_node_info info{};
        info.self_size = sizeof info;
        return kal_fs_file_info(file_, kal::fs::field::size, &info) == kal_ok ? info.size : 0;
    }
    bool read(std::uint64_t at, MutableBytes into) override {
        while (!into.empty()) {
            const auto n = kal_fs_read_at(file_, into.data(), into.size(), at);
            if (n < 0) return false;
            if (n == 0) break;
            into = into.subspan(static_cast<std::size_t>(n));
            at += static_cast<std::uint64_t>(n);
        }
        std::ranges::fill(into, std::byte{0});
        return true;
    }
    bool write(std::uint64_t at, Bytes from) override {
        while (!from.empty()) {
            const auto n = kal_fs_write_at(file_, from.data(), from.size(), at);
            if (n <= 0) return false;
            from = from.subspan(static_cast<std::size_t>(n));
            at += static_cast<std::uint64_t>(n);
        }
        return true;
    }
    bool flush() override {
        const int r = kal_stream_flush(kal::fs::stream_of(file_));
        return r == kal_ok || r == kal_err_not_supported;    // a volume that keeps nothing durable
    }
    bool resize(std::uint64_t size) override { return kal_fs_truncate(file_, size) == kal_ok; }
    bool hold(bool alone) override {
        const int r = kal::fs::lock_range(file_, 0, 0, alone ? kal::fs::lock::exclusive : kal::fs::lock::shared);
        return r == kal_ok || r == kal_err_not_supported;    // a volume without locks holds nobody off
    }

private:
    kal_file file_;
};

}  // namespace

std::shared_ptr<Place> place_of(std::uintptr_t file) { return std::make_shared<File>(kal_file{file}); }

std::expected<std::shared_ptr<Place>, std::string> place_at(const std::filesystem::path& path, bool writes, bool make) {
    const auto whole = std::filesystem::absolute(path).string();
    const auto at    = kal::fs::locate(whole.data(), whole.size());
    auto       how   = writes ? kal::fs::open::read | kal::fs::open::write : kal::fs::open::read;
    if (make) how = how | kal::fs::open::write | kal::fs::open::create | kal::fs::open::exclusive;
    kal_file  file{};
    const int r = at.base.h == 0 ? kal_err_not_found : kal_fs_open(at.base, whole.data() + at.rest, whole.size() - at.rest, how.bits, &file);
    if (r == kal_err_exists) return std::unexpected(std::format("{} is there already", path.string()));
    if (r == kal_err_not_found) return std::unexpected(std::format("{} is not there", path.string()));
    if (r != kal_ok) return std::unexpected(std::format("{} cannot be {}", path.string(), writes || make ? "written" : "read"));
    return place_of(file.h);
}

}  // namespace openhal::disk
