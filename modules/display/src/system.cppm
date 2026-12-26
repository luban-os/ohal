// openhal.display.system: the displays this system has. Where it has windows, a display is one of them (openhal §6.7), by SDL,
// from one source for Linux, macOS and Windows; where it has none, as in a machine, it is a monitor, driven by Linux's DRM and
// evdev. What only one system says stays behind this module.
export module openhal.display.system;

import std;
export import openhal.display.provider;

export namespace openhal::display {

using Had = std::expected<std::unique_ptr<Backend>, std::string>;    // or why it cannot be had here

Had windows();
Had monitors();

// The program `openhal-display`: the connection is its input. It has windows, unless its word is `--monitors`: those are taken
// from whoever sees them, which nobody is to do by mistake. `--parts=<name>,<name>`: those that were given.
int program(std::span<const std::string_view> words);

}  // namespace openhal::display
