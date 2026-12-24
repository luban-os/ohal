// openhal.virtio.input: a keyboard, an absolute pointer or a touch screen as virtio-input (virtio 1.2 §5.8;
// openhal 0.6 §9.17). The guest asks what it is through the configuration space; events are given to it by
// the report, all of one report or none.
export module openhal.virtio.input;

import std;
import openhal.device;
import openhal.virtio;

export namespace openhal::virtio {

class Input final : public Mmio {
public:
    enum class Kind { keyboard, pointer, touch };

    // The events one report may have, beside its synchronization: what every guest keeps room for.
    static constexpr std::size_t kLongest = 63;

    // `room` is called when a guest that had no room for a report gives some.
    explicit Input(Kind kind, std::function<void()> room = {});

    // Gives the guest one report, ended for it; false when it has no room for the whole of it now. One
    // longer than it may be is dropped.
    bool give(std::span<const device::InputEvent> report);

private:
    void configure(std::uint64_t offset, std::span<const std::byte> from) override;
    void serve(std::uint32_t queue) override;
    void reset() override;
    void after() override;
    void answer();

    Kind                  kind_;
    std::function<void()> room_;
    std::uint32_t         waiting_ { 0 };    // the buffers a report that found none needs
    bool                  given_room_ { false };
};

}  // namespace openhal::virtio

module :private;

