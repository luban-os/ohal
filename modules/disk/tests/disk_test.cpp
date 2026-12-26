// The ways a disk lies in a file: what openhal asks of them, what is left after a loss of power, that they hold the same, that
// others read ours, and what is refused. Each case works in a directory of its own.
import std;
import mcpplibs.mtest;
import mcpplibs.os.env;
import mcpplibs.os.process;
import openhal.conformance;
import openhal.conformance.disk;
import openhal.disk.formats;

using namespace mcpplibs::mtest;
using namespace openhal::disk;

static_assert(Store<Format>);

namespace {

constexpr std::uint64_t kCluster = 65536;

struct Temporary {
    std::filesystem::path path;
    Temporary() {
        std::random_device random;
        path = std::filesystem::canonical(std::filesystem::temp_directory_path()) / std::format("ohal-disk-{:08x}", random());
        std::filesystem::create_directory(path);
    }
    ~Temporary() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    std::shared_ptr<Place> file(std::string_view name) const {
        const auto at = place_at(path / name, true, !std::filesystem::exists(path / name));
        expect(fatal(at.has_value())) << (at ? "" : at.error());
        return *at;
    }
};

template <class T>
T must(Result<T> r) {
    expect(fatal(r.has_value())) << (r ? "" : r.error());
    return *std::move(r);
}

// openhal's harness.
struct Kept {
    using Store = Format;
    const Format&     format;
    const Temporary&  in;
    int               made { 0 };
    const Format& store() const { return format; }
    std::shared_ptr<Place> file() { return std::make_shared<Again>(in.path / std::format("{}-{}", format.name(), made++)); }
    bool derives() const { return format.derives(); }

    // A file opened anew whenever it is held after it was let go, as programs do.
    struct Again final : Place {
        std::filesystem::path path;
        std::shared_ptr<Place> now;
        explicit Again(std::filesystem::path p) : path{std::move(p)}, now{must(place_at(path, true, true))} {}
        std::uint64_t size() override { return now->size(); }
        bool read(std::uint64_t at, MutableBytes into) override { return now->read(at, into); }
        bool write(std::uint64_t at, Bytes from) override { return now->write(at, from); }
        bool flush() override { return now->flush(); }
        bool resize(std::uint64_t n) override { return now->resize(n); }
        bool hold(bool alone) override {
            now = must(place_at(path, true));
            return now->hold(alone);
        }
    };
};
static_assert(openhal::conformance::DiskHarness<Kept>);

// A file in memory, which knows what was made durable and what a machine that stops now might find: all of that, and of the
// writes since, any.
struct Medium final : Place {
    using File = std::vector<std::byte>;
    File                                         durable, now;
    std::vector<std::pair<std::uint64_t, File>>  since;
    std::function<void()>                        after;            // called at the end of each call that changes it
    bool                                         fails { false };  // the next flush, once

    static void apply(File& file, std::uint64_t at, Bytes from) {
        if (file.size() < at + from.size()) file.resize(static_cast<std::size_t>(at) + from.size());
        std::ranges::copy(from, file.begin() + static_cast<std::ptrdiff_t>(at));
    }
    std::uint64_t size() override { return now.size(); }
    bool read(std::uint64_t at, MutableBytes into) override {
        std::ranges::fill(into, std::byte{0});
        if (at < now.size()) std::ranges::copy_n(now.begin() + static_cast<std::ptrdiff_t>(at), static_cast<std::ptrdiff_t>(std::min<std::uint64_t>(into.size(), now.size() - at)), into.begin());
        return true;
    }
    bool write(std::uint64_t at, Bytes from) override {
        apply(now, at, from);
        since.emplace_back(at, File(from.begin(), from.end()));
        if (after) after();
        return true;
    }
    bool flush() override {
        if (std::exchange(fails, false)) return false;
        durable = now;
        since.clear();
        if (after) after();
        return true;
    }
    bool resize(std::uint64_t n) override {
        now.resize(static_cast<std::size_t>(n));
        durable.resize(std::max(durable.size(), now.size()));
        return true;
    }
    bool hold(bool) override { return true; }

