// The program `openhal-audio`.
module openhal.audio.system;

import std;
import openhal.audio.native;
import openhal.audio.server;

namespace openhal::audio {

#ifndef OPENHAL_AUDIO_SDL
Had by_sdl(bool) { return std::unexpected("this program was built without this system's sound (--features sdl)"); }
#endif

#ifdef __linux__
Had sound() {
    if (auto server = by_server()) return server;
    if (auto devices = by_devices()) return devices;
    return std::unexpected("this system has neither a sound server nor a sound device");
}
#else
Had sound() { return by_sdl(); }
#endif

int program(std::span<const std::string_view> words) {
    std::vector<std::string> parts;
    for (const auto word : words) {
        constexpr std::string_view kParts = "--parts=";
        if (!word.starts_with(kParts)) return std::println(std::cerr, "openhal-audio: what is `{}`? (--parts=<name>,...)", word), 2;
        for (const auto part : word.substr(kParts.size()) | std::views::split(',')) parts.emplace_back(part.begin(), part.end());
    }
    const auto user = link::End::given();
    if (!user) {
        std::println(std::cerr, "openhal-audio: it is started by a program, with the connection to it as its input (openhal §3.5)");
        return 2;
    }
    auto has = sound();
    if (!has) return refuse(*user, {has.error()}), 1;
    return serve(user, **has, parts), 0;
}

}  // namespace openhal::audio
