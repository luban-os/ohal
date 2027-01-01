// openhal.virtio.gpu: a display as virtio-gpu in two dimensions (virtio 1.2 §5.7; openhal §9.18): one
// screen. The guest keeps pictures, which the device holds in one order of bytes whatever the guest's, fills
// them from its memory and says which of them the screen shows. What the guest names is looked up and what it
// asks to be held is bounded.
export module openhal.virtio.gpu;

import std;
import openhal.machine;
import openhal.virtio;
import openhal.virtio.layout;

export namespace openhal::virtio {

class Gpu final : public Mmio {
public:
    // The longest side of a screen: what a detailed timing of EDID can say.
    static constexpr std::uint32_t kLargestSide = 4095;
    // The bytes of pictures and the pictures the device holds for a guest.
    static constexpr std::uint64_t kHeld = 256u << 20;
    static constexpr std::size_t   kPictures = 1024;

    // A screen of `width` by `height` pixels. `show` and `point` are called while the device is held: they
    // read what they are given and return, and do not call the device.
    Gpu(std::uint32_t width, std::uint32_t height, machine::Show show, machine::Point point = {});

    // The screen's size from now on: the guest is told, and asks again. False where no screen has that size.
    bool resize(std::uint32_t width, std::uint32_t height);

private:
    // A run of the guest's memory that backs a picture, and where in the picture's memory it begins.
    struct Backing {
        std::uint64_t from { 0 }, address { 0 };
        std::uint32_t length { 0 };
    };
    struct Picture {
        std::uint32_t          width { 0 }, height { 0 }, format { 0 };
        std::vector<std::byte> pixels;    // blue first
        std::vector<Backing>   backing;
    };

    void serve(std::uint32_t queue) override;
    void reset() override;
    void configure(std::uint64_t offset, std::span<const std::byte> from) override;

    // Does one command; the response's type, what follows its header in `body`.
    std::uint32_t command(std::uint32_t type, std::span<const std::byte> rest, std::vector<std::byte>& body);
    std::uint32_t create(std::span<const std::byte> rest);
    std::uint32_t attach(std::span<const std::byte> rest);
    std::uint32_t transfer(std::span<const std::byte> rest);
    std::uint32_t set_scanout(std::span<const std::byte> rest);
    std::uint32_t flush(std::span<const std::byte> rest);
    std::uint32_t cursor(std::uint32_t type, std::span<const std::byte> rest);
    void          release(std::uint32_t id);
    void          blank();
    machine::Picture part(const Picture& picture, const machine::Area& area) const;
    bool          fetch(const Picture& picture, std::uint64_t at, std::span<std::byte> into) const;

    std::uint32_t                    width_, height_;
    machine::Show                     show_;
    machine::Point                    point_;
    std::map<std::uint32_t, Picture> pictures_;
    std::uint64_t                    held_ { 0 };
    std::size_t                      runs_ { 0 };    // of the guest's memory, over all pictures
    std::uint32_t                    scanout_ { 0 };    // the picture shown; 0 for none
    machine::Area                     shown_;            // what of it
    std::uint32_t                    pointer_ { 0 };
    machine::Cursor                   at_;
};

}  // namespace openhal::virtio

module :private;

