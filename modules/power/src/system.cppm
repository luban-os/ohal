// openhal.power.system: what this system says of it. What only one system says stays behind this module.
export module openhal.power.system;

import std;
export import openhal.power.provider;

export namespace openhal::power {

std::unique_ptr<Backend> by_system();

// The program `openhal-power`: the connection is its input. `--parts=<name>,<name>`: those that were given.
int program(std::span<const std::string_view> words);

}  // namespace openhal::power
