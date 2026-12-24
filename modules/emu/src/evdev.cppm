// openhal.emu.evdev: opensal's input events as the reports an input device gives a guest (openhal 0.6 §9.17):
// keys by their place on a US keyboard, the pointer over the device's axes whatever the display's size, and
// for a touch screen a contact where the left button is held.
export module openhal.emu.evdev;

import std;
import opensal;
import opensal.keys;
import openhal.device;

export namespace openhal::emu {

class Evdev {
public:
    // One report, for the keyboard or for what points: the pointer, or the touch screen.
    struct Report {
        bool                            keyboard { false };
        std::vector<device::InputEvent> events;
    };

    // For a display of `size`; `touch` where what points is a touch screen.
    explicit Evdev(opensal::Size size, bool touch = false) : size_(size), touch_(touch) {}

    // The reports an event is, in order; none for what no such device gives. A held key's repetitions are
    // none: the guest repeats it itself.
    std::vector<Report> reports(const opensal::Event& event);

private:
    void key(const opensal::Key& key, std::vector<Report>& out) const;
    void text(std::string_view text, std::vector<Report>& out) const;
    void moved(const opensal::PointerMotion& motion, std::vector<Report>& out);
    void button(const opensal::PointerButton& button, std::vector<Report>& out);
    void wheel(const opensal::Wheel& wheel, std::vector<Report>& out);

    opensal::Size size_;
    bool          touch_ { false }, touching_ { false };
    std::int32_t  x_ { 0 }, y_ { 0 }, contact_ { 0 };
    double        turned_x_ { 0 }, turned_y_ { 0 };    // of the wheels, less than a step
};

}  // namespace openhal::emu

module :private;

namespace openhal::emu {

namespace {

// The types and codes of Linux's input layer.
constexpr std::uint16_t kKeyType = 1, kRelative = 2, kAbsolute = 3;
constexpr std::uint16_t kX = 0, kY = 1, kContactX = 0x35, kContactY = 0x36, kContact = 0x39;
constexpr std::uint16_t kHorizontalWheel = 6, kWheel = 8, kLeftShift = 42, kTouch = 0x14a;

Evdev::Report press(std::uint32_t code, bool down) { return {true, {{kKeyType, static_cast<std::uint16_t>(code), down}}}; }

// A character typed: its key, pressed and let go, with Shift around it where the keyboard needs that.
void type(std::uint32_t code, bool shifted, std::vector<Evdev::Report>& out) {
    if (shifted) out.push_back(press(kLeftShift, true));
    out.push_back(press(code, true));
    out.push_back(press(code, false));
    if (shifted) out.push_back(press(kLeftShift, false));
}

}  // namespace

std::vector<Evdev::Report> Evdev::reports(const opensal::Event& event) {
    std::vector<Report> out;
    if (const auto* k = std::get_if<opensal::Key>(&event)) key(*k, out);
    else if (const auto* t = std::get_if<opensal::TextCommit>(&event)) text(t->text, out);
    else if (const auto* m = std::get_if<opensal::PointerMotion>(&event)) moved(*m, out);
    else if (const auto* b = std::get_if<opensal::PointerButton>(&event)) button(*b, out);
    else if (const auto* w = std::get_if<opensal::Wheel>(&event)) wheel(*w, out);
    return out;
}

void Evdev::key(const opensal::Key& key, std::vector<Report>& out) const {
    const auto stroke = opensal::keys::evdev_key(key.keysym);
    if (key.repeat || !stroke) return;
    // A character that needs Shift, given without it: typed whole.
    if (stroke->shift && !(key.mods & opensal::Shift) && !opensal::keys::modifier_of(key.keysym)) {
        if (key.down) type(stroke->code, true, out);
        return;
    }
    out.push_back(press(stroke->code, key.down));
}

// What an input method gave, as far as a keyboard can type it.
void Evdev::text(std::string_view text, std::vector<Report>& out) const {
    for (const char c : text) {
        const std::uint32_t keysym = c == '\n' ? 0xff0d : c == '\t' ? 0xff09 : static_cast<unsigned char>(c);
        if (static_cast<unsigned char>(c) >= 0x80) continue;
        if (const auto stroke = opensal::keys::evdev_key(keysym)) type(stroke->code, stroke->shift, out);
    }
}

void Evdev::moved(const opensal::PointerMotion& motion, std::vector<Report>& out) {
    const auto over = [](double at, std::uint32_t length) {
        const double most = length > 1 ? length - 1 : 1;
        return static_cast<std::int32_t>(std::lround(std::clamp(at, 0.0, most) / most * device::kAxisMost));
    };
    x_ = over(motion.x, size_.width);
    y_ = over(motion.y, size_.height);
    if (!touch_) out.push_back({false, {{kAbsolute, kX, x_}, {kAbsolute, kY, y_}}});
    else if (touching_) out.push_back({false, {{kAbsolute, kContactX, x_}, {kAbsolute, kContactY, y_}, {kAbsolute, kX, x_}, {kAbsolute, kY, y_}}});
}

void Evdev::button(const opensal::PointerButton& button, std::vector<Report>& out) {
    if (!touch_) {
        out.push_back({false, {{kKeyType, static_cast<std::uint16_t>(opensal::keys::evdev_button(button.button)), button.down}}});
        return;
    }
    if (button.button != opensal::Button::Left || button.down == touching_) return;
    touching_ = button.down;
    if (!touching_) {
        out.push_back({false, {{kAbsolute, kContact, -1}, {kKeyType, kTouch, 0}}});
        return;
    }
    contact_ = (contact_ + 1) & 0xffff;    // a new contact, in the first slot
    out.push_back({false, {{kAbsolute, kContact, contact_}, {kAbsolute, kContactX, x_}, {kAbsolute, kContactY, y_},
                           {kKeyType, kTouch, 1}, {kAbsolute, kX, x_}, {kAbsolute, kY, y_}}});
}

// opensal's wheel turns are positive up and to the right, as Linux's are; only whole steps are given.
void Evdev::wheel(const opensal::Wheel& wheel, std::vector<Report>& out) {
    if (touch_) return;
    Report report;
    const auto step = [&report](double& turned, double by, std::uint16_t code) {
        turned += std::clamp(by, -100.0, 100.0);
        const auto whole = static_cast<std::int32_t>(turned);
        turned -= whole;
        if (whole) report.events.push_back({kRelative, code, whole});
    };
    step(turned_x_, wheel.dx, kHorizontalWheel);
    step(turned_y_, wheel.dy, kWheel);
    if (!report.events.empty()) out.push_back(std::move(report));
}

}  // namespace openhal::emu