namespace openhal::virtio {

namespace {

namespace of = layout::gpu;
constexpr std::uint32_t kCursor = of::kCursor;
constexpr std::size_t   kHeader = sizeof(of::Header), kMostRuns = 16384, kMostRunsHeld = 1u << 18, kLongestCommand = kHeader + sizeof(of::Attach) + sizeof(of::Run) * kMostRuns;
constexpr std::uint32_t kFenced = of::Header::fenced;
constexpr std::uint32_t kDisplayInfo = of::command::display_info, kCreate = of::command::create, kUnref = of::command::unref, kSetScanout = of::command::show, kFlush = of::command::flush,
                        kTransfer = of::command::transfer, kAttach = of::command::attach, kDetachBacking = of::command::detach, kEdidOf = of::command::edid,
                        kUpdateCursor = of::command::update_cursor, kMoveCursor = of::command::move_cursor;
constexpr std::uint32_t kDone = of::answer::done, kDoneDisplay = of::answer::display_info, kDoneEdid = of::answer::edid, kUnspecified = of::answer::unspecified, kNoMemory = of::answer::no_memory,
                        kNoScanout = of::answer::no_screen, kNoPicture = of::answer::no_resource, kWrong = of::answer::wrong;

std::uint64_t le(std::span<const std::byte> b, std::size_t at, std::size_t size) {
    std::uint64_t v = 0;
    for (std::size_t i = size; i > 0; --i) v = v << 8 | std::to_integer<std::uint64_t>(b[at + i - 1]);
    return v;
}
std::uint32_t le32(std::span<const std::byte> b, std::size_t at) { return static_cast<std::uint32_t>(le(b, at, 4)); }
void add(std::vector<std::byte>& out, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) out.push_back(static_cast<std::byte>(value >> (8 * i)));
}

// Where blue, green, red and alpha stand in a pixel of one of the guest's formats; alpha -1 where there is none.
std::optional<std::array<int, 4>> order(std::uint32_t format) {
    switch (format) {
        case of::format::bgra: return std::array{0, 1, 2, 3};
        case of::format::bgrx: return std::array{0, 1, 2, -1};
        case of::format::argb: return std::array{3, 2, 1, 0};
        case of::format::xrgb: return std::array{3, 2, 1, -1};
        case of::format::rgba: return std::array{2, 1, 0, 3};
        case of::format::xbgr: return std::array{1, 2, 3, -1};
        case of::format::abgr: return std::array{1, 2, 3, 0};
        case of::format::rgbx: return std::array{2, 1, 0, -1};
        default: return std::nullopt;
    }
}

// The rectangle at `at` of a command, where it lies in a picture of this size.
std::optional<machine::Area> area(std::span<const std::byte> b, std::size_t at, std::uint32_t width, std::uint32_t height) {
    const machine::Area a{le32(b, at), le32(b, at + 4), le32(b, at + 8), le32(b, at + 12)};
    if (a.x > width || a.width > width - a.x || a.y > height || a.height > height - a.y) return std::nullopt;
    return a;
}

// The EDID of a screen of this size at 60 Hz, or less where the pixel clock cannot say that.
std::array<std::uint8_t, 128> edid(std::uint32_t width, std::uint32_t height) {
    std::array<std::uint8_t, 128> e{0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00,
                                    0x3d, 0x0c, 1, 0, 1, 0, 0, 0, 0, 36,    // "OHL", product 1, serial 1, 2026
                                    1, 4, 0xa5};                            // EDID 1.4, digital, 8 bits
    const auto centimetres = [](std::uint32_t pixels) { return static_cast<std::uint8_t>(std::min(255u, (pixels * 254 + 4800) / 9600)); };
    e[21] = centimetres(width), e[22] = centimetres(height);    // as at 96 pixels in an inch
    e[23] = 120, e[24] = 0x06;                                  // gamma 2.2; sRGB, the first timing native
    std::ranges::copy(std::array<std::uint8_t, 10>{0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54}, e.begin() + 25);
    std::ranges::fill(std::span(e).subspan(38, 16), std::uint8_t{1});    // no standard timing
    // The first descriptor: the screen's timing, with 160 pixels and 35 lines of blanking.
    constexpr std::uint32_t kBlankAcross = 160, kBlankDown = 35;
    const auto clock = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        0xffff, std::uint64_t{width + kBlankAcross} * (height + kBlankDown) * 60 / 10000));
    const auto millimetres_across = std::uint32_t{e[21]} * 10, millimetres_down = std::uint32_t{e[22]} * 10;
    const std::array<std::uint32_t, 18> timing{
        clock & 0xff, clock >> 8,
        width & 0xff, kBlankAcross, (width >> 8) << 4,
        height & 0xff, kBlankDown, (height >> 8) << 4,
        48, 32, 3 << 4 | 5, 0,
        millimetres_across & 0xff, millimetres_down & 0xff, (millimetres_across >> 8) << 4 | millimetres_down >> 8,
        0, 0, 0x1a};
    std::ranges::transform(timing, e.begin() + 54, [](std::uint32_t v) { return static_cast<std::uint8_t>(v); });
    std::ranges::copy(std::array<std::uint8_t, 18>{0, 0, 0, 0xfc, 0, 'o', 'p', 'e', 'n', 'h', 'a', 'l', '\n', ' ', ' ', ' ', ' ', ' '}, e.begin() + 72);
    e[93] = e[111] = 0x10;    // no third or fourth descriptor
    e[127] = static_cast<std::uint8_t>(0u - std::reduce(e.begin(), e.end() - 1, 0u));
    return e;
}

}  // namespace

