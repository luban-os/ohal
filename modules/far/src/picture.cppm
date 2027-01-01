// openhal.far.picture: what of a picture is other than in the one before, so that no more goes over a stream (openhal §6.13, §6.14). A program says
// where it drew; what is found here is where that made a difference, and what only moved.
export module openhal.far.picture;

import std;
export import openhal.display;

export namespace openhal::far {

using display::Rect;

// A picture that is kept: one of its size, or nothing yet.
struct Picture {
    std::uint32_t              width { 0 }, height { 0 };
    std::vector<std::uint32_t> pixels;
    void sized(std::uint32_t w, std::uint32_t h) { width = w, height = h, pixels.assign(std::size_t{w} * h, 0); }
    std::span<std::uint32_t> row(std::int32_t x, std::int32_t y, std::int32_t n) { return std::span(pixels).subspan(std::size_t{width} * static_cast<std::uint32_t>(y) + static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(n)); }
};

// What lay in `from` lies at `x`, `y` now.
struct Shift {
    Rect         from;
    std::int32_t x { 0 }, y { 0 };
};
void shift(Picture& picture, const Shift& by);

struct Other {
    std::vector<Shift> shifts;     // one after another, before what changed
    std::vector<Rect>  changed;    // none: the two are the same
};

// So many pixels of the new picture, from there on; false where they cannot be read.
using Rows = std::function<bool(std::int32_t x, std::int32_t y, std::span<std::uint32_t> into)>;

// Compares within `said`, each of which lies within the picture, and makes `kept` what the new one is there. Nothing where that cannot be read.
class Compares {
public:
    std::optional<Other> other(Picture& kept, std::span<const Rect> said, const Rows& now);

private:
    std::vector<Rect> differs(Picture& kept, std::span<const Rect> in);
    std::vector<Shift> moved(Picture& kept, const Rect& in);
    Picture now_;
};

// The pixels of these, one after another, as a stream has them; and back.
std::vector<std::byte> pixels_of(Picture& picture, std::span<const Rect> in);
void take_pixels(Picture& picture, std::span<const Rect> in, std::span<const std::byte> pixels);

}  // namespace openhal::far

module :private;

