// openhal.disk.qcow2: a disk that takes the room of what was written to it, and may lie upon another. The file is a strict
// part of qcow2, version 3, with one extension of ours (docs/disk-format.md): other tools read it.
//
// WHAT IS THERE AFTER THE POWER WAS LOST. A cluster is written before the table that names it, and what the table took from
// the disk beneath is durable before that one. So the tables are kept in memory as they change, and a flush writes them in
// their order: data and counts, then the second tables, then the first. What a file holds beyond that is not in use.
export module openhal.disk.qcow2;

import std;
export import openhal.disk.format;

export namespace openhal::disk { const Format& qcow2(); }

module :private;

namespace openhal::disk {

namespace {

constexpr std::uint64_t kCluster = 65536, kEntries = kCluster / 8, kCounts = kCluster / 2;    // of a table; of a block of counts
constexpr std::uint64_t kMostSize = 1ull << 46;                                               // 64 TiB: a first table of 1 MiB
constexpr std::uint64_t kOnce = 1ull << 63, kPacked = 1ull << 62, kZero = 1, kWhere = 0x00ff'ffff'ffff'fe00;
constexpr std::uint32_t kMagic = 0x514649fb, kFormatOfBeneath = 0xe2792aca, kOurs = 0x4f48414c;    // `OHAL`
constexpr std::size_t   kHeader = 104, kTables = 256, kChanged = 64;    // tables kept in memory; those changed before they are written

std::uint64_t big(Bytes bytes) {
    std::uint64_t v = 0;
    for (const auto b : bytes) v = v << 8 | std::to_integer<std::uint64_t>(b);
    return v;
}
void big(MutableBytes into, std::uint64_t v) {
    for (std::size_t i = into.size(); i > 0; --i, v >>= 8) into[i - 1] = static_cast<std::byte>(v);
}

Identity by_chance() {
    std::random_device random;
    std::array<std::uint32_t, 4> v{random(), random(), random(), random()};
    return std::bit_cast<Identity>(v);
}
std::string text_of(const Identity& id) {
    std::string out;
    for (const auto b : id) out += std::format("{:02x}", std::to_integer<int>(b));
    return out;
}
constexpr Identity kNobody{};

struct Header {
    std::uint64_t size { 0 }, first { 0 }, counts { kCluster };    // the disk's; where the first table and that of the counts are
    std::uint32_t entries { 0 }, count_clusters { 1 };
    Identity      itself {}, beneath {};
    bool          raw_beneath { false };

    // Its whole cluster. Other tools are told a name for the disk beneath that no file has: they ask for it, and do not read
    // zeroes where that one is missing.
    std::vector<std::byte> written() const {
        std::vector<std::byte> out(kCluster);
        const auto put = [&](std::size_t at, std::uint64_t v, std::size_t width) { big(std::span(out).subspan(at, width), v); };
        put(0, kMagic, 4), put(4, 3, 4), put(20, std::countr_zero(kCluster), 4), put(24, size, 8), put(36, entries, 4), put(40, first, 8);
        put(48, counts, 8), put(56, count_clusters, 4), put(96, 4, 4), put(100, kHeader, 4);
        std::size_t at = kHeader;
        const auto extension = [&](std::uint32_t type, Bytes data) {
            put(at, type, 4), put(at + 4, data.size(), 4);
            std::ranges::copy(data, out.begin() + static_cast<std::ptrdiff_t>(at + 8));
            at += 8 + (data.size() + 7) / 8 * 8;
        };
        if (beneath != kNobody) extension(kFormatOfBeneath, std::as_bytes(raw_beneath ? std::span<const char>("raw", 3) : std::span<const char>("qcow2", 5)));
        std::array<std::byte, 32> ours;
        std::ranges::copy(itself, ours.begin()), std::ranges::copy(beneath, ours.begin() + 16);
        extension(kOurs, ours);
        extension(0, {});
        if (beneath != kNobody) {
            const auto name = std::format("beneath-{}", text_of(beneath));
            put(8, at, 8), put(16, name.size(), 4);
            std::ranges::copy(std::as_bytes(std::span(name)), out.begin() + static_cast<std::ptrdiff_t>(at));
        }
        return out;
    }

