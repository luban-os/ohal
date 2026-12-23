// openhal.terminal.pty.kept: what a terminal keeps for who comes later (openhal 0.6 §10.6): what was written
// last without the questions to a terminal in it, which whoever is given them would answer into the program's
// input, and before it the modes that hold where it begins and were set by what is no longer kept.
export module openhal.terminal.pty.kept;

import std;

export namespace openhal::terminal::pty {

class Kept {
public:
    // Keeps at least `least` bytes of what was written last, and at most twice that.
    explicit Kept(std::size_t least);
    ~Kept();
    Kept(Kept&&) noexcept;
    Kept& operator=(Kept&&) noexcept;

    // What was written. How it is cut into calls changes nothing.
    void wrote(std::string_view written);
    // What one who comes now is given before what is written next.
    std::string given() const;

private:
    struct Held;
    std::unique_ptr<Held> held_;
};

}  // namespace openhal::terminal::pty

module :private;

namespace openhal::terminal::pty {

namespace {

constexpr char kEscape = '\x1b', kEnquiry = '\x05', kBell = '\x07';
constexpr std::size_t kLongest = 4096;    // no question and nothing that sets a mode is longer

// The number at the head of `text`: its digits, 0 where there are none.
std::uint32_t number(std::string_view text) {
    std::uint32_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') break;
        value = std::min<std::uint32_t>(value * 10 + static_cast<std::uint32_t>(c - '0'), 1u << 24);
    }
    return value;
}

std::vector<std::string_view> split(std::string_view text, char at) {
    std::vector<std::string_view> fields;
    for (std::size_t from = 0;;) {
        const auto to = text.find(at, from);
        fields.push_back(text.substr(from, to - from));
        if (to == std::string_view::npos) return fields;
        from = to + 1;
    }
}

// What a terminal is written, as xterm reads it (ECMA-48), across however it is cut: text, and control
// sequences each as a whole. A sequence longer than kLongest, or given up, goes on as text does.
class Reader {
public:
    // `out(bytes, whole)`: `whole` for one control sequence, or the one byte that asks by itself.
    template <class Out> void take(char c, const Out& out) {
        const auto byte = static_cast<unsigned char>(c);
        if (state_ == State::text) {
            if (c == kEscape) return begin();
            return out(std::string_view(&c, 1), c == kEnquiry);
        }
        if (state_ == State::string_end) {
            if (c == '\\') {
                begun_ += c;
                return finish(out);
            }
            // Given up: the escape begins what follows.
            begun_.pop_back();
            give_up(out);
            begin();
            return take(c, out);
        }
        if (byte == 0x18 || byte == 0x1a) {    // CAN, SUB
            begun_ += c;
            return give_up(out);
        }
        if (c == kEscape) {
            if (state_ != State::string) {
                give_up(out);
                return begin();
            }
            begun_ += c;
            state_ = State::string_end;
            return;
        }
        begun_ += c;
        switch (state_) {
        case State::escape:
            if (c == '[') state_ = State::control;
            else if (c == ']' || c == 'P' || c == '_' || c == '^' || c == 'X') {
                state_ = State::string;
                bell_ends_ = c == ']';
            } else if (byte >= 0x20 && byte <= 0x2f) state_ = State::intermediate;
            else if (byte >= 0x30 && byte <= 0x7e) return finish(out);
            break;
        case State::intermediate:
            if (byte >= 0x30 && byte <= 0x7e) return finish(out);
            break;
        case State::control:
            if (byte >= 0x40 && byte <= 0x7e) return finish(out);
            break;
        case State::string:
            if (c == kBell && bell_ends_) return finish(out);
            break;
        default:
            break;
        }
        if (begun_.size() > kLongest) {
            out(std::string_view(begun_), false);
            begun_.clear();
            long_ = true;
        }
    }

    bool between() const { return state_ == State::text; }
    std::string_view begun() const { return begun_; }    // of a sequence not yet whole
    void reset() {
        state_ = State::text;
        begun_.clear();
        long_ = false;
    }

private:
    enum class State { text, escape, intermediate, control, string, string_end };

    void begin() {
        state_ = State::escape;
        begun_.assign(1, kEscape);
        long_ = false;
    }
    template <class Out> void finish(const Out& out) {
        out(std::string_view(begun_), !long_);
        reset();
    }
    template <class Out> void give_up(const Out& out) {
        out(std::string_view(begun_), false);
        reset();
    }