namespace openhal::virtio {

namespace {

constexpr std::uint32_t kEvents = 0, kStatus = 1;
// What the guest selects (virtio 1.2 §5.8.2), and the types and codes of Linux's input layer.
constexpr std::uint8_t  kName = 0x01, kIds = 0x03, kProperties = 0x10, kEventBits = 0x11, kAxis = 0x12;
constexpr std::uint16_t kSync = 0, kKey = 1, kRelative = 2, kAbsolute = 3, kRepeat = 0x14;
constexpr std::uint16_t kX = 0, kY = 1, kSlot = 0x2f, kContactX = 0x35, kContactY = 0x36, kContact = 0x39;
constexpr std::uint16_t kHorizontalWheel = 6, kWheel = 8, kLeft = 0x110, kTouch = 0x14a;
constexpr std::uint16_t kLastKey = 248;                   // the keys of a keyboard: codes 1 to this
constexpr std::int32_t  kContacts = 10;
constexpr std::size_t   kSpace = 136, kUnion = 8;

// The codes of one type a kind of device gives.
std::vector<std::uint16_t> codes(Input::Kind kind, std::uint16_t type) {
    using Kind = Input::Kind;
    std::vector<std::uint16_t> out;
    if (kind == Kind::keyboard) {
        if (type == kKey)
            for (std::uint16_t code = 1; code <= kLastKey; ++code) out.push_back(code);
        if (type == kRepeat) out = {0, 1};    // the delay and the period: the guest repeats a held key
        return out;
    }
    if (type == kKey && kind == Kind::pointer) out = {kLeft, kLeft + 1, kLeft + 2, kLeft + 3, kLeft + 4};
    if (type == kKey && kind == Kind::touch) out = {kTouch};
    if (type == kRelative && kind == Kind::pointer) out = {kHorizontalWheel, kWheel};
    if (type == kAbsolute) out = {kX, kY};
    if (type == kAbsolute && kind == Kind::touch) out.insert(out.end(), {kSlot, kContactX, kContactY, kContact});
    return out;
}

void put16(std::span<std::byte> into, std::uint16_t v) { into[0] = static_cast<std::byte>(v), into[1] = static_cast<std::byte>(v >> 8); }
void put32(std::span<std::byte> into, std::uint32_t v) { put16(into, static_cast<std::uint16_t>(v)), put16(into.subspan(2), static_cast<std::uint16_t>(v >> 16)); }

}  // namespace

Input::Input(Kind kind, std::function<void()> room) : Mmio("input", 18, 2, 0), kind_(kind), room_(std::move(room)) {
    config_.resize(kSpace);
}

// What the selection stands for, in the union and its size.
void Input::answer() {
    const auto select = std::to_integer<std::uint8_t>(config_[0]), which = std::to_integer<std::uint8_t>(config_[1]);
    std::ranges::fill(std::span(config_).subspan(2), std::byte{0});
    const std::span into = std::span(config_).subspan(kUnion);
    std::size_t size = 0;
    if (select == kName && which == 0) {
        const std::string_view name = kind_ == Kind::keyboard ? "openhal keyboard" : kind_ == Kind::pointer ? "openhal pointer" : "openhal touch screen";
        size = name.size();
        std::ranges::transform(name, into.begin(), [](char c) { return static_cast<std::byte>(c); });
    } else if (select == kIds && which == 0) {
        size = 8;
        const std::array<std::uint16_t, 4> ids{0x06, 0x4f48, static_cast<std::uint16_t>(1 + static_cast<int>(kind_)), 1};    // a virtual bus
        for (std::size_t i = 0; i < ids.size(); ++i) put16(into.subspan(2 * i), ids[i]);
    } else if (select == kProperties && which == 0 && kind_ == Kind::touch) {
        size = 1;
        into[0] = std::byte{1 << 1};    // the screen is what is touched
    } else if (select == kEventBits) {
        for (const auto code : codes(kind_, which)) {
            into[code / 8] |= std::byte{1} << (code % 8);
            size = std::max<std::size_t>(size, code / 8 + 1);
        }
    } else if (select == kAxis && std::ranges::contains(codes(kind_, kAbsolute), std::uint16_t{which})) {
        size = 20;    // least, most, fuzz, flat, resolution
        put32(into.subspan(4), static_cast<std::uint32_t>(which == kSlot ? kContacts - 1 : which == kContact ? 0xffff : device::kAxisMost));
    }
    config_[2] = static_cast<std::byte>(size);
}

void Input::configure(std::uint64_t offset, std::span<const std::byte> from) {
    for (std::size_t i = 0; i < from.size() && offset + i < 2; ++i) config_[static_cast<std::size_t>(offset) + i] = from[i];
    answer();
}

void Input::reset() {
    std::ranges::fill(config_, std::byte{0});
    waiting_ = 0;
    given_room_ = false;
}

bool Input::give(std::span<const device::InputEvent> report) {
    if (report.size() > kLongest) return true;
    const std::scoped_lock held{guard_};
    const auto needed = static_cast<std::uint32_t>(report.size() + 1);
    if (offered(kEvents) < needed) {
        waiting_ = needed;
        return false;
    }
    for (std::size_t i = 0; i < needed; ++i) {
        const auto chain = take(kEvents);
        if (!chain) break;    // the queue cannot be followed: the device has stopped
        const auto event = i < report.size() ? report[i] : device::InputEvent{kSync, 0, 0};
        std::array<std::byte, 8> bytes;
        put16(bytes, event.type);
        put16(std::span(bytes).subspan(2), event.code);
        put32(std::span(bytes).subspan(4), static_cast<std::uint32_t>(event.value));
        const bool fits = length(chain->writable) >= bytes.size();
        finish(kEvents, *chain, fits ? static_cast<std::uint32_t>(scatter(*chain, 0, bytes)) : 0);
    }
    return true;
}

void Input::serve(std::uint32_t queue) {
    if (queue == kEvents) {
        if (waiting_ && offered(queue) >= waiting_) waiting_ = 0, given_room_ = true;
        return;
    }
    for (std::uint32_t served = 0; served < kQueueSize && queue == kStatus; ++served) {
        const auto chain = take(queue);
        if (!chain) return;
        finish(queue, *chain, 0);
    }
}

void Input::after() {
    bool room = false;
    {
        const std::scoped_lock held{guard_};
        room = std::exchange(given_room_, false);
    }
    if (room && room_) room_();
}

}  // namespace openhal::virtio