    static Result<Header> read(Place& file) {
        std::vector<std::byte> in(kCluster);
        if (file.size() < kHeader || !file.read(0, in)) return std::unexpected("the file is no qcow2 disk");
        const auto get = [&](std::size_t at, std::size_t width) { return big(std::span(in).subspan(at, width)); };
        const auto no  = [](std::string_view what) { return std::unexpected(std::format("the disk {}, which is not read here", what)); };
        if (get(0, 4) != kMagic) return std::unexpected("the file is no qcow2 disk");
        if (get(4, 4) != 3) return no(std::format("is of version {} of its format", get(4, 4)));
        if (get(20, 4) != 16) return no("has clusters of another size than 64 KiB");
        if (get(32, 4) != 0) return no("is encrypted");
        if (get(60, 4) != 0) return no("holds snapshots of itself");
        if (get(96, 4) != 4) return no("counts in another width");
        constexpr std::array<std::string_view, 5> kFeatures{"was not closed by who wrote it last", "is marked as damaged", "has its data in another file", "is compressed in another way",
                                                            "has clusters in parts"};
        if (const auto needed = get(72, 8)) {
            const auto bit = static_cast<std::size_t>(std::countr_zero(needed));
            return no(bit < kFeatures.size() ? std::string(kFeatures[bit]) : std::format("needs what bit {} stands for", bit));
        }
        Header h{.size = get(24, 8), .first = get(40, 8), .counts = get(48, 8), .entries = static_cast<std::uint32_t>(get(36, 4)), .count_clusters = static_cast<std::uint32_t>(get(56, 4))};
        const auto needs = (h.size + kCluster * kEntries - 1) / (kCluster * kEntries);
        if (h.size == 0 || h.size % 512 != 0 || h.size > kMostSize) return std::unexpected("the disk has no size it can have");
        if (h.entries < needs || h.entries > kMostSize / (kCluster * kEntries)) return std::unexpected("the disk's first table is not as long as the disk is large");
        const auto within = [&](std::uint64_t at, std::uint64_t length) { return at % kCluster == 0 && at != 0 && at <= file.size() && length <= file.size() - at; };
        if (!within(h.first, std::uint64_t{h.entries} * 8) || !within(h.counts, 8) || h.count_clusters == 0 || h.count_clusters > 1024) return std::unexpected("the disk's tables are not within its file");
        const auto length = get(100, 4);
        if (length < kHeader || length > 4096 || length % 8 != 0) return std::unexpected("the disk's header is not as long as one is");
        bool said = false;
        for (std::size_t at = static_cast<std::size_t>(length); at + 8 <= in.size();) {
            const auto type = get(at, 4), size = get(at + 4, 4);
            if (type == 0) break;
            if (size > in.size() - at - 8) return std::unexpected("the disk's header is damaged");
            if (type == kOurs && size >= 32) {
                std::ranges::copy(std::span(in).subspan(at + 8, 16), h.itself.begin());
                std::ranges::copy(std::span(in).subspan(at + 24, 16), h.beneath.begin());
                said = true;
            } else if (type == kFormatOfBeneath) h.raw_beneath = size == 3;
            at += 8 + static_cast<std::size_t>(size + 7) / 8 * 8;
        }
        if (get(8, 8) != 0 && (!said || h.beneath == kNobody)) return std::unexpected("the disk lies upon another, and does not say which in a way that can be trusted");
        return h;
    }
};

// Of the file, in host order, with what of it is not written yet.
struct Table {
    std::vector<std::uint64_t> entries = std::vector<std::uint64_t>(kEntries);
    std::uint64_t              at { 0 };
    std::size_t                from { kEntries }, to { 0 };    // changed
    std::uint64_t              used { 0 };
    void set(std::size_t i, std::uint64_t v) { entries[i] = v, from = std::min(from, i), to = std::max(to, i + 1); }
    bool changed() const { return from < to; }
};
struct Counts {
    std::vector<std::uint16_t> counts = std::vector<std::uint16_t>(kCounts);
    std::uint64_t              at { 0 };
    std::size_t                from { kCounts }, to { 0 };
    void set(std::size_t i, std::uint16_t v) { counts[i] = v, from = std::min(from, i), to = std::max(to, i + 1); }
    bool changed() const { return from < to; }
};

class Qcow2Disk final : public Open {
public:
    Qcow2Disk(std::shared_ptr<Place> file, Header header, bool writes, std::shared_ptr<Open> beneath)
        : file_{std::move(file)}, header_{header}, writes_{writes}, beneath_{std::move(beneath)} {}
    // What was given back since the last flush is counted so now, for whoever opens it next.
    ~Qcow2Disk() override { if (writes_ && flush() && write_counts()) file_->flush(); }