    // Files a machine that stopped here might find: every one, or some by chance where there are too many.
    void left(std::mt19937& random, const std::function<void(const File&)>& found) const {
        const bool all   = since.size() <= 4;
        const auto count = all ? std::size_t{1} << since.size() : 16;
        for (std::size_t which = 0; which < count; ++which) {
            const auto mask = all ? which : which == 0 ? 0 : which == 1 ? ~std::size_t{0} : std::size_t{random()} << 32 | random();
            auto file = durable;
            for (std::size_t i = 0; i < since.size(); ++i)
                if (mask >> (i % 64) & 1) apply(file, since[i].first, since[i].second);
            found(file);
        }
    }
};
std::shared_ptr<Medium> medium(Medium::File file) {
    auto m = std::make_shared<Medium>();
    m->now = m->durable = std::move(file);
    return m;
}

std::vector<std::byte> filled(std::size_t size, int with) { return std::vector<std::byte>(size, static_cast<std::byte>(with)); }

// Bytes by chance, some of them zeroes.
std::vector<std::byte> some(std::mt19937& random, std::size_t size) {
    std::vector<std::byte> out(size);
    if (random() % 4 != 0)
        for (std::size_t i = 0; i < size; i += 4) {
            const auto v = random();
            std::memcpy(out.data() + i, &v, std::min<std::size_t>(4, size - i));
        }
    return out;
}

std::vector<std::byte> all_of(Open& disk) {
    std::vector<std::byte> out(static_cast<std::size_t>(disk.size()), std::byte{0x5a});
    expect(disk.read(0, out));
    return out;
}

// Runs `qemu-img`, which is another's reading of the format; skips where there is none.
int qemu_img(std::vector<std::string> args) {
    const auto program = mcpplibs::os::env::find_executable("qemu-img");
    if (!program) skip("no qemu-img here");
    mcpplibs::os::process::spawn_options how;
    how.program = *program, how.args = std::move(args);
    const auto ran = mcpplibs::os::process::run(std::move(how));
    expect(fatal(ran.has_value()));
    if (ran->status.code != 0) std::println("{}{}", ran->out, ran->err);
    return ran->status.code;
}

}  // namespace

UTest Disk__EveryWayHoldsWhatOpenhalAsks{"Disk.EveryWayHoldsWhatOpenhalAsks", tag{"disk"}, clause{"HAL-DISK"}, [] {
    for (const auto* format : formats()) {
        const Temporary temporary;
        Kept            harness{*format, temporary};
        const auto      report = openhal::conformance::check_disk(harness);
        for (const auto& line : report.failed) expect(false) << format->name() << line;
        expect(report.held >= (format->derives() ? 25 : 12)) << report.held;
    }
    expect((format_named("raw") == &raw() && format_named("qcow2") == &qcow2() && !format_named("vhdx")));
}};

