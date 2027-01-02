// The program `openhal-power`.
module openhal.power.system;

import std;

namespace openhal::power {

int program(std::span<const std::string_view> words) {
    std::vector<std::string> parts;
    for (const auto word : words) {
        constexpr std::string_view kParts = "--parts=";
        if (!word.starts_with(kParts)) return std::println(std::cerr, "openhal-power: what is `{}`? (--parts=<name>,...)", word), 2;
        for (const auto part : word.substr(kParts.size()) | std::views::split(',')) parts.emplace_back(part.begin(), part.end());
    }
    const auto user = link::End::given();
    if (!user) {
        std::println(std::cerr, "openhal-power: it is started by a program, with the connection to it as its input (openhal §3.5)");
        return 2;
    }
    const auto has = by_system();
    return serve(user, *has, parts), 0;
}

}  // namespace openhal::power