    // The first table and that of the counts; the rest is read when it is needed.
    Result<void> begin() {
        first_.resize(header_.entries);
        blocks_.resize(static_cast<std::size_t>(header_.count_clusters) * kEntries);
        if (!read_table(header_.first, first_) || !read_table(header_.counts, blocks_)) return std::unexpected("the disk's tables cannot be read");
        const auto length = file_->size();
        for (const auto& e : first_)
            if (e != 0 && !in_file(e & kWhere, length)) return std::unexpected("the disk's first table names a place outside of its file");
        for (const auto e : blocks_)
            if (e != 0 && !in_file(e, length)) return std::unexpected("the disk's counts are said to lie outside of its file");
        end_ = known_ = (length + kCluster - 1) / kCluster;
        return {};
    }

    std::uint64_t size() const override { return header_.size; }
    std::shared_ptr<Open> beneath() const override { const std::shared_lock held{mutex_}; return beneath_; }
    Traits traits() const override { return {.read_only = !writes_, .unit = kCluster, .apart = kApart}; }
    Result<Identity> identity() const override { const std::shared_lock held{mutex_}; return header_.itself; }

    bool read(std::uint64_t at, MutableBytes into) override {
        if (!within(at, into.size())) return false;
        while (!into.empty()) {
            const auto done = in_one_piece(at, into.size(), [&](std::uint64_t place, std::size_t length) {
                const auto part = into.first(length);
                if (place > kZero) return file_->read(place, part);
                if (place == 0) return read_beneath(at, part);
                std::ranges::fill(part, std::byte{0});
                return true;
            });
            if (done == 0) return false;
            at += done;
            into = into.subspan(done);
        }
        return true;
    }

    bool write(std::uint64_t at, Bytes from) override {
        if (!writes_ || !within(at, from.size())) return false;
        while (!from.empty()) {
            // Where the disk has room of its own it is written there; the first write since it was opened makes it another.
            bool       new_ones = !renewed_;
            const auto done = in_one_piece(at, std::min<std::size_t>(from.size(), 16u << 20), [&](std::uint64_t place, std::size_t length) {
                new_ones = new_ones || place <= kZero;
                return new_ones || file_->write(place, from.first(length));
            });
            if (done == 0) return false;
            if (new_ones) {
                const std::unique_lock held{mutex_};
                if (lost_ || !renew() || !place_new(at, from.first(done))) return false;
            }
            at += done;
            from = from.subspan(done);
        }
        return true;
    }

    bool flush() override {
        if (!writes_) return true;
        const std::unique_lock held{mutex_};
        // A system may forget a write it could not make durable, and report the next flush as good.
        lost_ = lost_ || !settle();
        return !lost_;
    }

    bool discard(std::uint64_t at, std::uint64_t length) override {
        if (!writes_ || !within(at, length)) return false;
        const std::unique_lock held{mutex_};
        if (lost_ || !renew()) return false;
        const auto end = (at + length) / kCluster;
        for (auto c = (at + kCluster - 1) / kCluster; c < end; ++c) {
            auto* const table = table_for(c, false);
            if (!table) {
                if (failed_) return false;
                if (!beneath_) { c |= kEntries - 1; continue; }    // nothing of this table is held
            }
            auto* const whole = table ? table : table_for(c, true);
            if (!whole) return false;
            const auto entry = whole->entries[c % kEntries], now = beneath_ ? kZero : 0;
            if (entry == now) continue;
            if (entry & kWhere) released_.push_back((entry & kWhere) / kCluster);
            whole->set(c % kEntries, now);
        }
        return true;
    }