    State       state_ { State::text };
    std::string begun_;
    bool        long_ { false }, bell_ends_ { false };
};

// A control sequence in its parts: CSI, a private mark, parameters, intermediates, the last byte.
struct Control {
    char        mark { 0 };
    std::string parameters, intermediates;
    char        last { 0 };
    std::uint32_t at(std::size_t n) const {
        const auto fields = split(parameters, ';');
        return n < fields.size() ? number(fields[n]) : 0;
    }
};

std::optional<Control> control_of(std::string_view sequence) {
    if (!sequence.starts_with("\x1b[")) return std::nullopt;
    Control control;
    control.last = sequence.back();
    const auto within = sequence.substr(2, sequence.size() - 3);
    for (std::size_t i = 0; i < within.size(); ++i) {
        const auto byte = static_cast<unsigned char>(within[i]);
        if (byte < 0x20 || byte == 0x7f) continue;    // carried out where it stands, no part of this
        if (byte >= 0x3c && byte <= 0x3f && control.parameters.empty() && control.mark == 0) control.mark = within[i];
        else if (byte >= 0x30) control.parameters += within[i];
        else control.intermediates += within[i];
    }
    return control;
}

// The content of a string sequence: without what introduces it and what ends it.
std::string_view content(std::string_view sequence) {
    sequence.remove_prefix(2);
    if (sequence.ends_with(kBell)) sequence.remove_suffix(1);
    else if (sequence.ends_with("\x1b\\")) sequence.remove_suffix(2);
    return sequence;
}

// Whether a terminal that reads this answers it into the program's input.
bool asks(std::string_view sequence) {
    if (sequence == std::string_view(&kEnquiry, 1) || sequence == "\x1bZ") return true;    // ENQ, DECID
    if (const auto control = control_of(sequence)) {
        const auto& [mark, parameters, intermediates, last] = *control;
        const auto first = control->at(0);
        if (intermediates == "$") return last == 'p';    // DECRQM: a mode
        if (!intermediates.empty()) return false;
        switch (last) {
        case 'n': return mark == '?' || (mark == 0 && (first == 5 || first == 6));    // DSR
        case 'c': return (mark == 0 || mark == '>' || mark == '=') && first == 0;     // DA
        case 'q': return mark == '>' && first == 0;                                   // XTVERSION
        case 'u': return mark == '?';                                                 // kitty's keyboard flags
        case 'm': return mark == '?';                                                 // XTQMODKEYS
        case 'S': return mark == '?' && (control->at(1) == 1 || control->at(1) == 4);    // XTSMGRAPHICS, read
        case 't': return mark == 0 && (first == 11 || first == 13 || (first >= 14 && first <= 21));    // the window
        default: return false;
        }
    }
    if (sequence.size() < 3) return false;
    const auto body = content(sequence);
    if (sequence[1] == 'P') {    // DECRQSS, XTGETTCAP, XTGETXRES
        std::size_t at = 0;
        while (at < body.size() && body[at] >= 0x30 && body[at] <= 0x3f) ++at;
        const auto rest = body.substr(at);
        return rest.starts_with("$q") || rest.starts_with("+q") || rest.starts_with("+Q");
    }
    if (sequence[1] == ']') {    // a colour or the clipboard, asked with `?` where a value would be
        const auto fields = split(body, ';');
        const auto code = number(fields.front());
        const auto rest = fields | std::views::drop(1);
        if (code == 4 || code == 5 || (code >= 10 && code <= 19) || code == 52)
            return std::ranges::contains(rest, std::string_view("?"));
        return code == 21 && std::ranges::any_of(rest, [](std::string_view field) { return field.ends_with("=?"); });
    }
    if (sequence[1] == '_' && body.starts_with('G'))    // kitty's graphics, asked whether it draws
        return std::ranges::contains(split(body.substr(1, body.find(';') - 1), ','), std::string_view("a=q"));
    return false;
}

// What of a terminal's modes outlasts what set it.
struct Modes {
    struct Keys {    // kitty's keyboard flags: what holds with nothing pushed, and what is pushed
        std::uint32_t              base { 0 };
        std::vector<std::uint32_t> pushed;
    };

    std::map<std::uint32_t, bool> decset;           // DEC private modes, set or reset
    std::uint32_t                 alternate { 0 };    // the mode that holds the alternate screen; 0 on the main one
    std::array<Keys, 2>           keys;               // one for each screen
    std::optional<std::uint32_t>  other_keys;         // XTMODKEYS' modifyOtherKeys
    bool                          keypad { false };
    std::string                   region;             // DECSTBM's parameters
    std::array<std::string, 13>   attributes;         // SGR, one for each that is set apart
    std::optional<std::uint32_t>  cursor;             // DECSCUSR
    std::optional<std::string>    title;
    std::vector<std::string>      titles;             // pushed

