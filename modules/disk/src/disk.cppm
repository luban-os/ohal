// openhal.disk: disks a block device is given (openhal 0.6 §9.15). `Raw` is a file as it is; `Overlay` is a
// file that is only read, with what is written kept in a second one, so that many machines start from one
// image.
//
// The second file is its own format: a header naming the size of the disk under it; a table of one entry of
// eight bytes for each cluster of 64 KiB, zero where the cluster is the first file's and otherwise the
// number of the cluster it was kept as; then the clusters kept, in the order they were first written. The
// header is durable before anything else is written, and data before the table that names it, so that a
// machine that stops midway loses no more than was not yet flushed.
export module openhal.disk;

import std;
import openkal.fs;
import openkal.types;
import openhal.device;

export namespace openhal::disk {

// The file `file`, which stays the caller's, read and written where the disk is.
class Raw {
public:
    explicit Raw(kal_file file);
    std::uint64_t size() const { return size_; }
    bool read(std::uint64_t at, device::MutableBytes into);
    bool write(std::uint64_t at, device::Bytes from);
    bool flush();
    // Nothing is let go: a file has no call for that here, and a block device promises nothing by it.
    bool discard(std::uint64_t, std::uint64_t) { return true; }

private:
    kal_file      file_;
    std::uint64_t size_ { 0 };
};

// What an overlay does with the file it keeps changes in.
struct Changes {
    std::function<std::uint64_t()>                                     size;
    std::function<bool(std::uint64_t at, device::MutableBytes into)>   read;    // what lies beyond the end is zero
    std::function<bool(std::uint64_t at, device::Bytes from)>          write;
    std::function<bool()>                                              flush;   // what was written before is durable

    static Changes of(kal_file file);    // the file's own, which stays the caller's
};

class Overlay {
public:
    static constexpr std::uint64_t kCluster = 65536;

    // `base` is only read; `changes`, empty or one this made for a base of the same size, keeps what is
    // written. Both stay the caller's. The error says why the second file cannot be used.
    static std::expected<std::unique_ptr<Overlay>, std::string> over(kal_file base, kal_file changes);
    static std::expected<std::unique_ptr<Overlay>, std::string> over(kal_file base, Changes changes);
    ~Overlay();    // `close`, where the owner did not; what that cannot tell is lost

    std::uint64_t size() const { return base_.size(); }
    bool read(std::uint64_t at, device::MutableBytes into);
    bool write(std::uint64_t at, device::Bytes from);
    // What was written is durable when this is true. Once it was false, what was written before may be
    // lost, and neither a later flush nor `close` says otherwise.
    bool flush();
    bool discard(std::uint64_t, std::uint64_t) { return true; }
    // The last flush, which whoever owns the disk calls to learn whether everything was kept. Nothing is
    // written after it.
    bool close();

private:
    Overlay(kal_file base, Changes changes) : base_(base), changes_(std::move(changes)) {}
    std::uint64_t place(std::uint64_t cluster) const { return data_ + (cluster - 1) * kCluster; }
    bool keep(std::uint64_t cluster, std::uint64_t within, device::Bytes from);
    bool write_table();    // the entries not yet in the file, between two flushes of it

    Raw                        base_;
    Changes                    changes_;
    std::shared_mutex          mutex_;
    bool                       lost_ { false }, closed_ { false };
    std::vector<std::uint64_t> table_;    // for each cluster of the disk, zero or the number it is kept as
    std::uint64_t              kept_ { 0 }, data_ { 0 };
    std::set<std::uint64_t>    unwritten_;    // entries of the table not yet in the file
};

}  // namespace openhal::disk

module :private;

import openkal.stream;

namespace openhal::disk {

namespace {

constexpr std::array<std::byte, 8> kMagic{std::byte{'O'}, std::byte{'H'}, std::byte{'A'}, std::byte{'L'},
                                          std::byte{'D'}, std::byte{'S'}, std::byte{'K'}, std::byte{'1'}};
constexpr std::uint64_t kTable = 4096;    // where the table begins

std::uint64_t size_of(kal_file file) {
    kal_node_info info{};
    info.self_size = sizeof info;
    return kal_fs_file_info(file, kal::fs::field::size, &info) == kal_ok ? info.size : 0;
}

// All of `into` from `at`; what lies beyond the file's end is zero.
bool read_all(kal_file file, std::uint64_t at, device::MutableBytes into) {
    while (!into.empty()) {
        const auto n = kal_fs_read_at(file, into.data(), into.size(), at);
        if (n < 0) return false;
        if (n == 0) break;
        into = into.subspan(static_cast<std::size_t>(n));
        at += static_cast<std::uint64_t>(n);
    }
    std::ranges::fill(into, std::byte{0});
    return true;
}

bool write_all(kal_file file, std::uint64_t at, device::Bytes from) {
    while (!from.empty()) {
        const auto n = kal_fs_write_at(file, from.data(), from.size(), at);
        if (n <= 0) return false;
        from = from.subspan(static_cast<std::size_t>(n));
        at += static_cast<std::uint64_t>(n);
    }
    return true;
}

bool durable(kal_file file) {
    const int r = kal_stream_flush(kal::fs::stream_of(file));
    return r == kal_ok || r == kal_err_not_supported;    // a volume that keeps nothing durable
}

std::uint64_t little(device::Bytes bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = bytes.size(); i > 0; --i) value = value << 8 | std::to_integer<std::uint64_t>(bytes[i - 1]);
    return value;
}

void store(device::MutableBytes into, std::uint64_t value) {
    for (std::size_t i = 0; i < into.size(); ++i) into[i] = static_cast<std::byte>(value >> (8 * i));
}

}  // namespace

