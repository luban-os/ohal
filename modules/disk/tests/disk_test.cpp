// openhal.disk: a file as a disk, and a file under changes: what is read, what is kept and where, and what a
// second opening finds. Each case works in a temporary directory of its own.
import std;
import mcpplibs.mtest;
import openkal.fs;
import openkal.types;
import openhal.device;
import openhal.disk;

using namespace mcpplibs::mtest;
namespace disk = openhal::disk;
using openhal::device::Disk;

static_assert(Disk<disk::Raw> && Disk<disk::Overlay>);

namespace {

constexpr std::size_t kCluster = disk::Overlay::kCluster;

// A directory that goes with the case.
struct Temporary {
    std::filesystem::path path;
    Temporary() {
        std::random_device random;
        path = std::filesystem::canonical(std::filesystem::temp_directory_path()) / std::format("ohal-disk-{:08x}", random());
        std::filesystem::create_directory(path);
    }
    ~Temporary() { std::filesystem::remove_all(path); }
};

// The file `path` as openkal opens it: beneath the longest preopened directory whose name begins it.
kal_file opened(const std::filesystem::path& path) {
    const std::string whole = path.generic_string();
    kal_dir beneath{};
    std::size_t taken = 0;
    for (kal_uintptr i = 0; i < kal_fs_preopen_count(); ++i) {
        kal_dir dir{};
        std::array<char, 4096> name{};
        kal_uintptr length = 0;
        if (kal_fs_preopen(i, &dir, name.data(), name.size(), &length) != kal_ok) continue;
        std::string prefix(name.data(), std::min<std::size_t>(length, name.size()));
        if (!prefix.ends_with('/')) prefix += '/';
        if (prefix.size() > taken && whole.starts_with(prefix)) beneath = dir, taken = prefix.size();
    }
    const std::string rest = whole.substr(taken);
    kal_file file{};
    const bool open = taken && kal_fs_open(beneath, rest.data(), rest.size(), (kal::fs::open::read | kal::fs::open::write | kal::fs::open::create).bits, &file) == kal_ok;
    expect(fatal(open)) << whole;
    return file;
}

// A file of `size` bytes, each the number of its cluster and one.
std::filesystem::path image(const Temporary& temporary, std::size_t size) {
    const auto path = temporary.path / "image";
    std::ofstream out(path, std::ios::binary);
    for (std::size_t i = 0; i < size; ++i) out.put(static_cast<char>(i / kCluster + 1));
    return path;
}

std::vector<std::byte> contents(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    const auto bytes = std::as_bytes(std::span(text));
    return {bytes.begin(), bytes.end()};
}

std::vector<std::byte> filled(std::size_t size, char with) { return std::vector<std::byte>(size, static_cast<std::byte>(with)); }

template <class D>
std::vector<std::byte> read(D& d, std::uint64_t at, std::size_t size) {
    std::vector<std::byte> into(size, std::byte{0x5a});
    expect(d.read(at, into));
    return into;
}

// A second file in memory, which knows what was made durable and what a machine that stops now might find:
// all of that, and of the writes since, any.
struct Medium {
    std::vector<std::byte>                                          durable, now;
    std::vector<std::pair<std::uint64_t, std::vector<std::byte>>>   since;
    std::function<void()>                                           after;    // called at the end of each call that changes it
    bool                                                            fails{false};    // the next flush, once

    static void apply(std::vector<std::byte>& file, std::uint64_t at, std::span<const std::byte> from) {
        if (file.size() < at + from.size()) file.resize(static_cast<std::size_t>(at) + from.size());
        std::ranges::copy(from, file.begin() + static_cast<std::ptrdiff_t>(at));
    }
    static void read(const std::vector<std::byte>& file, std::uint64_t at, std::span<std::byte> into) {
        std::ranges::fill(into, std::byte{0});
        if (at >= file.size()) return;
        std::ranges::copy_n(file.begin() + static_cast<std::ptrdiff_t>(at),
                            static_cast<std::ptrdiff_t>(std::min<std::uint64_t>(into.size(), file.size() - at)), into.begin());
    }