UTest Disk__TheWaysHoldTheSame{"Disk.TheWaysHoldTheSame", tag{"disk"}, clause{"HAL-DISK"}, [] {
    // Two disks of each way and what they hold, through writes, discards, new openings and disks derived from them.
    std::mt19937        random{20261226};
    const Temporary     temporary;
    const std::uint64_t size = 700 * 512 * 97;    // no whole clusters
    auto                expected = std::vector<std::byte>(size);
    auto                file = temporary.file("0");
    auto                disk = must(qcow2().make(file, size));
    std::vector<std::shared_ptr<Open>> below{nullptr};
    int                 layers = 0;
    for (int round = 0; round < 1500; ++round) {
        const auto at     = random() % (size / 512) * 512;
        const auto length = std::min<std::uint64_t>((1 + random() % (random() % 8 == 0 ? 600 : 20)) * 512, size - at);
        switch (random() % 12) {
            case 0: {
                expect(disk->discard(at, length));
                // What is given back reads as anything; it is written again so that it is known.
                const auto bytes = some(random, length);
                expect(disk->write(at, bytes));
                std::ranges::copy(bytes, expected.begin() + static_cast<std::ptrdiff_t>(at));
                break;
            }
            case 1: expect(disk->flush()); break;
            case 2: {
                disk.reset(), file.reset();
                file = temporary.file(std::to_string(layers));
                expect(must(qcow2().check(file)).empty());
                disk = must(qcow2().open(file, true, below.back()));
                break;
            }
            case 3:
                if (random() % 12 == 0 && layers < 4) {
                    disk.reset(), file.reset();
                    below.push_back(must(qcow2().open(temporary.file(std::to_string(layers)), false, below.back())));
                    file = temporary.file(std::to_string(++layers));
                    disk = must(qcow2().derive(below.back(), file));
                }
                break;
            default: {
                const auto bytes = some(random, length);
                expect(disk->write(at, bytes));
                std::ranges::copy(bytes, expected.begin() + static_cast<std::ptrdiff_t>(at));
            }
        }
        std::vector<std::byte> found(length);
        expect(disk->read(at, found));
        expect(fatal(std::ranges::equal(found, std::span(expected).subspan(at, length)))) << round;
    }
    expect(layers >= 1);
    expect(all_of(*disk) == expected);
    // Into the other way, and back.
    const auto as_raw = temporary.file("raw"), packed = temporary.file("packed");
    expect(raw().compact(*disk, as_raw).has_value());
    expect(all_of(*must(raw().open(as_raw, false, nullptr))) == expected);
    expect(qcow2().compact(*must(raw().open(as_raw, false, nullptr)), packed).has_value());
    expect(all_of(*must(qcow2().open(packed, false, nullptr))) == expected);
    // It needs none beneath any more.
    expect(qcow2().detach(*disk).has_value());
    disk.reset(), file.reset();
    disk = must(qcow2().open(temporary.file(std::to_string(layers)), false, nullptr));
    expect(all_of(*disk) == expected);
}};

UTest Disk__ALossOfPowerTakesNoMoreThanWasNotFlushed{"Disk.ALossOfPowerTakesNoMoreThanWasNotFlushed", tag{"disk"}, clause{"HAL-DISK-DURABLE"}, [] {
    std::mt19937 random{7};
    constexpr std::uint64_t kSize = 5 * kCluster;
    for (const bool derived : {false, true})
        for (int run = 0; run < 5; ++run) {
            auto                               under = derived ? must(raw().open(medium(some(random, kSize)), false, nullptr)) : nullptr;
            auto                               file  = medium({});
            // What each sector may be found to be: what it was at the last flush, or anything written since.
            std::vector<std::byte>             flushed = derived ? all_of(*under) : std::vector<std::byte>(kSize), now = flushed;
            std::vector<std::vector<std::byte>> since;
            auto disk = derived ? must(qcow2().derive(under, file)) : must(qcow2().make(file, kSize));
            int  ends = 0;
            file->after = [&] {
                if (random() % 3 != 0) return;
                file->left(random, [&](const Medium::File& found) {
                    ++ends;
                    const auto place = medium(found);
                    const auto wrong = must(qcow2().check(place));
                    expect(fatal(wrong.empty())) << (wrong.empty() ? "" : wrong.front());
                    const auto again = must(qcow2().open(place, true, under));
                    const auto bytes = all_of(*again);
                    bool       held  = true;
                    for (std::size_t s = 0; s < kSize && held; s += 512) {
                        const auto is = [&](const std::vector<std::byte>& then) { return std::memcmp(bytes.data() + s, then.data() + s, 512) == 0; };
                        held = is(flushed) || is(now) || std::ranges::any_of(since, is);
                    }
                    expect(fatal(held));
                    // And it is a disk that is written on.
                    expect(again->write(0, filled(512, 9)) && again->flush());
                });
            };
            for (int i = 0; i < 24; ++i) {
                const auto at = random() % (kSize / 512) * 512, length = std::min<std::uint64_t>((1 + random() % 200) * 512, kSize - at);
                const auto bytes = some(random, length);
                since.push_back(now);
                std::ranges::copy(bytes, now.begin() + static_cast<std::ptrdiff_t>(at));
                // A write that is cut short leaves some of its sectors: each is as it was or as it is to be.
                expect(disk->write(at, bytes));
                if (random() % 4 == 0) {
                    since.push_back(now);
                    expect(disk->flush());
                    flushed = now, since.clear();
                }
            }
            expect(ends > 20) << ends;
            file->after = nullptr;
        }
}};