Gpu::Gpu(std::uint32_t width, std::uint32_t height, machine::Show show, machine::Point point)
    : Mmio("gpu", layout::device::gpu, 2, of::feature::edid), width_(std::clamp(width, 1u, kLargestSide)), height_(std::clamp(height, 1u, kLargestSide)),
      show_(std::move(show)), point_(std::move(point)) {
    config_ = bytes_of(of::Config{.happened = 0, .clears = 0, .screens = 1, .capability_sets = 0});
}

bool Gpu::resize(std::uint32_t width, std::uint32_t height) {
    if (!width || !height || width > kLargestSide || height > kLargestSide) return false;
    const std::scoped_lock held{guard_};
    width_ = width, height_ = height;
    config_[0] = std::byte{of::kDisplayChanged};
    reconfigured();
    return true;
}

// The guest clears the events it has seen.
void Gpu::configure(std::uint64_t offset, std::span<const std::byte> from) {
    for (std::size_t i = 0; i < from.size(); ++i)
        if (const auto at = offset + i; at >= 4 && at < 8) config_[static_cast<std::size_t>(at - 4)] &= ~from[i];
}

void Gpu::reset() {
    pictures_.clear();
    held_ = runs_ = 0;
    blank();
    if (pointer_ && point_) point_({});
    pointer_ = 0;
    at_ = {};
}

void Gpu::blank() {
    if (std::exchange(scanout_, 0) && show_) show_({}, {});
}

void Gpu::serve(std::uint32_t queue) {
    for (std::uint32_t served = 0; served < kQueueSize; ++served) {
        const auto chain = take(queue);
        if (!chain) return;
        std::vector<std::byte> asked(std::min(length(chain->readable), kLongestCommand));
        gather(*chain, 0, asked);
        std::vector<std::byte> body;
        std::uint32_t          answered = kUnspecified;
        if (asked.size() >= kHeader) {
            const auto type = le32(asked, 0);
            const auto rest = std::span<const std::byte>(asked).subspan(kHeader);
            answered = queue == kCursor ? cursor(type, rest) : command(type, rest, body);
        }
        std::vector<std::byte> response;
        const bool fenced = asked.size() >= kHeader && (le32(asked, 4) & kFenced);
        add(response, answered, 4);
        add(response, fenced ? kFenced : 0, 4);
        add(response, fenced ? le(asked, 8, 8) : 0, 8);
        add(response, 0, 8);
        response.append_range(body);
        finish(queue, *chain, static_cast<std::uint32_t>(scatter(*chain, 0, response)));
    }
}

