// openhal.audio.system: the sound this system has. Core Audio and WASAPI are SDL's from one source; Linux has a sound server's,
// or the kernel's own devices where nobody serves, as in a machine. What only one system says stays behind this module.
export module openhal.audio.system;

import std;
export import openhal.audio.provider;

export namespace openhal::audio {

using Had = std::expected<std::unique_ptr<Backend>, std::string>;    // or why it cannot be had here

Had sound();                         // this system's
Had by_sdl(bool pretends = false);    // what it is on macOS and Windows; or an endpoint that is pretended, on every system

// The program `openhal-audio`: the connection is its input. `--parts=<name>,<name>`: those that were given.
int program(std::span<const std::string_view> words);

}  // namespace openhal::audio
