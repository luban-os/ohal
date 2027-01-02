// Displays that are monitors, on Linux: a card's connectors by DRM, and the hands of whoever sits there by evdev. For a system
// that is this provider's alone, as a machine's is; where another program has the monitors this one says so.
//
// A picture is copied into one of two buffers of the card's and shown at the monitor's next one, which the card says.
module;
#ifdef __linux__
#include <cerrno>
#include <cstring>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

module openhal.display.system;

import std;
import openhal.display.evdev;
import openhal.link.talk;

namespace openhal::display {

#ifdef __linux__

namespace {

using link::now;
using provider::Gone;

int asks(int fd, unsigned long request, void* about) {
    int r;
    do r = ::ioctl(fd, request, about); while (r != 0 && (errno == EINTR || errno == EAGAIN));
    return r;
}
template <class T> std::uint64_t pointer_to(T* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); }

// Memory of a card that a picture is written to.
class Buffer {
public:
    Buffer(int card, std::uint32_t width, std::uint32_t height, std::uint32_t format) : card_{card} {
        drm_mode_create_dumb made{.height = height, .width = width, .bpp = 32, .flags = 0, .handle = 0, .pitch = 0, .size = 0};
        if (asks(card, DRM_IOCTL_MODE_CREATE_DUMB, &made) != 0) return;
        handle_ = made.handle, stride_ = made.pitch, size_ = static_cast<std::size_t>(made.size);
        drm_mode_fb_cmd2 as{};
        as.width = width, as.height = height, as.pixel_format = format;
        as.handles[0] = handle_, as.pitches[0] = stride_;
        if (asks(card, DRM_IOCTL_MODE_ADDFB2, &as) != 0) return;
        frame_ = as.fb_id;
        drm_mode_map_dumb where{.handle = handle_, .pad = 0, .offset = 0};
        if (asks(card, DRM_IOCTL_MODE_MAP_DUMB, &where) != 0) return;
        auto* const region = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_SHARED, card, static_cast<off_t>(where.offset));
        if (region != MAP_FAILED) bytes_ = static_cast<std::byte*>(region), std::memset(bytes_, 0, size_);
    }
    Buffer(Buffer&& o) noexcept : card_{o.card_}, handle_{std::exchange(o.handle_, 0)}, frame_{std::exchange(o.frame_, 0)}, stride_{o.stride_}, size_{o.size_}, bytes_{std::exchange(o.bytes_, nullptr)} {}
    Buffer& operator=(Buffer&& o) noexcept {
        std::swap(card_, o.card_), std::swap(handle_, o.handle_), std::swap(frame_, o.frame_), std::swap(stride_, o.stride_), std::swap(size_, o.size_), std::swap(bytes_, o.bytes_);
        return *this;
    }
    ~Buffer() {
        if (bytes_) ::munmap(bytes_, size_);
        if (frame_) asks(card_, DRM_IOCTL_MODE_RMFB, &frame_);
        drm_mode_destroy_dumb gone{.handle = handle_};
        if (handle_) asks(card_, DRM_IOCTL_MODE_DESTROY_DUMB, &gone);
    }
    explicit operator bool() const { return bytes_ != nullptr; }
    std::uint32_t frame() const { return frame_; }
    std::uint32_t handle() const { return handle_; }
    std::byte* row(std::int32_t y) const { return bytes_ + std::size_t{stride_} * static_cast<std::uint32_t>(y); }

private:
    int           card_;
    std::uint32_t handle_ { 0 }, frame_ { 0 }, stride_ { 0 };
    std::size_t   size_ { 0 };
    std::byte*    bytes_ { nullptr };
};

constexpr std::array<std::string_view, 21> kConnectors{"unknown", "VGA", "DVI-I", "DVI-D", "DVI-A", "composite", "S-video", "LVDS", "component", "DIN", "DP", "HDMI-A", "HDMI-B", "TV", "eDP", "virtual",
                                                       "DSI", "DPI", "writeback", "SPI", "USB"};