UTest Disk__AFlushThatFailsIsSaidToTheEnd{"Disk.AFlushThatFailsIsSaidToTheEnd", tag{"disk"}, clause{"HAL-DISK-DURABLE"}, [] {
    const auto file = medium({});
    const auto disk = must(qcow2().make(file, 4 * kCluster));
    expect(disk->write(0, filled(512, 1)) && disk->flush());
    expect(disk->write(kCluster, filled(512, 2)));
    file->fails = true;
    expect(!disk->flush());
    expect(!disk->flush());                                         // the next would be answered as good by the system
    expect(!disk->write(2 * kCluster, filled(512, 3)));             // and nothing more is taken in
    expect(all_of(*disk)[0] == std::byte{1});
}};

UTest Disk__OneThatWasWrittenSinceIsAnother{"Disk.OneThatWasWrittenSinceIsAnother", tag{"disk"}, clause{"HAL-DISK"}, [] {
    const Temporary temporary;
    must(qcow2().make(temporary.file("base"), 1 << 20))->write(0, filled(512, 1));
    must(raw().make(temporary.file("image"), 1 << 20))->write(0, filled(512, 1));
    must(qcow2().derive(must(qcow2().open(temporary.file("base"), false, nullptr)), temporary.file("upon")));
    must(qcow2().derive(must(raw().open(temporary.file("image"), false, nullptr)), temporary.file("upon image")));
    // To be opened to be written is no change; to be written is.
    must(qcow2().open(temporary.file("base"), true, nullptr));
    expect(qcow2().open(temporary.file("upon"), true, must(qcow2().open(temporary.file("base"), false, nullptr))).has_value());
    must(qcow2().open(temporary.file("base"), true, nullptr))->write(4096, filled(512, 2));
    must(raw().open(temporary.file("image"), true, nullptr))->write(4096, filled(512, 2));
    expect(!qcow2().open(temporary.file("upon"), true, must(qcow2().open(temporary.file("base"), false, nullptr))));
    expect(!qcow2().open(temporary.file("upon image"), true, must(raw().open(temporary.file("image"), false, nullptr))));
    // One is written by one program at a time.
    const auto writes = must(qcow2().open(temporary.file("base"), true, nullptr));
    expect(!qcow2().open(temporary.file("base"), false, nullptr) && !qcow2().open(temporary.file("base"), true, nullptr));
}};