std::uint32_t Gpu::command(std::uint32_t type, std::span<const std::byte> rest, std::vector<std::byte>& body) {
    switch (type) {
        case kDisplayInfo:
            body.resize(of::kScreens * sizeof(of::Screen));
            {
                std::vector<std::byte> first;
                for (const std::uint32_t v : {0u, 0u, width_, height_, 1u, 0u}) add(first, v, 4);    // where, how large, enabled
                std::ranges::copy(first, body.begin());
            }
            return kDoneDisplay;
        case kEdidOf: {
            if (rest.size() < 8) return kWrong;
            if (le32(rest, 0) != 0) return kNoScanout;
            add(body, 128, 4);
            add(body, 0, 4);
            const auto block = edid(width_, height_);
            body.append_range(std::as_bytes(std::span(block)));
            body.resize(sizeof(of::Edid));
            return kDoneEdid;
        }
        case kCreate: return create(rest);
        case kUnref:
        case kDetachBacking: {
            if (rest.size() < 8) return kWrong;
            const auto at = pictures_.find(le32(rest, 0));
            if (at == pictures_.end()) return kNoPicture;
            if (type == kUnref) release(at->first);
            else runs_ -= at->second.backing.size(), at->second.backing.clear();
            return kDone;
        }
        case kAttach: return attach(rest);
        case kTransfer: return transfer(rest);
        case kSetScanout: return set_scanout(rest);
        case kFlush: return flush(rest);
        default: return kWrong;
    }
}

std::uint32_t Gpu::create(std::span<const std::byte> rest) {
    if (rest.size() < 16) return kWrong;
    const auto id = le32(rest, 0), format = le32(rest, 4), width = le32(rest, 8), height = le32(rest, 12);
    if (!id || pictures_.contains(id)) return kNoPicture;
    if (!order(format) || !width || !height || width > 16384 || height > 16384) return kWrong;
    const auto bytes = std::uint64_t{width} * height * 4;
    if (pictures_.size() >= kPictures || bytes > kHeld - held_) return kNoMemory;
    held_ += bytes;
    pictures_[id] = {width, height, format, std::vector<std::byte>(static_cast<std::size_t>(bytes)), {}};
    return kDone;
}

void Gpu::release(std::uint32_t id) {
    if (scanout_ == id) blank();
    const auto at = pictures_.find(id);
    held_ -= at->second.pixels.size();
    runs_ -= at->second.backing.size();
    pictures_.erase(at);
}

std::uint32_t Gpu::attach(std::span<const std::byte> rest) {
    if (rest.size() < 8) return kWrong;
    const auto at = pictures_.find(le32(rest, 0));
    if (at == pictures_.end()) return kNoPicture;
    const std::size_t count = le32(rest, 4);
    auto& backing = at->second.backing;
    if (!backing.empty()) return kUnspecified;
    if (count > kMostRuns || count > (rest.size() - 8) / 16) return kWrong;
    if (count > kMostRunsHeld - runs_) return kNoMemory;
    std::uint64_t from = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const Backing run{from, le(rest, 8 + 16 * i, 8), le32(rest, 16 + 16 * i)};
        backing.push_back(run);
        from += run.length;
    }
    runs_ += count;
    return kDone;
}

// Bytes of a picture's memory in the guest, from `at` on.
bool Gpu::fetch(const Picture& picture, std::uint64_t at, std::span<std::byte> into) const {
    auto run = std::ranges::upper_bound(picture.backing, at, {}, &Backing::from);
    if (run == picture.backing.begin()) return false;
    for (--run; !into.empty() && run != picture.backing.end(); ++run) {
        if (at - run->from >= run->length) continue;    // an empty run, or past the last
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(into.size(), run->length - (at - run->from)));
        const auto there = guest(run->address + (at - run->from), n);
        if (!there) return false;
        std::ranges::copy(*there, into.begin());
        into = into.subspan(n);
        at += n;
    }
    return into.empty();
}

