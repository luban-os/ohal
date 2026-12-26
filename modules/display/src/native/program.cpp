// The program `openhal-display`: which displays there are, and the conversation about them.
module openhal.display.system;

import std;

namespace openhal::display {

#ifndef OPENHAL_DISPLAY_WINDOWS
Had windows() { return std::unexpected("this program was built without windows"); }
#endif
#ifndef OPENHAL_DISPLAY_MONITORS
Had monitors() { return std::unexpected("this program was built without monitors"); }
#endif

int program(std::span<const std::string_view> words) {
    auto*                    open = &windows;
    std::vector<std::string> parts;
    for (const auto word : words) {
        constexpr std::string_view kParts = "--parts=";
        if (word == "--monitors") open = &monitors;
        else if (word.starts_with(kParts))
            for (const auto part : word.substr(kParts.size()) | std::views::split(',')) parts.emplace_back(part.begin(), part.end());
        else return std::println(std::cerr, "openhal-display: what is `{}`? (--monitors, --parts=<name>,...)", word), 2;
    }
    const auto user = link::End::given();
    if (!user) {
        std::println(std::cerr, "openhal-display: it is started by a program, with the connection to it as its input (openhal §3.5)");
        return 2;
    }
    auto there = open();
    if (!there) return refuse(*user, {there.error()}), 1;
    return serve(user, **there, parts), 0;
}

}  // namespace openhal::display