UTest Disk__WhatIsNoDiskOfOursIsRefused{"Disk.WhatIsNoDiskOfOursIsRefused", tag{"disk"}, clause{"HAL-DISK-UNTRUSTED"}, [] {
    const auto file = medium({});
    {
        const auto disk = must(qcow2().make(file, 64 * kCluster));
        for (int i = 0; i < 8; ++i) expect(disk->write(static_cast<std::uint64_t>(i) * 5 * kCluster, filled(kCluster, i + 1)));
        expect(disk->flush());
    }
    const auto good = file->now;
    const auto with = [&](std::size_t at, std::initializer_list<int> bytes) {
        auto bad = good;
        for (const auto b : bytes) bad[at++] = static_cast<std::byte>(b);
        return medium(std::move(bad));
    };
    // The name of another file, features that are not known, encryption, snapshots, sizes and places that cannot be.
    const std::vector<std::pair<std::size_t, std::initializer_list<int>>> wrong{
        {0, {0}}, {4, {0, 0, 0, 2}}, {8, {0, 0, 0, 0, 0, 0, 1, 0}}, {20, {0, 0, 0, 12}}, {24, {0xff}}, {24, {0, 0, 0, 0, 0, 0, 0, 0}}, {32, {0, 0, 0, 1}}, {36, {0xff, 0xff}},
        {40, {0x7f}}, {46, {1, 7}}, {48, {0x7f}}, {60, {0, 0, 0, 1}}, {79, {4}}, {79, {8}}, {79, {16}}, {78, {1}}, {99, {5}}, {103, {8}}, {103, {107}}};
    for (std::size_t i = 0; i < wrong.size(); ++i) {
        const auto opened = qcow2().open(with(wrong[i].first, wrong[i].second), true, nullptr);
        expect((!opened && !opened.error().empty())) << i;
        expect(!must(qcow2().check(with(wrong[i].first, wrong[i].second))).empty()) << i;
    }
    expect(!qcow2().open(medium(filled(100, 1)), true, nullptr) && !qcow2().open(medium({}), false, nullptr));
    // Tables that name a place outside, or one place twice: such a disk is not read there, and is said to be wrong.
    const std::size_t first = 3 * kCluster, table = [&] {
        std::uint64_t v = 0;
        for (int i = 1; i < 8; ++i) v = v << 8 | std::to_integer<std::uint64_t>(good[first + static_cast<std::size_t>(i)]);
        return static_cast<std::size_t>(v);
    }();
    for (const auto& bytes : {std::vector{0x80, 0x7f, 0, 0, 0, 0, 0, 0}, {0xc0, 0, 0, 0, 0, 1, 0, 0}}) {
        auto bad = good;
        for (std::size_t i = 0; i < 8; ++i) bad[table + i] = static_cast<std::byte>(bytes[i]);
        const auto place = medium(std::move(bad));
        std::vector<std::byte> into(512);
        expect(!must(qcow2().check(place)).empty());
        expect(!must(qcow2().open(place, true, nullptr))->read(0, into));
    }
    auto twice = good;
    std::ranges::copy(std::span(good).subspan(table, 8), twice.begin() + static_cast<std::ptrdiff_t>(table) + 40);
    expect(!must(qcow2().check(medium(twice))).empty());
    // Whatever the bytes of its tables are, nothing outside of the file is reached and there is an answer.
    std::mt19937 random{1};
    for (int round = 0; round < 1000; ++round) {
        auto bad = good;
        for (int n = 1 + static_cast<int>(random() % 6); n > 0; --n) {
            const std::array<std::size_t, 5> places{random() % 200, kCluster + random() % 16, 2 * kCluster + random() % 64, first + random() % 16, table + random() % 512};
            bad[places[random() % places.size()]] = static_cast<std::byte>(random());
        }
        const auto place = medium(std::move(bad));
        static_cast<void>(qcow2().check(place));
        const auto disk = qcow2().open(place, true, nullptr);
        if (!disk || (*disk)->size() > 1 << 24) continue;
        std::vector<std::byte> into(static_cast<std::size_t>((*disk)->size()));
        static_cast<void>((*disk)->read(0, into));
        static_cast<void>((*disk)->write(4096, filled(8192, 7)));
        static_cast<void>((*disk)->flush());
        expect(place->now.size() < 64u << 20);
    }
}};