    Result<std::vector<Extent>> extents() const override {
        std::vector<Extent> out;
        for (std::uint64_t i = 0; i < first_.size(); ++i) {
            const std::unique_lock held{mutex_};
            const auto* table = table_at(i);
            if (!table && failed_) return std::unexpected("the disk's tables cannot be read");
            if (!table) continue;
            for (std::uint64_t k = 0; k < kEntries; ++k) {
                const auto at = (i * kEntries + k) * kCluster;
                if (table->entries[k] == 0 || at >= size()) continue;
                const auto length = std::min(kCluster, size() - at);
                if (!out.empty() && out.back().offset + out.back().length == at) out.back().length += length;
                else out.push_back({at, length});
            }
        }
        return out;
    }

    // What the disk beneath holds and this one does not is written here; then it lies upon none.
    Result<void> detach() {
        const auto below = beneath();
        if (!below) return {};
        if (!writes_) return std::unexpected("the disk was opened only to be read");
        const auto ranges = held(*below);
        if (!ranges) return std::unexpected(ranges.error());
        std::vector<std::byte> cluster(kCluster);
        for (const auto& [offset, length] : *ranges)
            for (auto at = offset / kCluster * kCluster; at < std::min(offset + length, size()); at += kCluster) {
                bool       own  = false;
                const auto part = std::span(cluster).first(static_cast<std::size_t>(std::min(kCluster, size() - at)));
                if (in_one_piece(at, part.size(), [&](std::uint64_t place, std::size_t) { return own = place != 0, true; }) == 0) return std::unexpected("the disk's tables cannot be read");
                if (own) continue;
                if (!below->read(at, part)) return std::unexpected("the disk beneath cannot be read");
                if (std::ranges::all_of(part, [](auto b) { return b == std::byte{0}; })) continue;
                if (!write(at, part)) return std::unexpected("the disk cannot be written");
            }
        if (!flush()) return std::unexpected("the disk cannot be made durable");
        const std::unique_lock held{mutex_};
        header_.beneath = kNobody;
        if (!file_->write(0, header_.written()) || !file_->flush()) return lost_ = true, std::unexpected("the disk cannot be made durable");
        beneath_ = nullptr;
        return {};
    }

    // What is wrong with it. Room that is counted and not in use is not: a loss of power leaves some.
    std::vector<std::string> wrong() {
        std::vector<std::string>   out;
        std::vector<std::uint16_t> seen(static_cast<std::size_t>(known_));
        const auto uses = [&](std::uint64_t at, std::string_view what) {
            if (at % kCluster != 0 || at / kCluster >= known_) return out.push_back(std::format("{} lies outside of the file", what));
            if (seen[static_cast<std::size_t>(at / kCluster)]++) out.push_back(std::format("{} lies where something else does", what));
        };
        const auto more = [&] { return out.size() < 64; };
        uses(0, "the header");
        for (std::uint64_t i = 0; i < (header_.entries * 8ull + kCluster - 1) / kCluster; ++i) uses(header_.first + i * kCluster, "the first table");
        for (std::uint64_t i = 0; i < header_.count_clusters; ++i) uses(header_.counts + i * kCluster, "the table of counts");
        for (std::size_t i = 0; i < blocks_.size(); ++i)
            if (blocks_[i]) uses(blocks_[i], std::format("the block of counts {}", i));
        std::vector<std::uint64_t> entries(kEntries);
        for (std::size_t i = 0; i < first_.size() && more(); ++i) {
            if (!(first_[i] & kWhere)) continue;
            uses(first_[i] & kWhere, std::format("table {}", i));
            if (!more() || !read_table(first_[i] & kWhere, entries)) continue;
            for (std::size_t k = 0; k < kEntries && more(); ++k) {
                if (entries[k] & kPacked) out.push_back(std::format("cluster {} is compressed", i * kEntries + k));
                else if (entries[k] & kWhere) uses(entries[k] & kWhere, std::format("cluster {}", i * kEntries + k));
            }
        }
        for (std::uint64_t c = 0; c < known_ && more(); ++c)
            if (seen[static_cast<std::size_t>(c)] != 0 && count_of(c) == 0) out.push_back(std::format("place {} is in use and is not counted", c));
        return out;
    }

private:
    bool within(std::uint64_t at, std::uint64_t length) const { return at <= size() && length <= size() - at; }
    static bool in_file(std::uint64_t at, std::uint64_t length) { return at % kCluster == 0 && at != 0 && at < length && kCluster <= length - at; }

