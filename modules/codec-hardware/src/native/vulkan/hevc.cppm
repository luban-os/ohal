// openhal.codec.hevc: what a sequence of H.265 says of itself (ITU-T H.265, 7.3): its parameter sets and the beginning of a slice, in the
// form Vulkan takes them in. A stranger wrote them: what does not fit is an error, and nothing is read beyond the bytes.
module;
#include <vulkan/vulkan_core.h>
export module openhal.codec.hevc;

import std;

export namespace openhal::codec::hevc {

// Another picture that is referred to or kept, by its distance from this one.
struct Near { int delta; bool used; };
struct Set { std::vector<Near> near; };    // those shown before it, from the nearest, and then those after it

// The parts point to one another: they stay where they were read to.
struct Sequence {
    StdVideoH265SequenceParameterSet               set {};
    StdVideoH265ProfileTierLevel                   level {};
    StdVideoH265DecPicBufMgr                       kept {};
    StdVideoH265ScalingLists                       scaling {};
    StdVideoH265LongTermRefPicsSps                 far {};
    StdVideoH265SequenceParameterSetVui            shown {};
    std::array<StdVideoH265ShortTermRefPicSet, 64> written {};
    std::vector<Set>                               sets;
    std::uint32_t                                  width { 0 }, height { 0 };      // what is seen of it
    std::uint32_t                                  left { 0 }, top { 0 };
    bool                                           wide { false };                 // its colours have the whole range
    int                                            matrix { 2 };                   // how they are made (H.273)
};
struct Video {
    StdVideoH265VideoParameterSet set {};
    StdVideoH265ProfileTierLevel  level {};
    StdVideoH265DecPicBufMgr      kept {};
};
struct Pictures {
    StdVideoH265PictureParameterSet set {};
    StdVideoH265ScalingLists        scaling {};
};
struct Slice {
    bool              first { false }, whole { false }, idr { false };
    std::uint8_t      unit { 0 };                                          // its type
    std::uint8_t      pictures { 0 };
    std::uint32_t     low { 0 };                                           // of its place in the order, the lowest bits
    bool              listed { false };                                    // its set is one of the sequence's
    std::uint16_t     bits { 0 };                                          // its own set took so many
    std::uint8_t      predicted { 0 };                                     // of so many neighbours, where its own follows from another
    Set               set;
    struct Far { std::uint32_t low; std::optional<std::uint32_t> cycle; bool used; };    // `cycle`: of the highest bits, back from its own
    std::vector<Far>  far;
};

// What was read, by its numbers.
struct Known {
    std::map<std::uint8_t, std::unique_ptr<Video>>    videos;
    std::map<std::uint8_t, std::unique_ptr<Sequence>> sequences;
    std::map<std::uint8_t, std::unique_ptr<Pictures>> pictures;
};

template <class T> using Read = std::expected<T, std::string>;
Read<std::unique_ptr<Video>>    video(std::span<const std::byte> unit);
Read<std::unique_ptr<Sequence>> sequence(std::span<const std::byte> unit);
Read<std::unique_ptr<Pictures>> pictures(std::span<const std::byte> unit, const Known& known);
Read<Slice>                     slice(std::span<const std::byte> unit, const Known& known);

}  // namespace openhal::codec::hevc
