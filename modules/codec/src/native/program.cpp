// The program `openhal-codec`.
module openhal.codec.system;

import std;
import openhal.codec.vp9;

namespace openhal::codec {

#ifndef __APPLE__
std::expected<std::unique_ptr<Backend>, std::string> hardware() { return std::unexpected("the hardware of this system is not used yet"); }
#endif

int program(std::span<const std::string_view> words) {
    std::vector<std::string> parts;
    bool says = false;
    for (const auto word : words) {
        constexpr std::string_view kParts = "--parts=";
        if (word == "--says") says = true;
        else if (!word.starts_with(kParts)) return std::println(std::cerr, "openhal-codec: what is `{}`? (--parts=<name>,... --says)", word), 2;
        else for (const auto part : word.substr(kParts.size()) | std::views::split(',')) parts.emplace_back(part.begin(), part.end());
    }
    std::vector<std::unique_ptr<Backend>> all;
    auto has = hardware();
    if (has) all.push_back(*std::move(has));
    all.push_back(by_program());
    const auto backend = several(std::move(all));
    if (says) {
        if (!has) std::println("no hardware: {}", has.error());
        for (const auto& codec : backend->codecs())
            for (const auto& c : codec.can)
                std::println("{} {} {}, kinds {}, up to {}x{}{}{}", codec.device.name, c.way == Way::encodes ? "encodes" : "decodes", c.form, c.kinds, c.width, c.height,
                             c.rate == 0 ? std::string{} : std::format(", {} a second", c.rate), c.hardware ? ", hardware" : "");
        return 0;
    }
    const auto user = link::End::given();
    if (!user) return std::println(std::cerr, "openhal-codec: it is started by a program, with the connection to it as its input (openhal §3.5)"), 2;
    return serve(user, *backend, parts), 0;
}

}  // namespace openhal::codec