    static disk::Changes changes(std::shared_ptr<Medium> m) {
        return {.size = [m] { return std::uint64_t{m->now.size()}; },
                .read = [m](std::uint64_t at, std::span<std::byte> into) { return read(m->now, at, into), true; },
                .write = [m](std::uint64_t at, std::span<const std::byte> from) {
                    apply(m->now, at, from);
                    m->since.emplace_back(at, std::vector<std::byte>(from.begin(), from.end()));
                    if (m->after) m->after();
                    return true;
                },
                .flush = [m] {
                    if (std::exchange(m->fails, false)) return false;
                    m->durable = m->now;
                    m->since.clear();
                    if (m->after) m->after();
                    return true;
                }};
    }
    // Every file a machine that stopped here might find.
    std::vector<std::vector<std::byte>> left() const {
        std::vector<std::vector<std::byte>> all;
        for (std::size_t which = 0; which < std::size_t{1} << since.size(); ++which) {
            auto file = durable;
            for (std::size_t i = 0; i < since.size(); ++i)
                if (which >> i & 1) apply(file, since[i].first, since[i].second);
            all.push_back(std::move(file));
        }
        return all;
    }
};

// What each byte of a disk may be found to be: what it was at the last flush, or anything written since.
struct Allowed {
    std::vector<std::byte>                        flushed, now;
    std::vector<std::vector<std::byte>>           since;    // the disk after each write not yet flushed

    bool holds(std::span<const std::byte> found) const {
        for (std::size_t i = 0; i < found.size(); ++i)
            if (found[i] != flushed[i] && !std::ranges::any_of(since, [&](const auto& then) { return then[i] == found[i]; })) return false;
        return true;
    }
    void wrote(std::uint64_t at, std::span<const std::byte> from) {
        std::ranges::copy(from, now.begin() + static_cast<std::ptrdiff_t>(at));
        since.push_back(now);
    }
    void kept() { flushed = now, since.clear(); }
};

}  // namespace

UTest Disk__AFileIsADiskAsItIs{"Disk.AFileIsADiskAsItIs", tag{"disk"}, clause{"HAL-DISK"}, [] {
    Temporary temporary;
    const auto path = image(temporary, 2 * kCluster);
    const auto file = opened(path);
    disk::Raw raw(file);
    expect(eq(raw.size(), std::uint64_t{2 * kCluster}));
    expect(raw.write(kCluster - 2, filled(4, 'x')));
    expect(raw.flush());
    expect(read(raw, kCluster - 2, 4) == filled(4, 'x'));
    expect(contents(path)[kCluster + 1] == std::byte{'x'});
    expect(read(raw, 2 * kCluster - 1, 2) == std::vector<std::byte>{std::byte{2}, std::byte{0}});    // nothing beyond the end
    kal::fs::close(file);
}};

UTest Disk__ChangesAreKeptBesideTheFileUnderThem{"Disk.ChangesAreKeptBesideTheFileUnderThem", tag{"disk"}, clause{"HAL-DISK"}, [] {
    Temporary temporary;
    const auto under = image(temporary, 4 * kCluster);
    const auto before = contents(under);
    const auto base = opened(under), changes = opened(temporary.path / "changes");
    {
        auto overlay = disk::Overlay::over(base, changes);
        expect(fatal(overlay.has_value())) << overlay.error_or("");
        auto& d = **overlay;
        expect(eq(d.size(), std::uint64_t{4 * kCluster}));
        expect(read(d, 2 * kCluster, 2) == filled(2, 3));
        expect(d.write(kCluster + 100, filled(10, 'a')));    // part of a cluster
        expect(d.write(3 * kCluster - 5, filled(10, 'b')));    // across two
        expect(d.write(kCluster + 105, filled(2, 'c')));    // a cluster already kept
        expect(!d.write(4 * kCluster - 1, filled(2, 'd')));    // past the end
        expect(read(d, kCluster + 100, 8) == std::vector<std::byte>{std::byte{'a'}, std::byte{'a'}, std::byte{'a'}, std::byte{'a'},
                                                                      std::byte{'a'}, std::byte{'c'}, std::byte{'c'}, std::byte{'a'}});
        expect(read(d, kCluster, 100) == filled(100, 2));    // the rest of the cluster is the file's
        expect(read(d, 3 * kCluster - 5, 10) == filled(10, 'b'));
        expect(d.flush());
    }
    expect(contents(under) == before);    // only read
    auto again = disk::Overlay::over(base, changes);
    expect(fatal(again.has_value())) << again.error_or("");
    expect(read(**again, kCluster + 105, 2) == filled(2, 'c'));
    expect(read(**again, 3 * kCluster, 6) == std::vector<std::byte>{std::byte{'b'}, std::byte{'b'}, std::byte{'b'}, std::byte{'b'},
                                                                      std::byte{'b'}, std::byte{4}});
    expect((**again).write(0, filled(1, 'e')));    // one more cluster beside the three
    expect(read(**again, kCluster + 105, 2) == filled(2, 'c'));
    again->reset();
    expect(eq(std::filesystem::file_size(temporary.path / "changes"), std::uintmax_t{5 * kCluster}));
    kal::fs::close(base);
    kal::fs::close(changes);
}};

