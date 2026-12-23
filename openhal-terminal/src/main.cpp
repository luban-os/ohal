// openhal-terminal: a program on a terminal that is left and joined again, offered on openbus
// (openhal 0.6 §10).
import std;
import openhal.terminal;
import openhal.terminal.pty.serve;
import openhal.terminal.pty.session;

namespace pty = openhal::terminal::pty;

namespace {

constexpr std::string_view kUsage =
    "openhal-terminal --bus <router> --as <path> --size <cols>x<rows> [--cwd <directory>] -- <program> [arguments]\n"
    "openhal-terminal --check\n";

int refused(std::string_view why) {
    std::print(std::cerr, "openhal-terminal: {}\n{}", why, kUsage);
    return pty::kBadArguments;
}

std::optional<openhal::terminal::Size> size_of(std::string_view text) {
    const auto x = text.find('x');
    if (x == std::string_view::npos) return std::nullopt;
    const auto side = [](std::string_view digits) -> std::optional<std::uint16_t> {
        std::uint16_t value = 0;
        const auto [end, failed] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (failed != std::errc{} || end != digits.data() + digits.size() || value == 0) return std::nullopt;
        return value;
    };
    const auto cols = side(text.substr(0, x)), rows = side(text.substr(x + 1));
    if (!cols || !rows) return std::nullopt;
    return openhal::terminal::Size{*cols, *rows};
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> words(argv + std::min(argc, 1), argv + argc);
    if (words.size() == 1 && words[0] == "--check") {
        if (const auto why = pty::unavailable(); !why.empty()) {
            std::println(std::cerr, "openhal-terminal: {}", why);
            return pty::kNoTerminal;
        }
        std::println("openhal-terminal: a terminal can be made here");
        return 0;
    }

    pty::Served asked;
    std::size_t at = 0;
    bool sized = false;
    for (; at < words.size() && words[at] != "--"; at += 2) {
        const std::string& name = words[at];
        if (at + 1 >= words.size() || words[at + 1] == "--") return refused(std::format("`{}` takes a value", name));
        const std::string& value = words[at + 1];
        if (name == "--bus") asked.bus = value;
        else if (name == "--as") asked.path = value;
        else if (name == "--cwd") asked.program.cwd = value;
        else if (name == "--size") {
            const auto size = size_of(value);
            if (!size) return refused("`--size` takes <cols>x<rows>, each of 1 to 65535");
            asked.size = *size;
            sized = true;
        } else {
            return refused(std::format("`{}` is not an argument", name));
        }
    }
    if (at < words.size()) asked.program.argv.assign(words.begin() + static_cast<std::ptrdiff_t>(at) + 1, words.end());
    if (asked.bus.empty() || asked.path.empty() || !sized) return refused("--bus, --as and --size are needed");
    if (asked.program.argv.empty()) return refused("no program is named after `--`");

    pty::stand_apart();
    return pty::serve(asked);
}