    bool read_table(std::uint64_t at, std::span<std::uint64_t> into) const {
        std::vector<std::byte> bytes(into.size() * 8);
        if (!file_->read(at, bytes)) return false;
        for (std::size_t i = 0; i < into.size(); ++i) into[i] = big(std::span(bytes).subspan(i * 8, 8));
        return true;
    }
    template <class T>
    bool write_part(std::uint64_t at, std::span<const T> all, std::size_t from, std::size_t to) {
        std::vector<std::byte> bytes((to - from) * sizeof(T));
        for (std::size_t i = from; i < to; ++i) big(std::span(bytes).subspan((i - from) * sizeof(T), sizeof(T)), all[i]);
        return file_->write(at + from * sizeof(T), bytes);
    }

    bool read_beneath(std::uint64_t at, MutableBytes part) const {
        if (beneath_) return beneath_->read(at, part);
        std::ranges::fill(part, std::byte{0});
        return true;
    }

    // Hands `act` as much from `at` as lies in one piece, and where: a place in the file, `kZero` for zeroes, or 0 for what lies
    // beneath. While it acts no place is given to anything else. How much that was; 0 where it failed.
    std::size_t in_one_piece(std::uint64_t at, std::size_t most, auto act) const {
        const auto i = at / kCluster / kEntries;
        for (;;) {
            {
                const std::shared_lock held{mutex_};
                const auto there = tables_.find(i);
                if (first_[static_cast<std::size_t>(i)] == 0 || there != tables_.end()) {
                    std::uint64_t place  = 0;
                    const auto    length = static_cast<std::size_t>(run_in(there == tables_.end() ? nullptr : &there->second, at, most, place));
                    return act(place, length) ? length : 0;
                }
            }
            const std::unique_lock held{mutex_};
            if (!table_at(i)) return 0;
        }
    }
    std::uint64_t run_in(const Table* table, std::uint64_t at, std::uint64_t length, std::uint64_t& place) const {
        const auto left = std::min(length, kEntries * kCluster - at % (kEntries * kCluster));
        if (!table) return place = 0, left;
        const auto of = [&](std::uint64_t cluster) -> std::uint64_t {
            const auto e = table->entries[cluster % kEntries];
            return e & kZero ? kZero : e & kWhere;
        };
        const auto first = of(at / kCluster);
        place = first > kZero ? first + at % kCluster : first;
        auto taken = kCluster - at % kCluster;
        for (auto next = at / kCluster + 1; taken < left; ++next, taken += kCluster)
            if (of(next) != (first > kZero ? first + (next - at / kCluster) * kCluster : first)) break;
        return std::min(taken, left);
    }

    // The table of a cluster; `make`: also where there is none yet. With the lock, held alone.
    Table* table_for(std::uint64_t cluster, bool make) {
        const auto i = cluster / kEntries;
        if (auto* there = table_at(i)) return there;
        if (failed_ || !make) return nullptr;
        const auto place = claim();
        if (!place) return nullptr;
        auto& table = tables_[i];
        table.at    = *place * kCluster;
        table.from = 0, table.to = kEntries;
        first_[static_cast<std::size_t>(i)] = table.at | kOnce;
        first_from_ = std::min<std::size_t>(first_from_, i), first_to_ = std::max<std::size_t>(first_to_, i + 1);
        return &table;
    }
    Table* table_at(std::uint64_t i) const {
        failed_ = false;
        const auto at = first_[static_cast<std::size_t>(i)] & kWhere;
        if (at == 0) return nullptr;
        if (const auto there = tables_.find(i); there != tables_.end()) return there->second.used = ++uses_, &there->second;
        if (tables_.size() >= kTables) {
            auto oldest = tables_.end();
            for (auto t = tables_.begin(); t != tables_.end(); ++t)
                if (!t->second.changed() && (oldest == tables_.end() || t->second.used < oldest->second.used)) oldest = t;
            if (oldest != tables_.end()) tables_.erase(oldest);
        }
        Table table{.at = at, .used = ++uses_};
        failed_ = !read_table(at, table.entries);
        const auto length = end_ * kCluster;
        // Every place it names is looked at once, here: what lies outside of the file or is packed is no disk of ours.
        for (const auto e : table.entries) failed_ = failed_ || (e & kPacked) || ((e & kWhere) && !in_file(e & kWhere, length));
        return failed_ ? nullptr : &tables_.emplace(i, std::move(table)).first->second;
    }