UTest Disk__OthersReadOurs{"Disk.OthersReadOurs", tag{"disk"}, clause{"HAL-DISK-FORMAT"}, [] {
    std::mt19937    random{99};
    const Temporary temporary;
    const auto      name = [&](std::string_view n) { return (temporary.path / n).string(); };
    std::string     base;
    {
        const auto disk = must(qcow2().make(temporary.file("one"), 200u << 20));
        for (int i = 0; i < 200; ++i) expect(disk->write(random() % 400'000 * 512, some(random, (1 + random() % 200) * 512)));
        expect(disk->discard(10u << 20, 20u << 20));
        expect(raw().compact(*disk, temporary.file("raw")).has_value());
    }
    expect(qemu_img({"check", "-f", "qcow2", name("one")}) == 0);
    expect(qemu_img({"compare", "-f", "qcow2", "-F", "raw", name("one"), name("raw")}) == 0);
    {
        const auto disk = must(qcow2().derive(must(qcow2().open(temporary.file("one"), false, nullptr)), temporary.file("upon")));
        expect(disk->write(5u << 20, filled(100'000 / 512 * 512, 3)));
        expect(raw().compact(*disk, temporary.file("upon raw")).has_value());
    }
    // It says that something lies beneath, and does not read as if nothing did.
    expect(qemu_img({"check", "-f", "qcow2", name("upon")}) != 0);
    expect(qemu_img({"rebase", "-u", "-f", "qcow2", "-b", name("one"), "-F", "qcow2", name("upon")}) == 0);
    expect(qemu_img({"check", "-f", "qcow2", name("upon")}) == 0);
    expect(qemu_img({"compare", "-f", "qcow2", "-F", "raw", name("upon"), name("upon raw")}) == 0);
    // And we read theirs, where it is of our part of the format.
    expect(qemu_img({"convert", "-f", "raw", "-O", "qcow2", name("raw"), name("theirs")}) == 0);
    auto theirs = must(qcow2().open(temporary.file("theirs"), true, nullptr));
    expect(all_of(*theirs) == all_of(*must(raw().open(temporary.file("raw"), false, nullptr))));
    expect(theirs->write(777 * 512, filled(200'000 / 512 * 512, 4)) && theirs->flush());
    theirs.reset();
    expect(qemu_img({"check", "-f", "qcow2", name("theirs")}) == 0);
}};

UTest Disk__SeveralAtOnce{"Disk.SeveralAtOnce", tag{"disk"}, clause{"HAL-DISK"}, [] {
    const Temporary temporary;
    const auto      disk = must(qcow2().make(temporary.file("one"), 64u << 20));
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < 8; ++t)
            threads.emplace_back([&, t] {
                std::mt19937 random{static_cast<unsigned>(t)};
                // Each has every eighth sector, so that they meet in every cluster.
                for (int i = 0; i < 4000; ++i) {
                    const auto sector = (random() % 16'000) * 8 + static_cast<std::uint64_t>(t);
                    expect(disk->write(sector * 512, filled(512, t + 1)));
                    std::vector<std::byte> found(512);
                    expect(disk->read(sector * 512, found) && found == filled(512, t + 1));
                    if (i % 400 == 0) expect(disk->flush());
                }
            });
    }
    expect(disk->flush());
    const auto bytes = all_of(*disk);
    for (std::size_t s = 0; s < bytes.size() / 512; ++s) expect(fatal(bytes[s * 512] == std::byte{0} || bytes[s * 512] == static_cast<std::byte>(s % 8 + 1)));
}};

UTest Disk__NewRoomCostsLittle{"Disk.NewRoomCostsLittle", tag{"disk"}, clause{"HAL-DISK"}, [] {
    // What reaches the file for so many bytes that have no room yet: the bytes, in as many writes, and a few for the tables.
    struct Counted final : Place {
        std::shared_ptr<Place> file;
        std::uint64_t          bytes { 0 }, writes { 0 }, flushes { 0 };
        std::uint64_t size() override { return file->size(); }
        bool read(std::uint64_t at, MutableBytes into) override { return file->read(at, into); }
        bool write(std::uint64_t at, Bytes from) override { return bytes += from.size(), ++writes, file->write(at, from); }
        bool flush() override { return ++flushes, file->flush(); }
        bool resize(std::uint64_t n) override { return file->resize(n); }
        bool hold(bool alone) override { return file->hold(alone); }
    };
    constexpr std::uint64_t kSize = 128u << 20;
    const Temporary         temporary;
    const auto              piece = filled(1u << 20, 5);
    for (const auto* format : formats()) {
        const auto file = std::make_shared<Counted>();
        file->file      = temporary.file(format->name());
        const auto disk = must(format->make(file, kSize));
        const auto began = std::chrono::steady_clock::now();
        for (std::uint64_t at = 0; at < kSize; at += piece.size()) expect(disk->write(at, piece));
        expect(disk->flush());
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - began;
        std::println("{}: {:.0f} MiB/s, {} writes of {} bytes, {} flushes", format->name(), (kSize >> 20) / took.count(), file->writes, file->bytes, file->flushes);
        expect(file->bytes <= kSize + (1u << 20) && file->writes <= kSize / piece.size() + 16 && file->flushes <= 8);
        // Room it has already is written as it is.
        const auto writes = file->writes;
        for (std::uint64_t at = 0; at < kSize; at += piece.size()) expect(disk->write(at, piece));
        expect(file->writes == writes + kSize / piece.size());
    }
}};