UTest Disk__ChangesOfAnotherDiskAreRefused{"Disk.ChangesOfAnotherDiskAreRefused", tag{"disk"}, clause{"HAL-DISK"}, [] {
    Temporary temporary;
    const auto base = opened(image(temporary, 2 * kCluster));
    const auto changes = opened(temporary.path / "changes");
    expect(disk::Overlay::over(base, changes).has_value());
    std::filesystem::resize_file(temporary.path / "image", 3 * kCluster);
    const auto grown = disk::Overlay::over(base, changes);
    expect(fatal(!grown.has_value()));
    expect(grown.error().contains("another size")) << grown.error();
    std::ofstream(temporary.path / "other", std::ios::binary) << "something of the user's";
    const auto other = opened(temporary.path / "other");
    const auto refused = disk::Overlay::over(base, other);
    expect(fatal(!refused.has_value()));
    expect(contents(temporary.path / "other").size() == 23u);    // and left as it was
    kal::fs::close(base);
    kal::fs::close(changes);
    kal::fs::close(other);
}};

UTest Disk__AMachineThatStopsLosesOnlyWhatWasNotFlushed{"Disk.AMachineThatStopsLosesOnlyWhatWasNotFlushed", tag{"disk"},
    clause{"HAL-DISK"}, [] {
    Temporary temporary;
    const auto under = image(temporary, 3 * kCluster);
    const auto base = opened(under);
    const auto medium = std::make_shared<Medium>();
    Allowed allowed{.flushed = contents(under), .now = contents(under)};
    std::size_t stops = 0, bad = 0;
    medium->after = [&] {
        for (const auto& file : medium->left()) {
            const auto found = std::make_shared<Medium>();
            found->now = found->durable = file;
            auto again = disk::Overlay::over(base, Medium::changes(found));
            std::vector<std::byte> all(allowed.now.size());
            ++stops;
            if (!again || !(**again).read(0, all) || !allowed.holds(all)) ++bad;
        }
    };
    auto overlay = disk::Overlay::over(base, Medium::changes(medium));
    expect(fatal(overlay.has_value())) << overlay.error_or("");
    auto& d = **overlay;
    const auto write = [&](std::uint64_t at, std::size_t size, char with) {
        const auto bytes = filled(size, with);
        allowed.wrote(at, bytes);    // before, so that a stop during the write may find it
        expect(d.write(at, bytes));
    };
    const auto flush = [&] {
        expect(d.flush());
        allowed.kept();
        medium->after();
    };
    write(100, 10, 'a');
    write(2 * kCluster, kCluster, 'b');
    flush();
    write(kCluster + 7, 10, 'c');
    write(105, 2, 'd');    // a cluster already kept
    flush();
    write(3 * kCluster - 4, 4, 'e');
    flush();
    expect(gt(stops, std::size_t{20}));
    expect(eq(bad, std::size_t{0})) << "of " << stops << " places to stop";
    medium->after = {};
    overlay->reset();
    kal::fs::close(base);
}};

UTest Disk__AFlushThatFailsIsSaidToTheEnd{"Disk.AFlushThatFailsIsSaidToTheEnd", tag{"disk"}, clause{"HAL-DISK"}, [] {
    Temporary temporary;
    const auto base = opened(image(temporary, 2 * kCluster));
    const auto medium = std::make_shared<Medium>();
    auto overlay = disk::Overlay::over(base, Medium::changes(medium));
    expect(fatal(overlay.has_value())) << overlay.error_or("");
    auto& d = **overlay;
    expect(d.write(0, filled(4, 'a')));
    medium->fails = true;
    expect(!d.flush());
    expect(!d.flush()) << "what could not be made durable may be gone";
    expect(!d.close()) << "the last flush says it too";
    expect(!d.write(0, filled(1, 'b'))) << "nothing is written after close";

    const auto other = std::make_shared<Medium>();
    auto kept = disk::Overlay::over(base, Medium::changes(other));
    expect(fatal(kept.has_value()));
    expect((**kept).write(0, filled(4, 'a')));
    expect((**kept).close());
    expect((**kept).close());
    expect(other->since.empty() && !other->durable.empty());
    kal::fs::close(base);
}};
