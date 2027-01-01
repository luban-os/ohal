// openhal.codec.system: the video this system has: its hardware, and a program where there is none. What only one system says stays
// behind this module.
export module openhal.codec.system;

import std;
export import openhal.codec.provider;

export namespace openhal::codec {

// The hardware of this system, or why there is none.
std::expected<std::unique_ptr<Backend>, std::string> hardware();

// The program `openhal-codec`: the connection is its input. `--parts=<name>,<name>`: those that were given. `--says`: what there is, for a person.
int program(std::span<const std::string_view> words);

}  // namespace openhal::codec
