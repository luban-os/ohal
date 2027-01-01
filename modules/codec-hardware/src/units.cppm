// openhal.codec.units: H.264 and H.265 as they are written one after another (Annex B of each): units after start codes, among them
// what a decoder has to know of a sequence. The bytes are a stranger's.
export module openhal.codec.units;

import std;

export namespace openhal::codec {

enum class Unit : std::uint8_t { video_parameters, sequence_parameters, picture_parameters, whole, part, other };

struct Written {
    Unit                       is { Unit::other };
    std::span<const std::byte> bytes;              // without its start code
};
// `newer`: H.265, or else H.264. What is before the first start code is none.
std::vector<Written> units_of(std::span<const std::byte> bytes, bool newer);

}  // namespace openhal::codec

module :private;

namespace openhal::codec {

namespace {

Unit kind_of(std::uint8_t first, bool newer) {
    const int type = newer ? first >> 1 & 63 : first & 31;
    if (newer) {
        if (type >= 16 && type <= 23) return Unit::whole;
        if (type < 16) return Unit::part;
        return type == 32 ? Unit::video_parameters : type == 33 ? Unit::sequence_parameters : type == 34 ? Unit::picture_parameters : Unit::other;
    }
    return type == 5 ? Unit::whole : type >= 1 && type <= 4 ? Unit::part : type == 7 ? Unit::sequence_parameters : type == 8 ? Unit::picture_parameters : Unit::other;
}

// Where the next start code begins, and where what is after it does.
std::pair<std::size_t, std::size_t> next(std::span<const std::byte> bytes, std::size_t from) {
    const auto at = [&](std::size_t i) { return std::to_integer<int>(bytes[i]); };
    while (from + 3 <= bytes.size()) {
        const auto* const one = static_cast<const std::byte*>(std::memchr(bytes.data() + from + 2, 1, bytes.size() - from - 2));
        if (!one) break;
        const auto i = static_cast<std::size_t>(one - bytes.data());
        if (at(i - 1) == 0 && at(i - 2) == 0) return {i - 2, i + 1};
        from = i - 1;
    }
    return {bytes.size(), bytes.size()};
}

}  // namespace

std::vector<Written> units_of(std::span<const std::byte> bytes, bool newer) {
    std::vector<Written> out;
    for (auto [code, begins] = next(bytes, 0); begins < bytes.size();) {
        const auto after = next(bytes, begins);
        auto       ends  = after.first;
        while (ends > begins && bytes[ends - 1] == std::byte{0}) --ends;    // of the next start code, or nothing's
        if (ends > begins) out.push_back({kind_of(std::to_integer<std::uint8_t>(bytes[begins]), newer), bytes.subspan(begins, ends - begins)});
        begins = after.second;
    }
    return out;
}

}  // namespace openhal::codec