// What a monitor says of itself (EDID): its name, and who made it.
std::pair<std::string, std::string> said_by(std::span<const std::uint8_t> edid) {
    if (edid.size() < 128 || edid[1] != 0xff) return {};
    const auto letters = static_cast<unsigned>(edid[8] << 8 | edid[9]);
    std::string vendor, name;
    for (const int shift : {10, 5, 0}) vendor += static_cast<char>('A' - 1 + (letters >> shift & 31));
    for (std::size_t at = 54; at + 18 <= 126; at += 18)
        if (edid[at] == 0 && edid[at + 1] == 0 && edid[at + 3] == 0xfc)
            for (std::size_t i = at + 5; i < at + 18 && edid[i] != '\n'; ++i) name += static_cast<char>(edid[i]);
    return {name, vendor};
}

class Monitors final : public Backend {
public:
    static Had open() {
        std::unique_ptr<Monitors> made{new Monitors};
        std::string               reason = "this system has no card with monitors (/dev/dri)";
        std::error_code           ignored;
        std::vector<std::string>  paths;
        for (const auto& entry : std::filesystem::directory_iterator("/dev/dri", ignored))
            if (entry.path().filename().string().starts_with("card")) paths.push_back(entry.path().string());
        std::ranges::sort(paths);
        for (const auto& path : paths) {
            Descriptor fd{::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK)};
            if (!fd) {
                reason = std::format("{}: {}", path, std::strerror(errno));
                continue;
            }
            drm_get_cap can{.capability = DRM_CAP_DUMB_BUFFER, .value = 0};
            if (asks(fd.get(), DRM_IOCTL_GET_CAP, &can) != 0 || can.value == 0) continue;
            if (asks(fd.get(), DRM_IOCTL_SET_MASTER, nullptr) != 0) {
                reason = std::format("{}: another program has its monitors", path);
                continue;
            }
            Card card{.path = path, .fd = std::move(fd)};
            for (const auto [capability, into] : {std::pair{DRM_CAP_CURSOR_WIDTH, &card.cursor_width}, std::pair{DRM_CAP_CURSOR_HEIGHT, &card.cursor_height}}) {
                drm_get_cap size{.capability = static_cast<__u64>(capability), .value = 0};
                if (asks(card.fd.get(), DRM_IOCTL_GET_CAP, &size) == 0 && size.value != 0) *into = static_cast<std::uint32_t>(size.value);
            }
            made->cards_.push_back(std::move(card));
        }
        if (made->cards_.empty()) return std::unexpected(reason);
        return made;
    }

    std::vector<std::string> parts() const override {
        std::vector<std::string> out{std::string(part::display)};
        if (hands_.any()) out.emplace_back(input::part::input), out.emplace_back(input::part::listens);
        if (hands_.any_gamepad()) out.emplace_back(input::part::gamepad);
        return out;
    }

    void begin(Talk& talk) override {
        talk_ = &talk;
        look();
        hands_.begin(talk, [this] { return monitors_.empty() ? 0u : monitors_.begin()->first; });
    }

    void frame(std::uint32_t display, std::uint64_t number, Picture picture, std::vector<Rect> changed) override {
        auto& m = monitors_.at(display);
        if (m.buffers.size() != 2) return;    // it was not taken in a mode it could be; that was said
        const Rect all{0, 0, static_cast<std::int32_t>(m.mode.hdisplay), static_cast<std::int32_t>(m.mode.vdisplay)};
        const bool other = !m.last || m.last->width != picture.width || m.last->height != picture.height;
        m.last  = std::move(picture);
        m.waits = number;
        paint(m, other ? std::vector{all} : std::move(changed));
    }

    void pointer(const Pointer& p, std::optional<Picture> picture) override {
        auto&       m    = monitors_.at(p.display);
        auto&       card = cards_[m.card];
        const auto  before = where_pointer(m);
        m.cursor.reset(), m.cursor_picture.reset();
        m.hot_x = static_cast<std::int32_t>(p.hot_x), m.hot_y = static_cast<std::int32_t>(p.hot_y);
        if (picture) {
            if (picture->width <= card.cursor_width && picture->height <= card.cursor_height) {
                m.cursor.emplace(card.fd.get(), card.cursor_width, card.cursor_height, DRM_FORMAT_ARGB8888);
                if (*m.cursor)
                    for (std::uint32_t y = 0; y < picture->height; ++y) std::memcpy(m.cursor->row(static_cast<std::int32_t>(y)), picture->at(0, static_cast<std::int32_t>(y)), std::size_t{picture->width} * 4);
                else m.cursor.reset();
            }
            m.cursor_picture = std::move(picture);
        }
        drm_mode_cursor2 as{};
        as.flags = DRM_MODE_CURSOR_BO, as.crtc_id = m.crtc;
        as.hot_x = m.hot_x, as.hot_y = m.hot_y;
        if (m.cursor) as.width = card.cursor_width, as.height = card.cursor_height, as.handle = m.cursor->handle();
        // A card that draws none has it drawn into the picture.
        m.drawn = asks(card.fd.get(), DRM_IOCTL_MODE_CURSOR2, &as) != 0 || (m.cursor_picture && !m.cursor);
        points(m, before);
    }

    void set(const Set&, std::optional<Picture>) override {}

    void told(const Message& message) override {
        if (const auto* take = std::get_if<Take>(&message)) takes(*take);
        else if (const auto* leave = std::get_if<Leave>(&message)) leaves(monitors_.at(leave->display));
        else if (const auto* effect = std::get_if<input::Effect>(&message)) hands_.effect(*effect);
        else if (const auto* listens = std::get_if<input::Listens>(&message)) hands_.listens(listens->kinds);
        else if (const auto* point = std::get_if<Point>(&message)) {
            auto&      m      = monitors_.at(point->display);
            const auto before = where_pointer(m);
            const auto on     = [](std::uint32_t v, std::uint32_t size) { return static_cast<std::int32_t>(std::uint64_t{std::min(v, std::uint32_t{input::kAxisMost})} * (std::max(size, 1u) - 1) / input::kAxisMost); };
            m.x = on(point->x, m.mode.hdisplay), m.y = on(point->y, m.mode.vdisplay);
            points(m, before);
        }
    }

    void wait() override {
        std::vector<int> all{woken_.get()};
        if (changes_) all.push_back(changes_.get());
        const auto cards = all.size();
        for (const auto& card : cards_) all.push_back(card.fd.get());
        const auto hands = all.size();
        hands_.descriptors(all);
        std::vector<pollfd> asked;
        for (const auto fd : all) asked.push_back({fd, POLLIN, 0});
        if (::poll(asked.data(), asked.size(), -1) < 0) return;
        const auto came = [&](std::size_t i) { return asked[i].revents != 0; };
        if (came(0)) {
            std::uint64_t many = 0;
            [[maybe_unused]] const auto n = ::read(woken_.get(), &many, sizeof many);
        }
        if (changes_ && came(1)) {
            std::array<char, 8192> what;
            while (::recv(changes_.get(), what.data(), what.size(), MSG_DONTWAIT) > 0) {}
            look();
        }
        for (std::size_t i = cards; i < hands; ++i)
            if (came(i)) shown(cards_[i - cards]);
        for (std::size_t i = hands; i < asked.size(); ++i)
            if (came(i)) hands_.read(asked[i].fd);
    }

    void wake() override {
        const std::uint64_t one = 1;
        [[maybe_unused]] const auto n = ::write(woken_.get(), &one, sizeof one);
    }

    ~Monitors() override {
        for (auto& [id, m] : monitors_) leaves(m);
    }