    Counts* block_of(std::uint64_t cluster) {
        const auto i = static_cast<std::size_t>(cluster / kCounts);
        if (i >= blocks_.size()) return nullptr;    // 16 TiB of file for each cluster of that table
        if (const auto there = counts_.find(i); there != counts_.end()) return &there->second;
        Counts block;
        if (blocks_[i] != 0) {
            std::vector<std::byte> bytes(kCluster);
            if (!file_->read(blocks_[i], bytes)) return nullptr;
            for (std::size_t k = 0; k < kCounts; ++k) block.counts[k] = static_cast<std::uint16_t>(big(std::span(bytes).subspan(k * 2, 2)));
            block.at = blocks_[i];
        }
        return &counts_.emplace(i, std::move(block)).first->second;
    }
    std::uint16_t count_of(std::uint64_t cluster) {
        const auto* block = block_of(cluster);
        return block ? block->counts[static_cast<std::size_t>(cluster % kCounts)] : 0;
    }
    bool count(std::uint64_t cluster, std::uint16_t now) {
        auto* const block = block_of(cluster);
        if (!block) return false;
        if (block->at == 0) {    // a new one has a place of its own, which is counted as well, here or in the next
            const auto place = end_++;
            block->at = place * kCluster;
            block->from = 0, block->to = kCounts;
            blocks_[static_cast<std::size_t>(cluster / kCounts)] = block->at;
            blocks_changed_ = true;
            if (!count(place, 1)) return false;
        }
        block->set(static_cast<std::size_t>(cluster % kCounts), now);
        return true;
    }

    // A place for a cluster: one that was given back, or found not to be in use, or else a new one at the end.
    std::optional<std::uint64_t> claim(bool* fresh = nullptr) {
        while (free_.empty() && scanned_ < known_) {
            const auto* block = blocks_[static_cast<std::size_t>(scanned_ / kCounts)] ? block_of(scanned_) : nullptr;
            const auto  end   = std::min(known_, (scanned_ / kCounts + 1) * kCounts);
            for (; scanned_ < end; ++scanned_)
                if (!block || block->counts[static_cast<std::size_t>(scanned_ % kCounts)] == 0) free_.push_back(scanned_);
            std::ranges::reverse(free_);    // the first in the file is taken first
        }
        if (fresh) *fresh = free_.empty();
        std::uint64_t place = end_;
        if (free_.empty()) ++end_;
        else place = free_.back(), free_.pop_back();
        if (!count(place, 1)) return std::nullopt;
        return place;
    }

    // Before anything of it is written it is another disk: one that lies upon it sees that it is not what it was.
    bool renew() {
        if (renewed_) return true;
        header_.itself = by_chance();
        if (!file_->write(0, header_.written()) || !file_->flush()) return lost_ = true, false;
        renewed_ = true;
        return true;
    }