    void read(std::string_view sequence) {
        if (sequence == "\x1b" "c") {    // RIS
            *this = Modes{.title = std::move(title), .titles = std::move(titles)};
            return;
        }
        if (sequence == "\x1b=" || sequence == "\x1b>") {
            keypad = sequence[1] == '=';
            return;
        }
        if (sequence.starts_with("\x1b]")) {
            const auto body = content(sequence);
            const auto semicolon = body.find(';');
            const auto code = number(body);
            if (semicolon != std::string_view::npos && (code == 0 || code == 2)) title = std::string(body.substr(semicolon + 1));
            return;
        }
        if (const auto control = control_of(sequence)) apply(*control);
    }

    void apply(const Control& control) {
        const auto& [mark, parameters, intermediates, last] = control;
        const auto first = control.at(0);
        if (intermediates == " " && last == 'q' && mark == 0) {
            cursor = first;
        } else if (intermediates == "!" && last == 'p') {    // DECSTR
            for (const std::uint32_t mode : {1u, 6u, 25u}) decset.erase(mode);
            keypad = false;
            region.clear();
            attributes = {};
        } else if (!intermediates.empty()) {
            return;
        } else if ((last == 'h' || last == 'l') && mark == '?') {
            for (const auto field : split(parameters, ';')) {
                const auto mode = number(field);
                if (mode == 47 || mode == 1047 || mode == 1049) alternate = last == 'h' ? mode : 0;
                else if (mode != 0 && mode != 1048 && (decset.size() < 256 || decset.contains(mode)))
                    decset[mode] = last == 'h';
            }
        } else if (last == 'u' && (mark == '>' || mark == '<' || mark == '=')) {
            auto& [base, pushed] = keys[alternate ? 1 : 0];
            if (mark == '>') {
                if (pushed.size() == 32) pushed.erase(pushed.begin());
                pushed.push_back(first);
            } else if (mark == '<') {
                const std::size_t taken = std::max<std::uint32_t>(first, 1);
                if (taken > pushed.size()) base = 0;
                pushed.resize(pushed.size() - std::min(taken, pushed.size()));
            } else {
                auto& flags = pushed.empty() ? base : pushed.back();
                const auto how = control.at(1);
                flags = how == 2 ? flags | first : how == 3 ? flags & ~first : first;
            }
        } else if (last == 'm' && mark == '>') {
            const auto fields = split(parameters, ';');
            if (parameters.empty()) other_keys.reset();
            else if (first == 4) {
                if (fields.size() > 1 && !fields[1].empty()) other_keys = number(fields[1]);
                else other_keys.reset();
            }
        } else if (last == 'm' && mark == 0) {
            attribute(parameters);
        } else if (last == 'r' && mark == 0) {
            region = parameters;
        } else if (last == 't' && mark == 0 && control.at(1) != 1) {    // 1: the icon's name alone
            if (first == 22) {
                if (titles.size() == 10) titles.erase(titles.begin());
                titles.push_back(title.value_or(""));
            } else if (first == 23 && !titles.empty()) {
                title = std::move(titles.back());
                titles.pop_back();
            }
        }
    }

    void attribute(std::string_view parameters) {
        enum : std::size_t { bold, faint, italic, underline, blink, inverse, conceal, strike, frame, overline, ink, paper, line };
        const auto fields = split(parameters, ';');
        for (std::size_t i = 0; i < fields.size(); ++i) {
            const auto code = number(fields[i]);
            std::string value(fields[i]);
            // A colour of its own numbers: in this field with `:`, or in those after it.
            if ((code == 38 || code == 48 || code == 58) && !value.contains(':') && i + 1 < fields.size()) {
                const auto kind = number(fields[i + 1]);
                for (std::size_t more = kind == 5 ? 2 : kind == 2 ? 4 : 0; more != 0 && i + 1 < fields.size(); --more)
                    (value += ';') += fields[++i];
            }
            const auto set = [&](std::size_t which) { attributes[which] = value; };
            const auto clear = [&](std::size_t which) { attributes[which].clear(); };
            if (code == 0) attributes = {};
            else if (code == 1) set(bold);
            else if (code == 2) set(faint);
            else if (code == 3) set(italic);
            else if (code == 4) value == "4:0" ? clear(underline) : set(underline);
            else if (code == 21) set(underline);
            else if (code == 5 || code == 6) set(blink);
            else if (code == 7) set(inverse);
            else if (code == 8) set(conceal);
            else if (code == 9) set(strike);
            else if (code == 51 || code == 52) set(frame);
            else if (code == 53) set(overline);
            else if ((code >= 30 && code <= 38) || (code >= 90 && code <= 97)) set(ink);
            else if ((code >= 40 && code <= 48) || (code >= 100 && code <= 107)) set(paper);
            else if (code == 58) set(line);
            else if (code == 22) clear(bold), clear(faint);
            else if (code == 23) clear(italic);
            else if (code == 24) clear(underline);
            else if (code == 25) clear(blink);
            else if (code == 27) clear(inverse);
            else if (code == 28) clear(conceal);
            else if (code == 29) clear(strike);
            else if (code == 54) clear(frame);
            else if (code == 55) clear(overline);
            else if (code == 39) clear(ink);
            else if (code == 49) clear(paper);
            else if (code == 59) clear(line);
        }
    }