namespace openhal::far {
namespace {

constexpr std::int32_t kWide = 64, kHigh = 16;            // of a tile
constexpr std::size_t  kMostRects = 160;
constexpr std::int32_t kLeastMoved = 48;                  // rows, below which nothing is looked for that moved

std::int64_t area(const Rect& r) { return std::int64_t{r.width} * r.height; }

std::uint64_t mixed(std::span<const std::uint32_t> row) {
    std::uint64_t h = 0x9e3779b97f4a7c15;
    std::size_t   i = 0;
    for (; i + 2 <= row.size(); i += 2) h = std::rotl(h ^ (std::uint64_t{row[i]} << 32 | row[i + 1]), 23) * 0xff51afd7ed558ccd;
    if (i < row.size()) h = std::rotl(h ^ row[i], 23) * 0xff51afd7ed558ccd;
    return h;
}

}  // namespace

void shift(Picture& p, const Shift& s) {
    const auto rows = std::views::iota(0, s.from.height);
    const auto one = [&](std::int32_t i) {
        const auto from = p.row(s.from.x, s.from.y + i, s.from.width), to = p.row(s.x, s.y + i, s.from.width);
        std::memmove(to.data(), from.data(), from.size_bytes());
    };
    // No row is written before it was read.
    if (s.y <= s.from.y) std::ranges::for_each(rows, one);
    else std::ranges::for_each(rows | std::views::reverse, one);
}

std::vector<std::byte> pixels_of(Picture& p, std::span<const Rect> in) {
    std::vector<std::byte> out;
    out.reserve(static_cast<std::size_t>(std::ranges::fold_left(in | std::views::transform(area), std::int64_t{0}, std::plus{})) * 4);
    for (const auto& r : in)
        for (auto y = r.y; y < r.y + r.height; ++y) out.append_range(std::as_bytes(p.row(r.x, y, r.width)));
    return out;
}
void take_pixels(Picture& p, std::span<const Rect> in, std::span<const std::byte> pixels) {
    for (const auto& r : in)
        for (auto y = r.y; y < r.y + r.height; ++y) {
            const auto row = std::as_writable_bytes(p.row(r.x, y, r.width));
            std::ranges::copy(pixels.first(row.size()), row.begin());
            pixels = pixels.subspan(row.size());
        }
}

std::vector<Rect> Compares::differs(Picture& kept, std::span<const Rect> in) {
    std::vector<Rect> out;
    for (const auto& r : in) {
        std::vector<Rect> above, here;    // of the row of tiles before, and of this one
        for (auto y = r.y; y < r.y + r.height; y += kHigh) {
            const auto high = std::min(kHigh, r.y + r.height - y);
            here.clear();
            for (auto x = r.x; x < r.x + r.width; x += kWide) {
                const auto wide = std::min(kWide, r.x + r.width - x);
                bool       same = true;
                for (auto i = 0; i < high && same; ++i) same = std::ranges::equal(kept.row(x, y + i, wide), now_.row(x, y + i, wide));
                if (same) continue;
                if (!here.empty() && here.back().x + here.back().width == x) here.back().width += wide;
                else here.push_back({x, y, wide, high});
            }
            for (auto& one : here) {
                const auto over = std::ranges::find_if(above, [&](const Rect& a) { return a.x == one.x && a.width == one.width && a.y + a.height == one.y; });
                if (over == above.end()) continue;
                one = {one.x, over->y, one.width, over->height + one.height};
                above.erase(over);
            }
            out.append_range(above);
            above = here;
        }
        out.append_range(above);
    }
    return out;
}

// What a person scrolls: rows that lie so many higher or lower than they did, in as many columns as go along.
std::vector<Shift> Compares::moved(Picture& kept, const Rect& in) {
    if (in.height < kLeastMoved || in.width < kWide) return {};
    const auto bands = (in.width + kWide - 1) / kWide, rows = in.height;
    const auto at = [&](std::int32_t band, std::int32_t row) { return static_cast<std::size_t>(band) * static_cast<std::size_t>(rows) + static_cast<std::size_t>(row); };
    std::vector<std::uint64_t> before(static_cast<std::size_t>(bands) * static_cast<std::size_t>(rows)), after(before.size());
    for (std::int32_t y = 0; y < rows; ++y)
        for (std::int32_t b = 0; b < bands; ++b) {
            const auto x = in.x + b * kWide, wide = std::min(kWide, in.x + in.width - x);
            before[at(b, y)] = mixed(kept.row(x, in.y + y, wide)), after[at(b, y)] = mixed(now_.row(x, in.y + y, wide));
        }
    // How far: by rows there is only one of, or many a line that is empty would say so.
    std::map<std::int32_t, std::int32_t> votes;
    for (std::int32_t b = 0; b < bands; b += std::max(1, bands / 12)) {
        std::unordered_map<std::uint64_t, std::int32_t> where;
        for (std::int32_t y = 0; y < rows; ++y)
            if (const auto [it, fresh] = where.try_emplace(before[at(b, y)], y); !fresh) it->second = -1;
        for (std::int32_t y = 0; y < rows; ++y)
            if (const auto it = where.find(after[at(b, y)]); it != where.end() && it->second >= 0 && it->second != y) ++votes[it->second - y];
    }
    if (votes.empty()) return {};
    const auto by = std::ranges::max_element(votes, {}, &std::pair<const std::int32_t, std::int32_t>::second);
    if (by->second < 12) return {};
    const auto far = by->first;
    const auto same = [&](std::int32_t b, std::int32_t y) { return y + far >= 0 && y + far < rows && before[at(b, y + far)] == after[at(b, y)]; };

    // The longest run of rows in one column, and the columns beside it that have it as well.
    struct Run { std::int32_t band { 0 }, from { 0 }, rows { 0 }; } best;
    for (std::int32_t b = 0; b < bands; ++b)
        for (std::int32_t y = 0, begun = 0; y <= rows; ++y) {
            if (y < rows && same(b, y)) continue;
            // One that is the same where it is as well says nothing.
            if (y - begun > best.rows && !std::ranges::all_of(std::views::iota(begun, y), [&](std::int32_t i) { return before[at(b, i)] == after[at(b, i)]; })) best = {b, begun, y - begun};
            begun = y + 1;
        }
    if (best.rows < kHigh) return {};
    const auto all = [&](std::int32_t b) { return std::ranges::all_of(std::views::iota(best.from, best.from + best.rows), [&](std::int32_t y) { return same(b, y); }); };
    auto left = best.band, right = best.band;
    while (left > 0 && all(left - 1)) --left;
    while (right + 1 < bands && all(right + 1)) ++right;

    // And every other run of these columns, but not more than a few.
    std::vector<Shift> out;
    const auto x = in.x + left * kWide, wide = std::min(in.x + in.width, in.x + (right + 1) * kWide) - x;
    const auto together = [&](std::int32_t y) { return std::ranges::all_of(std::views::iota(left, right + 1), [&](std::int32_t b) { return same(b, y); }); };
    for (std::int32_t y = 0, begun = 0; y <= rows; ++y) {
        if (y < rows && together(y)) continue;
        if (y - begun >= kHigh / 2) out.push_back({{x, in.y + begun + far, wide, y - begun}, x, in.y + begun});
        begun = y + 1;
    }
    if (out.size() > 8) {
        std::ranges::sort(out, std::ranges::greater{}, [](const Shift& s) { return s.from.height; });
        out.resize(8);
        std::ranges::sort(out, {}, &Shift::y);
    }
    // What goes up goes from the top on, so that none writes over what the next one reads.
    if (far < 0) std::ranges::reverse(out);
    return out;
}

std::optional<Other> Compares::other(Picture& kept, std::span<const Rect> said, const Rows& now) {
    if (now_.width != kept.width || now_.height != kept.height) now_.sized(kept.width, kept.height);
    for (const auto& r : said)
        for (auto y = r.y; y < r.y + r.height; ++y)
            if (!now(r.x, y, now_.row(r.x, y, r.width))) return std::nullopt;
    Other out;
    out.changed = differs(kept, said);
    const auto whole = std::ranges::max_element(said, {}, area);
    const auto sum = [](std::span<const Rect> all) { return std::ranges::fold_left(all | std::views::transform(area), std::int64_t{0}, std::plus{}); };
    if (whole != said.end() && sum(out.changed) > 16 * 1024) {
        out.shifts = moved(kept, *whole);
        if (!out.shifts.empty()) {
            for (const auto& s : out.shifts) shift(kept, s);
            out.changed = differs(kept, said);
        }
    }
    if (out.changed.size() > kMostRects) {
        const auto each = std::ranges::fold_left(out.changed, out.changed.front(), [](const Rect& a, const Rect& b) {
            const auto x = std::min(a.x, b.x), y = std::min(a.y, b.y);
            return Rect{x, y, std::max(a.x + a.width, b.x + b.width) - x, std::max(a.y + a.height, b.y + b.height) - y};
        });
        out.changed = {each};
        // Of what lies between them nothing new is known, and it is as it was.
        for (auto y = each.y; y < each.y + each.height; ++y)
            if (!now(each.x, y, now_.row(each.x, y, each.width))) return std::nullopt;
    }
    for (const auto& r : out.changed)
        for (auto y = r.y; y < r.y + r.height; ++y) std::ranges::copy(now_.row(r.x, y, r.width), kept.row(r.x, y, r.width).begin());
    return out;
}

}  // namespace openhal::far