private:
    struct Card {
        std::string   path;
        Descriptor    fd;
        std::uint32_t cursor_width { 64 }, cursor_height { 64 };
    };
    struct Monitor {
        std::uint32_t                id { 0 }, connector { 0 }, crtc { 0 };
        std::size_t                  card { 0 };
        std::vector<drm_mode_modeinfo> modes;
        drm_mode_modeinfo            mode {};
        Display                      is;
        std::vector<Buffer>          buffers;                // two, once it is taken; the first is seen
        std::vector<Rect>            behind;                 // what the other one lacks
        std::optional<Picture>       last;
        std::optional<std::uint64_t> waits, shows;           // the frame that was not given to the card yet; the one that was
        bool                         flying { false };       // the card was given a picture and has not shown it yet
        std::vector<Rect>            next;                   // what changes meanwhile
        std::optional<Buffer>        cursor;
        std::optional<Picture>       cursor_picture;
        bool                         drawn { false };        // into the picture, by us
        std::int32_t                 hot_x { 0 }, hot_y { 0 }, x { 0 }, y { 0 };
    };

    Monitors() : hands_{[this] { return numbers_++; }}, woken_{::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)}, changes_{::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT)} {
        sockaddr_nl kernel{.nl_family = AF_NETLINK, .nl_pad = 0, .nl_pid = 0, .nl_groups = 1};
        if (changes_ && ::bind(changes_.get(), reinterpret_cast<sockaddr*>(&kernel), sizeof kernel) != 0) changes_ = Descriptor{};
    }

    // ── which there are ─────────────────────────────────────────────

    void look() {
        std::set<std::pair<std::size_t, std::uint32_t>> there;
        for (std::size_t c = 0; c < cards_.size(); ++c) {
            const int          fd = cards_[c].fd.get();
            drm_mode_card_res  has{};
            if (asks(fd, DRM_IOCTL_MODE_GETRESOURCES, &has) != 0) continue;
            std::vector<std::uint32_t> crtcs(has.count_crtcs), connectors(has.count_connectors);
            has = {}, has.crtc_id_ptr = pointer_to(crtcs.data()), has.connector_id_ptr = pointer_to(connectors.data());
            has.count_crtcs = static_cast<__u32>(crtcs.size()), has.count_connectors = static_cast<__u32>(connectors.size());
            if (asks(fd, DRM_IOCTL_MODE_GETRESOURCES, &has) != 0) continue;
            for (const auto connector : connectors) look(c, connector, crtcs, there);
        }
        std::vector<std::uint32_t> gone;
        for (const auto& [id, m] : monitors_)
            if (!there.contains({m.card, m.connector})) gone.push_back(id);
        for (const auto id : gone) {
            leaves(monitors_.at(id));
            monitors_.erase(id);
            talk_->say(Gone{id, "the monitor was taken away"});
        }
    }

    void look(std::size_t card, std::uint32_t connector, std::span<const std::uint32_t> crtcs, std::set<std::pair<std::size_t, std::uint32_t>>& there) {
        const int              fd = cards_[card].fd.get();
        drm_mode_get_connector is{};
        is.connector_id = connector;
        if (asks(fd, DRM_IOCTL_MODE_GETCONNECTOR, &is) != 0 || is.connection != 1 || is.count_modes == 0) return;
        std::vector<drm_mode_modeinfo> modes(is.count_modes);
        std::vector<std::uint32_t>     encoders(is.count_encoders), properties(is.count_props);
        std::vector<std::uint64_t>     values(is.count_props);
        is.modes_ptr = pointer_to(modes.data()), is.encoders_ptr = pointer_to(encoders.data()), is.props_ptr = pointer_to(properties.data()), is.prop_values_ptr = pointer_to(values.data());
        if (asks(fd, DRM_IOCTL_MODE_GETCONNECTOR, &is) != 0) return;
        modes.resize(std::min<std::size_t>(modes.size(), is.count_modes));
        there.insert({card, connector});

        const auto known = std::ranges::find_if(monitors_, [&](const auto& m) { return m.second.card == card && m.second.connector == connector; });
        Monitor    fresh{.connector = connector, .card = card};
        auto&      m = known == monitors_.end() ? fresh : known->second;
        if (known == monitors_.end()) {
            // One of the card's sources of pictures that can reach it and shows on no other.
            std::uint32_t reach = 0;
            for (const auto encoder : encoders) {
                drm_mode_get_encoder e{};
                e.encoder_id = encoder;
                if (asks(fd, DRM_IOCTL_MODE_GETENCODER, &e) == 0) reach |= e.possible_crtcs;
            }
            for (std::size_t i = 0; i < crtcs.size() && i < 32 && !m.crtc; ++i)
                if (reach >> i & 1 && std::ranges::none_of(monitors_, [&](const auto& o) { return o.second.card == card && o.second.crtc == crtcs[i]; })) m.crtc = crtcs[i];
            if (!m.crtc) return;
            m.id = numbers_++;
        }
        const auto packed = [](const drm_mode_modeinfo& mode) {
            auto rate = std::uint64_t{mode.clock} * 1'000'000 / std::max(std::uint32_t{mode.htotal} * mode.vtotal, 1u);
            if (mode.flags & DRM_MODE_FLAG_INTERLACE) rate *= 2;
            if (mode.flags & DRM_MODE_FLAG_DBLSCAN) rate /= 2;
            return Mode{mode.hdisplay, mode.vdisplay, static_cast<std::uint32_t>(rate)}.packed();
        };
        Display is_now{.display = m.id, .origin = Origin::physical, .width_mm = is.mm_width, .height_mm = is.mm_height};
        for (const auto& mode : modes)
            if (const auto p = packed(mode); !std::ranges::contains(is_now.modes, p) && is_now.modes.size() < 200) is_now.modes.push_back(p);
        const auto best = std::ranges::find_if(modes, [](const auto& mode) { return (mode.type & DRM_MODE_TYPE_PREFERRED) != 0; });
        if (known == monitors_.end()) m.mode = best == modes.end() ? modes.front() : *best;
        is_now.mode = packed(m.mode);
        // Pixels beyond half as many again as a common monitor's are drawn larger, in quarters.
        if (is.mm_width != 0) {
            const auto as_many = double(m.mode.hdisplay) / (is.mm_width / 25.4) / 96;
            if (as_many >= 1.4) is_now.density = static_cast<std::uint32_t>(std::clamp(std::lround(as_many * 4) * 30, 120l, 480l));
        }
        std::string name, vendor;
        for (std::size_t i = 0; i < properties.size(); ++i) property(fd, properties[i], values[i], is_now, name, vendor);
        m.modes = std::move(modes);
        const auto port = std::format("{}-{}", is.connector_type < kConnectors.size() ? kConnectors[is.connector_type] : "unknown", is.connector_type_id);
        if (known == monitors_.end()) {
            m.is = is_now;
            auto& kept = monitors_.emplace(m.id, std::move(fresh)).first->second;
            const auto slot = std::filesystem::path(cards_[card].path).filename().string();
            talk_->there(kept.id, {.kind = openhal::Kind::Display, .id = std::format("{}-{}", slot, port), .name = name.empty() ? port : name, .vendor = vendor}, kept.is);
        } else if (is_now.modes != m.is.modes) talk_->say(m.is = is_now);
    }

    static void property(int fd, std::uint32_t id, std::uint64_t value, Display& is, std::string& name, std::string& vendor) {
        drm_mode_get_property p{};
        p.prop_id = id;
        if (asks(fd, DRM_IOCTL_MODE_GETPROPERTY, &p) != 0) return;
        const std::string_view called{p.name, ::strnlen(p.name, sizeof p.name)};
        if (called == "EDID" && value != 0) {
            std::array<std::uint8_t, 512> bytes{};
            drm_mode_get_blob             blob{.blob_id = static_cast<__u32>(value), .length = 0, .data = 0};
            if (asks(fd, DRM_IOCTL_MODE_GETPROPBLOB, &blob) != 0 || blob.length > bytes.size()) return;
            blob.data = pointer_to(bytes.data());
            if (asks(fd, DRM_IOCTL_MODE_GETPROPBLOB, &blob) == 0) std::tie(name, vendor) = said_by(std::span(bytes).first(blob.length));
        }
        if (called == "panel orientation" && value < 4) is.turned = std::array{0u, 180u, 90u, 270u}[value];
    }

    // ── one of them ─────────────────────────────────────────────────

    void takes(const Take& take) {
        auto& m = monitors_.at(take.display);
        if (take.mode != 0)
            for (const auto& mode : m.modes)
                if (Mode::of(take.mode).width == mode.hdisplay && Mode::of(take.mode).height == mode.vdisplay && m.is.modes[static_cast<std::size_t>(std::ranges::find(m.is.modes, take.mode) - m.is.modes.begin())] == take.mode) {
                    m.mode = mode;
                    if (const auto rate = std::uint64_t{mode.clock} * 1'000'000 / std::max(std::uint32_t{mode.htotal} * mode.vtotal, 1u); rate == Mode::of(take.mode).refresh) break;
                }
        const int fd = cards_[m.card].fd.get();
        m.buffers.clear(), m.behind.clear(), m.last.reset();
        for (int i = 0; i < 2; ++i) m.buffers.emplace_back(fd, m.mode.hdisplay, m.mode.vdisplay, DRM_FORMAT_XRGB8888);
        if (!m.buffers[0] || !m.buffers[1] || !lights(m)) {
            const auto reason = std::format("the monitor cannot be driven at {}x{}: {}", m.mode.hdisplay, m.mode.vdisplay, std::strerror(errno));
            const auto id = m.id;
            leaves(m), monitors_.erase(id);
            return talk_->say(Gone{id, reason});
        }
        if (take.mode != 0 && take.mode != m.is.mode) m.is.mode = take.mode, talk_->say(m.is);
        talk_->say(display::State{m.id, is::typed_to | is::seen});
    }
    // The first of its buffers is seen, in its mode.
    bool lights(Monitor& m) {
        drm_mode_crtc as{};
        as.set_connectors_ptr = pointer_to(&m.connector), as.count_connectors = 1;
        as.crtc_id = m.crtc, as.fb_id = m.buffers[0].frame(), as.mode_valid = 1, as.mode = m.mode;
        return asks(cards_[m.card].fd.get(), DRM_IOCTL_MODE_SETCRTC, &as) == 0;
    }
    void leaves(Monitor& m) {
        if (!m.buffers.empty()) {
            drm_mode_crtc dark{};
            dark.crtc_id = m.crtc;
            asks(cards_[m.card].fd.get(), DRM_IOCTL_MODE_SETCRTC, &dark);
        }
        m.buffers.clear(), m.last.reset(), m.waits.reset(), m.shows.reset(), m.cursor.reset(), m.cursor_picture.reset(), m.next.clear(), m.behind.clear();
        m.flying = false;
    }

    Rect where_pointer(const Monitor& m) const {
        if (!m.drawn || !m.cursor_picture) return {};
        return {m.x - m.hot_x, m.y - m.hot_y, static_cast<std::int32_t>(m.cursor_picture->width), static_cast<std::int32_t>(m.cursor_picture->height)};
    }
    void points(Monitor& m, Rect before) {
        if (m.drawn || before.width != 0) {
            if (m.last) paint(m, {before, where_pointer(m)});
            return;
        }
        drm_mode_cursor2 as{};
        as.flags = DRM_MODE_CURSOR_MOVE, as.crtc_id = m.crtc, as.x = m.x - m.hot_x, as.y = m.y - m.hot_y;
        asks(cards_[m.card].fd.get(), DRM_IOCTL_MODE_CURSOR2, &as);
    }

    // Has the monitor show the last picture, of which this is other than what is seen.
    void paint(Monitor& m, std::vector<Rect> changed) {
        if (m.flying) return m.next.append_range(changed);
        m.shows = std::exchange(m.waits, std::nullopt);
        auto& into = m.buffers[1];
        auto  all  = changed;
        all.append_range(m.behind);
        const auto width = static_cast<std::int32_t>(m.mode.hdisplay), height = static_cast<std::int32_t>(m.mode.vdisplay);
        const auto its_width = std::min(static_cast<std::int32_t>(m.last->width), width), its_height = std::min(static_cast<std::int32_t>(m.last->height), height);
        for (const auto& r : all) {
            const auto left = std::clamp(r.x, 0, width), right = std::clamp(r.x + r.width, left, width);
            for (auto y = std::clamp(r.y, 0, height); y < std::clamp(r.y + r.height, 0, height); ++y) {
                auto* const row  = into.row(y);
                const auto  ends = y < its_height ? std::clamp(its_width, left, right) : left;
                std::memcpy(row + left * 4, m.last->at(left, std::min(y, its_height - 1)), static_cast<std::size_t>(ends - left) * 4);
                std::memset(row + ends * 4, 0, static_cast<std::size_t>(right - ends) * 4);
            }
        }
        if (m.drawn && m.cursor_picture) draw_pointer(m, into);
        m.behind = std::move(changed);
        std::swap(m.buffers[0], m.buffers[1]);
        drm_mode_crtc_page_flip next{.crtc_id = m.crtc, .fb_id = m.buffers[0].frame(), .flags = DRM_MODE_PAGE_FLIP_EVENT, .reserved = 0, .user_data = m.id};
        m.flying = asks(cards_[m.card].fd.get(), DRM_IOCTL_MODE_PAGE_FLIP, &next) == 0;
        if (m.flying) return;
        // A card without that has it shown at once, or says that it is no more.
        if (lights(m)) seen(m, now());
        else {
            const auto id = m.id;
            leaves(m), monitors_.erase(id);
            talk_->say(Gone{id, std::format("the card shows nothing more: {}", std::strerror(errno))});
        }
    }
    void draw_pointer(const Monitor& m, const Buffer& into) const {
        const auto& p     = *m.cursor_picture;
        const auto  where = where_pointer(m);
        for (std::int32_t y = std::max(where.y, 0); y < std::min(where.y + where.height, static_cast<std::int32_t>(m.mode.vdisplay)); ++y)
            for (std::int32_t x = std::max(where.x, 0); x < std::min(where.x + where.width, static_cast<std::int32_t>(m.mode.hdisplay)); ++x) {
                std::uint32_t over, under;
                std::memcpy(&over, p.at(x - where.x, y - where.y), 4);
                std::memcpy(&under, into.row(y) + x * 4, 4);
                const auto    rest = 255 - (over >> 24);
                std::uint32_t out  = 0;
                for (const int shift : {0, 8, 16}) out |= std::min(255u, (over >> shift & 255) + ((under >> shift & 255) * rest + 127) / 255) << shift;
                std::memcpy(into.row(y) + x * 4, &out, 4);
            }
    }

    void shown(Card& card) {
        alignas(drm_event) std::array<std::byte, 4096> bytes;
        const auto n = ::read(card.fd.get(), bytes.data(), bytes.size());
        for (std::size_t at = 0; n > 0 && at + sizeof(drm_event) <= static_cast<std::size_t>(n);) {
            drm_event_vblank e{};
            std::memcpy(&e, bytes.data() + at, std::min(sizeof e, static_cast<std::size_t>(n) - at));
            at += std::max<std::size_t>(e.base.length, sizeof(drm_event));
            const auto m = monitors_.find(static_cast<std::uint32_t>(e.user_data));
            if (e.base.type != DRM_EVENT_FLIP_COMPLETE || m == monitors_.end()) continue;
            m->second.flying = false;
            // Some cards say no time: it is now.
            const auto when = std::uint64_t{e.tv_sec} * 1'000'000'000 + std::uint64_t{e.tv_usec} * 1000;
            seen(m->second, when == 0 ? now() : when);
        }
    }
    void seen(Monitor& m, std::uint64_t when) {
        if (const auto number = std::exchange(m.shows, std::nullopt)) talk_->say(Shown{m.id, *number, when});
        if (!m.next.empty()) paint(m, std::exchange(m.next, {}));
    }

    std::uint32_t                    numbers_ { 1 };    // of displays and devices
    Talk*                            talk_ { nullptr };
    std::vector<Card>                cards_;
    std::map<std::uint32_t, Monitor> monitors_;
    Hands                            hands_;
    Descriptor                       woken_, changes_;    // a call of `wake`; what the kernel says of its devices
};

}  // namespace

Had monitors() { return Monitors::open(); }

#else

Had monitors() { return std::unexpected("this system gives no program its monitors"); }

#endif

}  // namespace openhal::display