    // What brings a terminal that holds nothing to these modes. The alternate screen is last, and its own
    // keyboard flags after it.
    std::string said() const {
        std::string out;
        const auto flags = [&](const Keys& of) {
            if (of.base != 0) out += std::format("\x1b[={};1u", of.base);
            for (const auto f : of.pushed) out += std::format("\x1b[>{}u", f);
        };
        for (const auto& [mode, set] : decset) out += std::format("\x1b[?{}{}", mode, set ? 'h' : 'l');
        if (keypad) out += "\x1b=";
        flags(keys[0]);
        if (other_keys) out += std::format("\x1b[>4;{}m", *other_keys);
        if (!region.empty()) out += std::format("\x1b[{}r", region);
        std::string set;
        for (const auto& value : attributes)
            if (!value.empty()) (set += ';') += value;
        if (!set.empty()) out += std::format("\x1b[0{}m", set);
        if (cursor) out += std::format("\x1b[{} q", *cursor);
        for (const auto& pushed : titles) out += std::format("\x1b]2;{}\x07\x1b[22;2t", pushed);
        if (title) out += std::format("\x1b]2;{}\x07", *title);
        if (alternate != 0) {
            out += std::format("\x1b[?{}h", alternate);
            flags(keys[1]);
        }
        return out;
    }
};

}  // namespace

struct Kept::Held {
    std::size_t least;
    std::string kept;             // what was written last, its questions taken out
    Reader      written, gone;    // of what is being written, and of what has left `kept`
    Modes       modes;            // as of where `kept` begins

    void keep(std::string_view bytes) {
        while (!bytes.empty()) {
            const auto part = bytes.substr(0, 2 * least + 1 - kept.size());
            kept += part;
            bytes.remove_prefix(part.size());
            if (kept.size() > 2 * least) cut();
        }
    }

    // Lets the front go, up to where a sequence or a character ends, and remembers what it set.
    void cut() {
        const auto slack = std::min(kLongest, least / 2);
        std::size_t n = kept.size() - least - slack;
        const auto read = [&](char c) {
            gone.take(c, [&](std::string_view bytes, bool whole) {
                if (whole) modes.read(bytes);
            });
        };
        for (std::size_t i = 0; i < n; ++i) read(kept[i]);
        const auto within = [&] { return !gone.between() || (static_cast<unsigned char>(kept[n]) & 0xc0) == 0x80; };
        for (std::size_t more = 0; more < slack && within(); ++more) read(kept[n++]);
        if (!gone.between()) gone.reset();    // no end in reach: what is kept begins inside it
        kept.erase(0, n);
    }
};

Kept::Kept(std::size_t least) : held_(std::make_unique<Held>(Held{.least = least})) {}
Kept::~Kept() = default;
Kept::Kept(Kept&&) noexcept = default;
Kept& Kept::operator=(Kept&&) noexcept = default;

void Kept::wrote(std::string_view written) {
    auto& held = *held_;
    const auto out = [&](std::string_view bytes, bool whole) {
        if (!whole || !asks(bytes)) held.keep(bytes);
    };
    constexpr std::string_view kBegins { "\x1b\x05", 2 };
    while (!written.empty()) {
        // Text goes as it is, a run at a time.
        if (held.written.between()) {
            const auto run = written.substr(0, written.find_first_of(kBegins));
            held.keep(run);
            written.remove_prefix(run.size());
            if (written.empty()) break;
        }
        held.written.take(written.front(), out);
        written.remove_prefix(1);
    }
}

std::string Kept::given() const {
    auto given = held_->modes.said();
    given += held_->kept;
    given += held_->written.begun();
    return given;
}

}  // namespace openhal::terminal::pty