Raw::Raw(kal_file file) : file_(file), size_(size_of(file)) {}

bool Raw::read(std::uint64_t at, device::MutableBytes into) { return read_all(file_, at, into); }
bool Raw::write(std::uint64_t at, device::Bytes from) { return write_all(file_, at, from); }
bool Raw::flush() { return durable(file_); }

Changes Changes::of(kal_file file) {
    return {.size = [file] { return size_of(file); },
            .read = [file](std::uint64_t at, device::MutableBytes into) { return read_all(file, at, into); },
            .write = [file](std::uint64_t at, device::Bytes from) { return write_all(file, at, from); },
            .flush = [file] { return durable(file); }};
}

std::expected<std::unique_ptr<Overlay>, std::string> Overlay::over(kal_file base, kal_file changes) {
    return over(base, Changes::of(changes));
}

std::expected<std::unique_ptr<Overlay>, std::string> Overlay::over(kal_file base, Changes changes) {
    std::unique_ptr<Overlay> disk(new Overlay(base, std::move(changes)));
    const Changes& file = disk->changes_;
    disk->closed_ = true;    // nothing to keep until the second file is taken
    const std::uint64_t clusters = (disk->size() + kCluster - 1) / kCluster;
    if (clusters > (1u << 24)) return std::unexpected("a disk under changes is at most 1 TiB");
    disk->data_ = (kTable + 8 * clusters + kCluster - 1) / kCluster * kCluster;
    disk->table_.resize(static_cast<std::size_t>(clusters));

    std::array<std::byte, 24> header{};
    if (file.size() == 0) {
        std::ranges::copy(kMagic, header.begin());
        store(std::span(header).subspan(8, 8), kCluster);
        store(std::span(header).subspan(16, 8), disk->size());
        if (!file.write(0, header) || !file.flush()) return std::unexpected("the file for changes cannot be written");
        disk->closed_ = false;
        return disk;
    }
    if (!file.read(0, header) || !std::ranges::equal(std::span(header).first(8), kMagic) || little(std::span(header).subspan(8, 8)) != kCluster)
        return std::unexpected("the file for changes is not one of openhal.disk's");
    if (little(std::span(header).subspan(16, 8)) != disk->size())
        return std::unexpected("these changes were kept over a disk of another size");
    std::vector<std::byte> entries(8 * static_cast<std::size_t>(clusters));
    if (!file.read(kTable, entries)) return std::unexpected("the file for changes cannot be read");
    for (std::size_t i = 0; i < disk->table_.size(); ++i) {
        disk->table_[i] = little(std::span(entries).subspan(8 * i, 8));
        if (disk->table_[i] > clusters) return std::unexpected("the file for changes is damaged");
        disk->kept_ = std::max(disk->kept_, disk->table_[i]);
    }
    disk->closed_ = false;
    return disk;
}

Overlay::~Overlay() { close(); }

bool Overlay::close() {
    if (closed_) return !lost_;
    const bool kept = flush();
    const std::unique_lock held{mutex_};
    closed_ = true;
    return kept;
}

bool Overlay::read(std::uint64_t at, device::MutableBytes into) {
    const std::shared_lock held{mutex_};
    while (!into.empty()) {
        const std::uint64_t cluster = at / kCluster, within = at % kCluster;
        const auto part = into.first(static_cast<std::size_t>(std::min<std::uint64_t>(into.size(), kCluster - within)));
        const std::uint64_t kept = cluster < table_.size() ? table_[static_cast<std::size_t>(cluster)] : 0;
        if (kept ? !changes_.read(place(kept) + within, part) : !base_.read(at, part)) return false;
        at += part.size();
        into = into.subspan(part.size());
    }
    return true;
}

// Writes into a cluster; one not yet kept is first made whole from the disk under it.
bool Overlay::keep(std::uint64_t cluster, std::uint64_t within, device::Bytes from) {
    auto& entry = table_[static_cast<std::size_t>(cluster)];
    if (entry) return changes_.write(place(entry) + within, from);
    std::vector<std::byte> whole(static_cast<std::size_t>(kCluster));
    if (from.size() < kCluster && !base_.read(cluster * kCluster, whole)) return false;
    std::ranges::copy(from, whole.begin() + static_cast<std::ptrdiff_t>(within));
    if (!changes_.write(place(kept_ + 1), whole)) return false;
    entry = ++kept_;
    unwritten_.insert(cluster);
    return true;
}

bool Overlay::write(std::uint64_t at, device::Bytes from) {
    const std::unique_lock held{mutex_};
    if (closed_ || at > size() || from.size() > size() - at) return false;
    while (!from.empty()) {
        const std::uint64_t cluster = at / kCluster, within = at % kCluster;
        const auto part = from.first(static_cast<std::size_t>(std::min<std::uint64_t>(from.size(), kCluster - within)));
        if (!keep(cluster, within, part)) return false;
        at += part.size();
        from = from.subspan(part.size());
    }
    return true;
}

bool Overlay::write_table() {
    for (const auto cluster : unwritten_) {
        std::array<std::byte, 8> entry{};
        store(entry, table_[static_cast<std::size_t>(cluster)]);
        if (!changes_.write(kTable + 8 * cluster, entry)) return false;
    }
    return unwritten_.empty() || changes_.flush();
}

bool Overlay::flush() {
    const std::unique_lock held{mutex_};
    // A system may forget a write it could not make durable, and report the next flush as good.
    lost_ = lost_ || !changes_.flush() || !write_table();
    if (lost_) return false;
    unwritten_.clear();
    return true;
}

}  // namespace openhal::disk