    // Bytes that have no room of their own in the file, or not all of them.
    bool place_new(std::uint64_t at, Bytes from) {
        std::uint64_t gathered_at = 0;    // full clusters that follow one another here and there are one write
        Bytes         gathered;
        const auto    put = [&] { return gathered.empty() || file_->write(gathered_at, std::exchange(gathered, {})); };
        std::vector<std::byte> whole;
        if (std::ranges::count_if(tables_, [](const auto& t) { return t.second.changed(); }) >= static_cast<std::ptrdiff_t>(kChanged) && !settle()) return lost_ = true, false;
        while (!from.empty()) {
            const auto cluster = at / kCluster, in = at % kCluster;
            const auto part    = from.first(static_cast<std::size_t>(std::min<std::uint64_t>(from.size(), kCluster - in)));
            auto* const table = table_for(cluster, true);
            if (!table) return false;
            const auto entry = table->entries[cluster % kEntries];
            if ((entry & kWhere) && !(entry & kZero)) {
                if (!put() || !file_->write((entry & kWhere) + in, part)) return false;
            } else {
                bool       fresh = false;
                const auto place = claim(&fresh);
                if (!place) return false;
                const auto there   = *place * kCluster;
                const bool nothing = entry & kZero || !beneath_;    // what is there of it so far
                if (part.size() == kCluster) {
                    if (gathered.empty() || gathered_at + gathered.size() != there || gathered.data() + gathered.size() != part.data()) {
                        if (!put()) return false;
                        gathered_at = there, gathered = part;
                    } else gathered = {gathered.data(), gathered.size() + part.size()};
                } else if (fresh && nothing) {
                    if (!put() || !file_->write(there + in, part)) return false;    // beyond the file's end the rest is zero
                } else {
                    whole.assign(kCluster, std::byte{0});
                    const auto begins = cluster * kCluster;
                    if (!nothing && !beneath_->read(begins, std::span(whole).first(static_cast<std::size_t>(std::min(kCluster, size() - begins))))) return false;
                    std::ranges::copy(part, whole.begin() + static_cast<std::ptrdiff_t>(in));
                    if (!put() || !file_->write(there, whole)) return false;
                }
                if (entry & kWhere) released_.push_back((entry & kWhere) / kCluster);
                table->set(cluster % kEntries, there | kOnce);
            }
            at += part.size();
            from = from.subspan(part.size());
        }
        return put();
    }

    // Everything written, in the order that leaves a disk whichever part of it a loss of power takes.
    bool settle() {
        const bool tables = std::ranges::any_of(tables_, [](const auto& t) { return t.second.changed(); });
        if (!tables && first_from_ >= first_to_) return file_->flush() && count_released();
        // The last cluster is whole in the file, as every reader of the format expects.
        if (file_->size() < end_ * kCluster && !file_->resize(end_ * kCluster)) return false;
        if (!write_counts() || !file_->flush()) return false;
        if (blocks_changed_) {
            if (!write_part<std::uint64_t>(header_.counts, blocks_, 0, blocks_.size()) || !file_->flush()) return false;
            blocks_changed_ = false;
        }
        for (auto& [i, t] : tables_)
            if (t.changed()) {
                if (!write_part<std::uint64_t>(t.at, t.entries, t.from, t.to)) return false;
                t.from = kEntries, t.to = 0;
            }
        if (!file_->flush()) return false;
        if (first_from_ < first_to_) {
            if (!write_part<std::uint64_t>(header_.first, first_, first_from_, first_to_) || !file_->flush()) return false;
            first_from_ = first_.size(), first_to_ = 0;
        }
        return count_released();
    }
    bool write_counts() {
        for (auto& [i, b] : counts_)
            if (b.changed()) {
                if (!write_part<std::uint16_t>(b.at, b.counts, b.from, b.to)) return false;
                b.from = kCounts, b.to = 0;
            }
        return true;
    }
    // No table in the file names these any more: their room may be used again.
    bool count_released() {
        for (const auto c : released_) {
            if (!count(c, 0)) return false;
            free_.push_back(c);
        }
        released_.clear();
        return true;
    }

    std::shared_ptr<Place>                  file_;
    Header                                  header_;
    bool                                    writes_;
    std::atomic<bool>                       renewed_ { false };
    std::shared_ptr<Open>                   beneath_;
    mutable std::shared_mutex               mutex_;    // of all below, and of `header_` and `beneath_`
    std::vector<std::uint64_t>              first_, blocks_;    // the tables of tables, and of blocks of counts
    std::size_t                             first_from_ { ~std::size_t{0} }, first_to_ { 0 };
    bool                                    blocks_changed_ { false }, lost_ { false };
    mutable bool                            failed_ { false };
    mutable std::map<std::uint64_t, Table>  tables_;
    mutable std::uint64_t                   uses_ { 0 };
    std::map<std::size_t, Counts>           counts_;
    std::uint64_t                           end_ { 0 }, known_ { 0 }, scanned_ { 0 };    // of the file, in clusters; as it was opened; how far it was looked through
    std::vector<std::uint64_t>              free_, released_;
};

class Qcow2 final : public Format {
public:
    std::string_view name() const override { return "qcow2"; }
    bool derives() const override { return true; }