std::uint32_t Gpu::transfer(std::span<const std::byte> rest) {
    if (rest.size() < 32) return kWrong;
    const auto found = pictures_.find(le32(rest, 24));
    if (found == pictures_.end()) return kNoPicture;
    auto& picture = found->second;
    const auto rect = area(rest, 0, picture.width, picture.height);
    const auto offset = le(rest, 16, 8);
    const std::size_t stride = std::size_t{picture.width} * 4;
    if (!rect || offset > std::uint64_t{stride} * picture.height) return kWrong;
    const auto places = *order(picture.format);
    std::vector<std::byte> row(std::size_t{rect->width} * 4);
    for (std::uint32_t y = 0; y < rect->height; ++y) {
        if (!fetch(picture, offset + y * stride, row)) return kWrong;
        const auto to = std::span(picture.pixels).subspan((rect->y + y) * stride + std::size_t{rect->x} * 4, row.size());
        for (std::size_t i = 0; i < row.size(); i += 4)
            for (std::size_t c = 0; c < 4; ++c)
                to[i + c] = places[c] < 0 ? std::byte{0xff} : row[i + static_cast<std::size_t>(places[c])];
    }
    return kDone;
}

machine::Picture Gpu::part(const Picture& picture, const machine::Area& area) const {
    const std::uint32_t stride = picture.width * 4;
    if (!area.width || !area.height) return {};
    const auto from = std::size_t{area.y} * stride + std::size_t{area.x} * 4;
    return {area.width, area.height, stride,
            std::span(picture.pixels).subspan(from, std::size_t{area.height - 1} * stride + std::size_t{area.width} * 4)};
}

std::uint32_t Gpu::set_scanout(std::span<const std::byte> rest) {
    if (rest.size() < 24) return kWrong;
    if (le32(rest, 16) != 0) return kNoScanout;
    const auto id = le32(rest, 20);
    if (!id) {
        blank();
        return kDone;
    }
    const auto found = pictures_.find(id);
    if (found == pictures_.end()) return kNoPicture;
    const auto rect = area(rest, 0, found->second.width, found->second.height);
    if (!rect || !rect->width || !rect->height) return kWrong;
    scanout_ = id;
    shown_ = *rect;
    return kDone;
}

std::uint32_t Gpu::flush(std::span<const std::byte> rest) {
    if (rest.size() < 24) return kWrong;
    const auto found = pictures_.find(le32(rest, 16));
    if (found == pictures_.end()) return kNoPicture;
    const auto rect = area(rest, 0, found->second.width, found->second.height);
    if (!rect) return kWrong;
    if (found->first != scanout_ || !show_) return kDone;
    const auto left = std::max(rect->x, shown_.x), top = std::max(rect->y, shown_.y);
    const auto right = std::min(rect->x + rect->width, shown_.x + shown_.width),
               bottom = std::min(rect->y + rect->height, shown_.y + shown_.height);
    if (left < right && top < bottom)
        show_(part(found->second, shown_), {left - shown_.x, top - shown_.y, right - left, bottom - top});
    return kDone;
}

std::uint32_t Gpu::cursor(std::uint32_t type, std::span<const std::byte> rest) {
    if ((type != kUpdateCursor && type != kMoveCursor) || rest.size() < 32) return kWrong;
    if (le32(rest, 0) != 0) return kNoScanout;
    at_.x = static_cast<std::int32_t>(le32(rest, 4)), at_.y = static_cast<std::int32_t>(le32(rest, 8));
    if (type == kUpdateCursor) {
        const auto id = le32(rest, 16);
        if (id && !pictures_.contains(id)) return kNoPicture;
        pointer_ = id;
        at_.hot_x = le32(rest, 20), at_.hot_y = le32(rest, 24);
    }
    const auto found = pictures_.find(pointer_);
    at_.picture = found == pictures_.end() ? machine::Picture{}
                                           : part(found->second, {0, 0, found->second.width, found->second.height});
    if (point_) point_(at_);
    at_.picture = {};    // the picture may be gone before the pointer moves again
    return kDone;
}

}  // namespace openhal::virtio
