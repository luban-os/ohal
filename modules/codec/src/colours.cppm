// openhal.codec.colours: a picture's pixels as video has them, and back: one plane of light and two of colour, by BT.709 in the
// narrow range (openhal §13.4). Loops a compiler makes into vectors by itself.
export module openhal.codec.colours;

import std;

export namespace openhal::codec {

// Light, blue's difference, red's. Colours halved both ways have a quarter as many.
struct Planes {
    std::array<std::uint8_t*, 3> at {};
    std::array<std::size_t, 3>   stride {};
};

void to_planes(std::span<const std::byte> pixels, std::size_t stride, std::uint32_t width, std::uint32_t height, bool halved, const Planes& into);
void to_pixels(const Planes& from, bool halved, std::uint32_t width, std::uint32_t height, std::span<std::byte> pixels, std::size_t stride);

}  // namespace openhal::codec

module :private;

namespace openhal::codec {

namespace {

constexpr int kHalf = 1 << 15;
constexpr int fixed(double v) { return static_cast<int>(v * 65536 + (v < 0 ? -0.5 : 0.5)); }
// Of red, green and blue, each 0 to 255.
constexpr std::array kLight{fixed(0.2126 * 219 / 255), fixed(0.7152 * 219 / 255), fixed(0.0722 * 219 / 255)};
constexpr std::array kBlue{fixed(-0.2126 / 1.8556 * 224 / 255), fixed(-0.7152 / 1.8556 * 224 / 255), fixed(0.5 * 224 / 255)};
constexpr std::array kRed{fixed(0.5 * 224 / 255), fixed(-0.7152 / 1.5748 * 224 / 255), fixed(-0.0722 / 1.5748 * 224 / 255)};
constexpr std::uint8_t of(const std::array<int, 3>& by, int r, int g, int b, int from) { return static_cast<std::uint8_t>(from + ((by[0] * r + by[1] * g + by[2] * b + kHalf) >> 16)); }

// And back: of light, of blue's difference and of red's.
constexpr int kBright = fixed(255.0 / 219), kRedOfRed = fixed(1.5748 * 255 / 224), kBlueOfBlue = fixed(1.8556 * 255 / 224);
constexpr int kGreenOfBlue = fixed(-0.0722 * 1.8556 / 0.7152 * 255 / 224), kGreenOfRed = fixed(-0.2126 * 1.5748 / 0.7152 * 255 / 224);
constexpr std::uint8_t held(int v) { return static_cast<std::uint8_t>(std::clamp(v >> 16, 0, 255)); }

void row(const std::uint8_t* light, const std::uint8_t* blue, const std::uint8_t* red, std::uint8_t* out, std::uint32_t width, std::uint32_t across) {
    for (std::uint32_t x = 0; x < width; ++x) {
        const int y = (light[x] - 16) * kBright + kHalf, u = blue[x >> across] - 128, v = red[x >> across] - 128;
        out[x * 4]     = held(y + u * kBlueOfBlue);
        out[x * 4 + 1] = held(y + u * kGreenOfBlue + v * kGreenOfRed);
        out[x * 4 + 2] = held(y + v * kRedOfRed);
        out[x * 4 + 3] = 255;
    }
}

}  // namespace

void to_planes(std::span<const std::byte> pixels, std::size_t stride, std::uint32_t width, std::uint32_t height, bool halved, const Planes& into) {
    const auto line = [&](std::size_t y) { return reinterpret_cast<const std::uint8_t*>(pixels.data()) + y * stride; };
    for (std::uint32_t y = 0; y < height; ++y) {
        const auto* const from  = line(y);
        auto* const       light = into.at[0] + y * into.stride[0];
        for (std::uint32_t x = 0; x < width; ++x) light[x] = of(kLight, from[x * 4 + 2], from[x * 4 + 1], from[x * 4], 16);
        if (halved) continue;
        auto* const blue = into.at[1] + y * into.stride[1];
        auto* const red  = into.at[2] + y * into.stride[2];
        for (std::uint32_t x = 0; x < width; ++x) {
            blue[x] = of(kBlue, from[x * 4 + 2], from[x * 4 + 1], from[x * 4], 128);
            red[x]  = of(kRed, from[x * 4 + 2], from[x * 4 + 1], from[x * 4], 128);
        }
    }
    if (!halved) return;
    for (std::uint32_t y = 0; y < height / 2; ++y) {
        const auto* const one   = line(std::size_t{y} * 2);
        const auto* const other = line(std::size_t{y} * 2 + 1);
        auto* const       blue  = into.at[1] + y * into.stride[1];
        auto* const       red   = into.at[2] + y * into.stride[2];
        for (std::uint32_t x = 0; x < width / 2; ++x) {
            const auto four = [&](std::uint32_t c) { return (one[x * 8 + c] + one[x * 8 + 4 + c] + other[x * 8 + c] + other[x * 8 + 4 + c] + 2) >> 2; };
            const int  b = four(0), g = four(1), r = four(2);
            blue[x] = of(kBlue, r, g, b, 128);
            red[x]  = of(kRed, r, g, b, 128);
        }
    }
}

void to_pixels(const Planes& from, bool halved, std::uint32_t width, std::uint32_t height, std::span<std::byte> pixels, std::size_t stride) {
    const auto down = halved ? 1u : 0u;
    for (std::uint32_t y = 0; y < height; ++y)
        row(from.at[0] + y * from.stride[0], from.at[1] + (y >> down) * from.stride[1], from.at[2] + (y >> down) * from.stride[2],
            reinterpret_cast<std::uint8_t*>(pixels.data()) + y * stride, width, down);
}

}  // namespace openhal::codec