    Opened make(File file, std::uint64_t size) const override { return made(std::move(file), size, nullptr); }

    Opened open(File file, bool writes, std::shared_ptr<Open> beneath) const override {
        if (!file->hold(writes)) return std::unexpected("another program has the disk open");
        const auto header = Header::read(*file);
        if (!header) return std::unexpected(header.error());
        if (header->beneath != kNobody) {
            if (!beneath) return std::unexpected("the disk lies upon another, which was not given");
            const auto itself = beneath->identity();
            if (!itself) return std::unexpected(itself.error());
            if (*itself != header->beneath) return std::unexpected("the disk lies upon another than the one that was given, or that one was written since");
        } else if (beneath) return std::unexpected("the disk lies upon no other");
        auto disk = std::make_shared<Qcow2Disk>(std::move(file), *header, writes, std::move(beneath));
        if (auto begun = disk->begin(); !begun) return std::unexpected(begun.error());
        return disk;
    }

    Opened derive(std::shared_ptr<Open> beneath, File file) const override {
        const auto size = beneath->size();
        return made(std::move(file), size, std::move(beneath));
    }

    Result<void> detach(Open& disk) const override {
        auto* const ours = dynamic_cast<Qcow2Disk*>(&disk);
        return ours ? ours->detach() : std::unexpected(std::string("the disk is no qcow2 one"));
    }

    Result<std::vector<std::string>> check(File file) const override {
        const auto header = Header::read(*file);
        if (!header) return std::vector{header.error()};
        Qcow2Disk disk{std::move(file), *header, false, nullptr};
        if (auto begun = disk.begin(); !begun) return std::vector{begun.error()};
        return disk.wrong();
    }

private:
    // One that holds nothing: a header, the table of the counts and one block of them, and the first table.
    static Opened made(File file, std::uint64_t size, std::shared_ptr<Open> beneath) {
        if (size == 0 || size % 512 != 0 || size > kMostSize) return std::unexpected("a disk is as large as some sectors of 512 bytes, and at most 64 TiB");
        if (!file->hold(true)) return std::unexpected("another program has the disk open");
        Header header{.size = size, .first = 3 * kCluster, .entries = static_cast<std::uint32_t>((size + kCluster * kEntries - 1) / (kCluster * kEntries)), .itself = by_chance()};
        if (beneath) {
            const auto itself = beneath->identity();
            if (!itself) return std::unexpected(itself.error());
            header.beneath     = *itself;
            header.raw_beneath = beneath->traits().unit == 512;
        }
        const auto used = 3 + (std::uint64_t{header.entries} * 8 + kCluster - 1) / kCluster;
        std::vector<std::byte> table(8), counts(static_cast<std::size_t>(used) * 2);
        big(table, 2 * kCluster);
        for (std::size_t i = 0; i < used; ++i) big(std::span(counts).subspan(i * 2, 2), 1);
        // The header last: before that the file is no disk. One that is empty is not cut: Windows cuts none that another program
        // looks into, as what looks for viruses does with a file that was just made.
        if ((file->size() != 0 && !file->resize(0)) || !file->resize(used * kCluster) || !file->write(kCluster, table) || !file->write(2 * kCluster, counts) || !file->flush()
            || !file->write(0, header.written()) || !file->flush())
            return std::unexpected("the file cannot be written");
        auto disk = std::make_shared<Qcow2Disk>(std::move(file), header, true, std::move(beneath));
        if (auto begun = disk->begin(); !begun) return std::unexpected(begun.error());
        return disk;
    }
};

}  // namespace

const Format& qcow2() {
    static const Qcow2 one;
    return one;
}

}  // namespace openhal::disk
